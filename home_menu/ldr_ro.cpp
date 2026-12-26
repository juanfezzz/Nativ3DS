// ldr:ro: CRO modules, code a program loads at run time (the Internet Browser: webkit.cro, oss.cro).
// The program reads the module into a buffer of its heap and asks for it at a mapping address; the
// console maps that buffer there, rebases the module's tables to absolute addresses, applies its
// relocations and links its imports and exports by name with the other loaded modules and the
// program itself (the "static" module, its CRS). Here the buffer is copied to the mapping address.
// The module's code runs recompiled: home_menu/cro.py links and recompiles it, offline, at the
// address it is loaded at, which this logs ("ldr:ro: webkit at ..."); a module loaded somewhere else
// runs into missing code.
//
// The CRO format (3dbrew, CRO0): the header at 0x80, offsets from the start of the file; a
// "segment offset" is (offset << 4) | segment table index; the segment table's entries are offset,
// size, kind (0 text, 1 rodata, 2 data, 3 bss); patches are 12 bytes: target (segment offset), type
// (2: absolute 32 bits, 3: relative), last in its batch, resolved, addend (+ a source segment for
// relocations, in the last byte but one... see `Patch`).
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace kernel {
// the module's own table of functions (home_menu/cro.py, the runtime's cro_overlays)
bool set_overlay(const std::string &name, uint32_t mapping, bool on);
}

namespace hle {
// each module loaded: its name, where, and the file as the program passed it (home_menu/module.cpp
// keeps the ones its DLL doesn't have recompiled, for the next build)
std::function<void(const std::string &name, uint32_t at, uint32_t size, const std::vector<uint8_t> &file)> ldr_ro_loaded;
// the program's static.crs as it passed it (module.cpp keeps it: what the program exports to its modules)
std::function<void(const std::vector<uint8_t> &file)> ldr_ro_static;
namespace {

enum Field : uint32_t { // header words, from 0x84
    NAME_OFFSET, NEXT, PREVIOUS, FILE_SIZE, BSS_SIZE, U98, U9C, CONTROL_OBJECT, ON_LOAD, ON_EXIT, ON_UNRESOLVED,
    CODE_OFFSET, CODE_SIZE, DATA_OFFSET, DATA_SIZE, MODULE_NAME, MODULE_NAME_SIZE, SEGMENTS, SEGMENT_COUNT,
    NAMED_EXPORTS, NAMED_EXPORT_COUNT, INDEXED_EXPORTS, INDEXED_EXPORT_COUNT, EXPORT_STRINGS, EXPORT_STRINGS_SIZE,
    EXPORT_TREE, EXPORT_TREE_COUNT, IMPORT_MODULES, IMPORT_MODULE_COUNT, IMPORT_PATCHES, IMPORT_PATCH_COUNT,
    NAMED_IMPORTS, NAMED_IMPORT_COUNT, INDEXED_IMPORTS, INDEXED_IMPORT_COUNT, ANONYMOUS_IMPORTS,
    ANONYMOUS_IMPORT_COUNT, IMPORT_STRINGS, IMPORT_STRINGS_SIZE, STATIC_ANONYMOUS, STATIC_ANONYMOUS_COUNT,
    RELOCATIONS, RELOCATION_COUNT, STATIC_ANONYMOUS_PATCHES, STATIC_ANONYMOUS_PATCH_COUNT, FIELDS
};
uint32_t field_at(Field f) { return 0x84 + 4 * f; }

struct Module {
    std::string name;
    uint32_t base = 0;                   // where its file is (the mapping address)
    bool is_static = false;              // the program's own CRS: its segments are absolute already
    std::vector<uint32_t> segment_start; // absolute, by segment table index
    std::map<std::string, uint32_t> exports;
    uint32_t on_unresolved = 0;
};

struct LdrRo : Service {
    std::vector<Module> modules; // static first

    LdrRo() : Service("ldr:ro") {}

    static uint32_t rd(uint32_t a) { return mem::read32(a); }
    static void wr(uint32_t a, uint32_t v) { mem::write32(a, v); }
    static std::string string_at(uint32_t a) {
        std::string s;
        while (s.size() < 1024) {
            const char c = char(*mem::ptr(a + uint32_t(s.size())));
            if (!c) break;
            s += c;
        }
        return s;
    }
    static uint32_t header(uint32_t base, Field f) { return rd(base + field_at(f)); }

    // a segment offset of module m as an address
    static uint32_t address(const Module &m, uint32_t segment_offset) {
        const uint32_t index = segment_offset & 15;
        if (index >= m.segment_start.size()) return 0;
        return m.segment_start[index] + (segment_offset >> 4);
    }

    // reads the segments and the exports of the module at base, whose tables are absolute already
    Module describe(uint32_t base, bool is_static) {
        Module m;
        m.base = base, m.is_static = is_static;
        m.name = string_at(header(base, MODULE_NAME));
        const uint32_t segments = header(base, SEGMENTS);
        for (uint32_t i = 0; i < header(base, SEGMENT_COUNT); i++) m.segment_start.push_back(rd(segments + 12 * i));
        const uint32_t named = header(base, NAMED_EXPORTS);
        for (uint32_t i = 0; i < header(base, NAMED_EXPORT_COUNT); i++)
            m.exports[string_at(rd(named + 8 * i))] = address(m, rd(named + 8 * i + 4));
        const uint32_t unresolved = header(base, ON_UNRESOLVED);
        if (unresolved != 0xFFFFFFFF) m.on_unresolved = address(m, unresolved);
        return m;
    }

    // offsets from the start of the file -> addresses (the header, its tables, the names in them)
    void rebase(uint32_t base, uint32_t data, uint32_t bss) {
        for (Field f : {NAME_OFFSET, CODE_OFFSET, DATA_OFFSET, MODULE_NAME, SEGMENTS, NAMED_EXPORTS, INDEXED_EXPORTS,
                        EXPORT_STRINGS, EXPORT_TREE, IMPORT_MODULES, IMPORT_PATCHES, NAMED_IMPORTS, INDEXED_IMPORTS,
                        ANONYMOUS_IMPORTS, IMPORT_STRINGS, STATIC_ANONYMOUS, RELOCATIONS, STATIC_ANONYMOUS_PATCHES})
            wr(base + field_at(f), header(base, f) + base);
        const uint32_t segments = header(base, SEGMENTS);
        for (uint32_t i = 0; i < header(base, SEGMENT_COUNT); i++) {
            const uint32_t e = segments + 12 * i, kind = rd(e + 8);
            const uint32_t at = kind == 2 ? data : kind == 3 ? bss : rd(e) + base;
            wr(e, rd(e + 4) || kind == 3 ? at : 0);
        }
        const uint32_t named = header(base, NAMED_EXPORTS);
        for (uint32_t i = 0; i < header(base, NAMED_EXPORT_COUNT); i++) wr(named + 8 * i, rd(named + 8 * i) + base);
        const uint32_t modules_at = header(base, IMPORT_MODULES);
        for (uint32_t i = 0; i < header(base, IMPORT_MODULE_COUNT); i++) {
            const uint32_t e = modules_at + 20 * i;
            wr(e, rd(e) + base), wr(e + 4, rd(e + 4) + base), wr(e + 12, rd(e + 12) + base);
        }
        const uint32_t imports = header(base, NAMED_IMPORTS);
        for (uint32_t i = 0; i < header(base, NAMED_IMPORT_COUNT); i++)
            wr(imports + 8 * i, rd(imports + 8 * i) + base), wr(imports + 8 * i + 4, rd(imports + 8 * i + 4) + base);
        for (Field table : {INDEXED_IMPORTS, ANONYMOUS_IMPORTS}) {
            const uint32_t t = header(base, table);
            const Field count = Field(table + 1);
            for (uint32_t i = 0; i < header(base, count); i++) wr(t + 8 * i + 4, rd(t + 8 * i + 4) + base);
        }
    }

    // writes a patch: absolute (2) or relative to its own address (3)
    bool patch(const Module &m, uint32_t entry, uint32_t value) {
        const uint32_t target = address(m, rd(entry));
        const uint8_t type = *mem::ptr(entry + 4);
        const uint32_t addend = rd(entry + 8);
        if (!target) return false;
        if (type == 2) wr(target, value + addend);
        else if (type == 3) wr(target, value + addend - target);
        else if (type != 0) {
            LOG("ldr:ro: %s: patch type %u at %08x isn't supported", m.name.c_str(), type, target);
            return false;
        }
        return true;
    }

    // a batch of import patches, up to the one marked last; marked resolved
    void patch_batch(const Module &m, uint32_t entry, uint32_t value) {
        for (int i = 0; i < 0x10000; i++, entry += 12) {
            patch(m, entry, value);
            *mem::ptr(entry + 6) = 1;
            if (*mem::ptr(entry + 5)) break;
        }
    }

    void relocate(const Module &m) {
        const uint32_t relocations = header(m.base, RELOCATIONS);
        for (uint32_t i = 0; i < header(m.base, RELOCATION_COUNT); i++) {
            const uint32_t e = relocations + 12 * i;
            const uint8_t source = *mem::ptr(e + 5);
            if (source < m.segment_start.size()) patch(m, e, m.segment_start[source]);
        }
    }

    const uint32_t *find_export(const std::string &name) const {
        for (const Module &m : modules)
            if (auto it = m.exports.find(name); it != m.exports.end()) return &it->second;
        return nullptr;
    }

    // the named imports of m that some loaded module exports (all of them on the first pass; then those
    // of the others that the new module answers)
    int link_imports(const Module &m, const Module *only_from) {
        int linked = 0;
        const uint32_t imports = header(m.base, NAMED_IMPORTS);
        for (uint32_t i = 0; i < header(m.base, NAMED_IMPORT_COUNT); i++) {
            const std::string name = string_at(rd(imports + 8 * i));
            const uint32_t batch = rd(imports + 8 * i + 4);
            if (only_from && *mem::ptr(batch + 6)) continue; // resolved already
            const uint32_t *value = nullptr;
            if (only_from) {
                if (auto it = only_from->exports.find(name); it != only_from->exports.end()) value = &it->second;
            } else {
                value = find_export(name);
            }
            if (value) {
                patch_batch(m, batch, *value);
                linked++;
            } else if (!only_from && !modules.empty() && modules[0].on_unresolved) {
                // as the console: unresolved imports call the static module's OnUnresolved
                for (uint32_t e = batch, k = 0; k < 0x10000; k++, e += 12) {
                    patch(m, e, modules[0].on_unresolved);
                    if (*mem::ptr(e + 5)) break;
                }
            }
        }
        return linked;
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0001: { // Initialize(crs buffer, size, mapping address, 0, process)
            const uint32_t buffer = req.arg(0), size = req.arg(1), at = req.arg(2);
            if (ldr_ro_static && size && mem::ptr(buffer))
                ldr_ro_static(std::vector<uint8_t>(mem::ptr(buffer), mem::ptr(buffer) + size));
            if (at != buffer) {
                mem::commit(mem::page_down(at), uint32_t(mem::page_up(size)));
                std::memmove(mem::ptr(at), mem::ptr(buffer), size);
            }
            // the CRS's tables are rebased like a module's, but its segments are the program's own
            for (Field f : {NAME_OFFSET, MODULE_NAME, SEGMENTS, NAMED_EXPORTS, INDEXED_EXPORTS, EXPORT_STRINGS,
                            EXPORT_TREE, IMPORT_MODULES, IMPORT_PATCHES, NAMED_IMPORTS, INDEXED_IMPORTS,
                            ANONYMOUS_IMPORTS, IMPORT_STRINGS, STATIC_ANONYMOUS, RELOCATIONS, STATIC_ANONYMOUS_PATCHES})
                wr(at + field_at(f), header(at, f) + at);
            const uint32_t named = header(at, NAMED_EXPORTS);
            for (uint32_t i = 0; i < header(at, NAMED_EXPORT_COUNT); i++) wr(named + 8 * i, rd(named + 8 * i) + at);
            const uint32_t imports = header(at, NAMED_IMPORTS);
            for (uint32_t i = 0; i < header(at, NAMED_IMPORT_COUNT); i++)
                wr(imports + 8 * i, rd(imports + 8 * i) + at), wr(imports + 8 * i + 4, rd(imports + 8 * i + 4) + at);
            modules.clear();
            modules.push_back(describe(at, true));
            LOG("ldr:ro: Initialize: static module at %08x (%zu exports, %u imports)", at, modules[0].exports.size(),
                header(at, NAMED_IMPORT_COUNT));
            req.reply(1, 0);
            break;
        }
        case 0x0002: // LoadCRR(buffer, size, 0, process): the modules' hashes, not checked
        case 0x0003: // UnloadCRR
            req.reply(1, 0);
            break;
        case 0x0004: // LoadCRO (old)
        case 0x0009: { // LoadCRO_New(buffer, mapping, size, data, 0, data size, bss, bss size, autolink, fix, crr, 0, process)
            const uint32_t buffer = req.arg(0), at = req.arg(1), size = req.arg(2), data = req.arg(3),
                           data_size = req.arg(5), bss = req.arg(6), bss_size = req.arg(7);
            const bool autolink = req.arg(8) & 1;
            std::vector<uint8_t> file;
            if (ldr_ro_loaded && size) file.assign(mem::ptr(buffer), mem::ptr(buffer) + size);
            if (at != buffer) {
                mem::commit(mem::page_down(at), uint32_t(mem::page_up(size)));
                std::memmove(mem::ptr(at), mem::ptr(buffer), size);
            }
            // .data from the file into its buffer, .bss at zeros
            const uint32_t data_from = header(at, DATA_OFFSET) + at;
            if (data && data_size) std::memmove(mem::ptr(data), mem::ptr(data_from), data_size);
            if (bss && bss_size) std::memset(mem::ptr(bss), 0, bss_size);
            rebase(at, data, bss);
            Module m = describe(at, false);
            relocate(m);
            const int imported = link_imports(m, nullptr);
            // the others' imports this one exports (the static module's veneers into WebKit)
            int exported = 0;
            for (Module &other : modules) exported += link_imports(other, &m);
            // the program's nn::ro then copies .data itself, from the module's image (DATA_OFFSET) into
            // its buffer (the Internet Browser, 0x114874): the image's copy must be relocated and linked
            // too, or that copy undoes it (WebKit's pointers in .data went back to 0)
            if (data && data_size) std::memmove(mem::ptr(data_from), mem::ptr(data), data_size);
            // the list of loaded modules, as the console keeps it in the headers
            if (!modules.empty()) {
                const uint32_t last = modules.size() > 1 ? modules.back().base : 0;
                wr(at + field_at(PREVIOUS), last), wr(at + field_at(NEXT), 0);
                if (last) wr(last + field_at(NEXT), at);
            }
            (void)autolink;
            LOG("ldr:ro: %s at %08x (size %#x), .data at %08x (%#x), .bss at %08x (%#x): %zu exports, %d imports "
                "linked, %d of the others' linked to it; text %08x-%08x",
                m.name.c_str(), at, size, data, data_size, bss, bss_size, m.exports.size(), imported, exported,
                m.segment_start.size() > 1 ? m.segment_start[1] : 0,
                m.segment_start.size() > 1 ? m.segment_start[1] + rd(header(at, SEGMENTS) + 12 + 4) : 0);
            const bool own_table = kernel::set_overlay(m.name, at, true);
            if (own_table) LOG("ldr:ro: %s runs from its own table", m.name.c_str());
            // with its own table it was recompiled at this address: nothing to learn (no file)
            if (ldr_ro_loaded) ldr_ro_loaded(m.name, at, size, own_table ? std::vector<uint8_t>() : file);
            modules.push_back(std::move(m));
            auto r = req.reply(2, 0);
            r.push(size); // the fixed size: nothing given back
            break;
        }
        case 0x0005: // UnloadCRO(mapping, 0, buffer, 0, process)
            for (size_t i = 1; i < modules.size(); i++)
                if (modules[i].base == req.arg(0)) {
                    LOG("ldr:ro: %s unloaded", modules[i].name.c_str());
                    kernel::set_overlay(modules[i].name, modules[i].base, false);
                    modules.erase(modules.begin() + long(i));
                    break;
                }
            req.reply(1, 0);
            break;
        case 0x0006: // LinkCRO
        case 0x0007: // UnlinkCRO
        case 0x0008: // Shutdown
            req.reply(1, 0);
            break;
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

void register_ldr_ro() { register_service({"ldr:ro"}, std::make_shared<LdrRo>()); }

} // namespace hle
