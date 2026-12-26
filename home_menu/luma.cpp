// See luma.h. The RomFS a game sees is made again: new tables with every file (the game's in their
// places, the folder's after them), as a build tool would; the game's data itself is read from the dump.
#include "luma.h"

#include "dump.h"
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"
#include "platform.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <vector>

namespace fs = std::filesystem;

namespace luma {
namespace {

Locale current;
constexpr uint32_t NONE = 0xFFFFFFFF;

uint32_t u32(const uint8_t *p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
uint64_t u64(const uint8_t *p) {
    uint64_t v;
    std::memcpy(&v, p, 8);
    return v;
}

char16_t lower(char16_t c) { return c >= u'A' && c <= u'Z' ? char16_t(c + 32) : c; }
bool same(const std::u16string &a, const std::u16string &b) { // names on an SD card (FAT) have no case
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char16_t x, char16_t y) { return lower(x) == lower(y); });
}

struct File {
    std::u16string name;
    uint64_t offset = 0, size = 0; // in the file data
    fs::path host;                 // the folder's; empty: the game's own
    uint32_t at = 0;               // in the new table
};
struct Dir {
    std::u16string name;
    std::vector<std::unique_ptr<Dir>> dirs;
    std::vector<File> files;
    uint32_t at = 0;
};

struct Tree final : Layer {
    struct Added {
        uint64_t start, size;
        fs::path host;
        std::ifstream file;
    };
    std::vector<uint8_t> tables; // header, hash and entry tables, up to the file data
    uint64_t original_data = 0, original_size = 0, total = 0;
    std::vector<std::unique_ptr<Added>> added; // by start
    std::mutex lock;

    uint64_t size() const override { return total; }

    uint64_t read(const Read &original, uint64_t offset, void *out, uint64_t want) override {
        if (offset >= total) return 0;
        want = std::min(want, total - offset);
        auto *dst = static_cast<uint8_t *>(out);
        const uint64_t data = tables.size(), added_from = data + original_size;
        for (uint64_t at = offset, end = offset + want; at < end;) {
            uint64_t n;
            if (at < data) {
                n = std::min(end, data) - at;
                std::memcpy(dst, tables.data() + at, n);
            } else if (at < added_from) {
                n = std::min(end, added_from) - at;
                const uint64_t got = original(original_data + (at - data), dst, n);
                if (got < n) std::memset(dst + got, 0, n - got);
            } else {
                std::lock_guard lk(lock);
                auto it = std::upper_bound(added.begin(), added.end(), at, [](uint64_t a, const auto &f) { return a < f->start; });
                const uint64_t next = it == added.end() ? total : (*it)->start;
                Added *f = it == added.begin() ? nullptr : std::prev(it)->get();
                if (f && at < f->start + f->size) {
                    n = std::min(end, f->start + f->size) - at;
                    if (!f->file.is_open()) f->file.open(f->host, std::ios::binary);
                    f->file.clear();
                    f->file.seekg(std::streamoff(at - f->start));
                    f->file.read(reinterpret_cast<char *>(dst), std::streamsize(n));
                    const uint64_t got = uint64_t(std::max<std::streamsize>(f->file.gcount(), 0));
                    if (got < n) std::memset(dst + got, 0, n - got);
                } else {
                    n = std::min(end, next) - at;
                    std::memset(dst, 0, n);
                }
            }
            dst += n, at += n;
        }
        return want;
    }
};

std::u16string name_at(const std::vector<uint8_t> &t, uint32_t at, uint32_t bytes) {
    std::u16string s;
    for (uint32_t i = 0; i + 1 < bytes && size_t(at) + i + 1 < t.size(); i += 2) s += char16_t(t[at + i] | t[at + i + 1] << 8);
    return s;
}

bool read_dir(Dir &d, uint32_t entry, const std::vector<uint8_t> &dirs, const std::vector<uint8_t> &files, size_t &guard) {
    if (size_t(entry) + 0x18 > dirs.size()) return false;
    for (uint32_t f = u32(&dirs[entry + 0x0C]); f != NONE; f = u32(&files[f + 4])) {
        if (size_t(f) + 0x20 > files.size() || ++guard > 2000000) return false;
        File x;
        x.name = name_at(files, f + 0x20, u32(&files[f + 0x1C]));
        x.offset = u64(&files[f + 8]), x.size = u64(&files[f + 0x10]);
        d.files.push_back(std::move(x));
    }
    for (uint32_t c = u32(&dirs[entry + 8]); c != NONE; c = u32(&dirs[c + 4])) {
        if (size_t(c) + 0x18 > dirs.size() || ++guard > 2000000) return false;
        auto x = std::make_unique<Dir>();
        x->name = name_at(dirs, c + 0x18, u32(&dirs[c + 0x14]));
        if (!read_dir(*x, c, dirs, files, guard)) return false;
        d.dirs.push_back(std::move(x));
    }
    return true;
}

void overlay(Dir &d, const fs::path &folder, int &replaced, int &fresh) {
    std::error_code ec;
    std::vector<fs::directory_entry> entries;
    for (auto &e : fs::directory_iterator(folder, ec)) entries.push_back(e);
    std::sort(entries.begin(), entries.end(), [](auto &a, auto &b) { return a.path() < b.path(); });
    for (const auto &e : entries) {
        const std::u16string name = e.path().filename().u16string();
        if (e.is_directory(ec)) {
            auto it = std::find_if(d.dirs.begin(), d.dirs.end(), [&](auto &x) { return same(x->name, name); });
            if (it == d.dirs.end()) {
                d.dirs.push_back(std::make_unique<Dir>());
                it = std::prev(d.dirs.end());
                (*it)->name = name;
            }
            overlay(**it, e.path(), replaced, fresh);
        } else if (e.is_regular_file(ec)) {
            auto it = std::find_if(d.files.begin(), d.files.end(), [&](auto &x) { return same(x.name, name); });
            if (it == d.files.end()) {
                d.files.emplace_back();
                it = std::prev(d.files.end());
                it->name = name, fresh++;
            } else {
                replaced++;
            }
            it->host = e.path(), it->size = e.file_size(ec);
        }
    }
}

uint32_t hash_of(uint32_t parent, const std::u16string &name) {
    uint32_t h = parent ^ 123456789;
    for (char16_t c : name) h = (h >> 5 | h << 27) ^ c;
    return h;
}

uint32_t buckets(uint32_t entries) { // as Nintendo's tool picks them
    if (entries < 3) return 3;
    if (entries < 19) return entries | 1;
    uint32_t n = entries;
    while (!(n % 2 && n % 3 && n % 5 && n % 7 && n % 11 && n % 13 && n % 17)) n++;
    return n;
}

void put32(std::vector<uint8_t> &v, size_t at, uint32_t x) { std::memcpy(&v[at], &x, 4); }
void put64(std::vector<uint8_t> &v, size_t at, uint64_t x) { std::memcpy(&v[at], &x, 8); }

} // namespace

std::shared_ptr<Layer> Layer::make(const Read &original, uint64_t size, const fs::path &folder) {
    std::error_code ec;
    if (!fs::is_directory(folder, ec)) return nullptr;
    Dir root;
    auto tree = std::make_shared<Tree>();
    if (size) {
        uint8_t h[0x28];
        if (original(0, h, sizeof h) != sizeof h || u32(h) != 0x28) return nullptr;
        std::vector<uint8_t> dirs(u32(h + 0x10)), files(u32(h + 0x20));
        original(u32(h + 0x0C), dirs.data(), dirs.size());
        original(u32(h + 0x1C), files.data(), files.size());
        size_t guard = 0;
        if (!read_dir(root, 0, dirs, files, guard)) return nullptr;
        tree->original_data = u32(h + 0x24);
        tree->original_size = size > tree->original_data ? size - tree->original_data : 0;
    }
    int replaced = 0, fresh = 0;
    overlay(root, folder, replaced, fresh);
    if (!replaced && !fresh) return nullptr;

    // where each entry goes: every directory, breadth first, and its files
    std::vector<std::pair<Dir *, Dir *>> dirs{{&root, &root}}; // directory, its parent
    for (size_t i = 0; i < dirs.size(); i++)
        for (auto &c : dirs[i].first->dirs) dirs.push_back({c.get(), dirs[i].first});
    auto padded = [](const std::u16string &n) { return uint32_t((n.size() * 2 + 3) & ~size_t(3)); };
    uint32_t dir_bytes = 0, file_bytes = 0, file_count = 0;
    for (auto &[d, parent] : dirs) {
        d->at = dir_bytes, dir_bytes += 0x18 + padded(d->name);
        for (File &f : d->files) f.at = file_bytes, file_bytes += 0x20 + padded(f.name), file_count++;
    }
    const uint32_t dir_buckets = buckets(uint32_t(dirs.size())), file_buckets = buckets(file_count);
    const uint32_t dir_hash = 0x28, dir_meta = dir_hash + dir_buckets * 4, file_hash = dir_meta + dir_bytes,
                   file_meta = file_hash + file_buckets * 4, data = (file_meta + file_bytes + 15) & ~15u;
    std::vector<uint8_t> &t = tree->tables;
    t.assign(data, 0);
    std::memset(&t[dir_hash], 0xFF, dir_buckets * 4);
    std::memset(&t[file_hash], 0xFF, file_buckets * 4);
    const uint32_t header[10] = {0x28, dir_hash, dir_buckets * 4, dir_meta, dir_bytes, file_hash, file_buckets * 4, file_meta, file_bytes, data};
    std::memcpy(t.data(), header, sizeof header);

    uint64_t end = (tree->original_size + 15) & ~uint64_t(15); // of the file data
    tree->original_size = end;
    for (auto &[d, parent] : dirs) {
        const size_t e = dir_meta + d->at;
        put32(t, e, parent->at);
        uint32_t sibling = NONE;
        if (d != &root)
            for (size_t i = 0; i + 1 < parent->dirs.size(); i++)
                if (parent->dirs[i].get() == d) sibling = parent->dirs[i + 1]->at;
        put32(t, e + 4, sibling);
        put32(t, e + 8, d->dirs.empty() ? NONE : d->dirs[0]->at);
        put32(t, e + 0x0C, d->files.empty() ? NONE : d->files[0].at);
        const size_t bucket = dir_hash + hash_of(parent->at, d->name) % dir_buckets * 4;
        put32(t, e + 0x10, u32(&t[bucket])), put32(t, bucket, d->at);
        put32(t, e + 0x14, uint32_t(d->name.size() * 2));
        if (!d->name.empty()) std::memcpy(&t[e + 0x18], d->name.data(), d->name.size() * 2);
        for (size_t i = 0; i < d->files.size(); i++) {
            File &f = d->files[i];
            if (!f.host.empty()) {
                f.offset = end;
                if (f.size) {
                    auto a = std::make_unique<Tree::Added>();
                    a->start = data + end, a->size = f.size, a->host = f.host;
                    tree->added.push_back(std::move(a));
                }
                end = (end + f.size + 15) & ~uint64_t(15);
            }
            const size_t x = file_meta + f.at;
            put32(t, x, d->at);
            put32(t, x + 4, i + 1 < d->files.size() ? d->files[i + 1].at : NONE);
            put64(t, x + 8, f.offset), put64(t, x + 0x10, f.size);
            const size_t b = file_hash + hash_of(d->at, f.name) % file_buckets * 4;
            put32(t, x + 0x18, u32(&t[b])), put32(t, b, f.at);
            put32(t, x + 0x1C, uint32_t(f.name.size() * 2));
            std::memcpy(&t[x + 0x20], f.name.data(), f.name.size() * 2);
        }
    }
    tree->total = data + end;
    LOG("luma: %s: %d files replaced, %d new", folder.u8string().c_str(), replaced, fresh);
    return tree;
}

fs::path sd_root() {
    const char *data = std::getenv("HOME_DATA_DIR");
    return data && *data ? platform::state_dir() / "sdmc" : platform::state_dir().parent_path().parent_path() / "sdmc";
}

fs::path title_folder(uint64_t id) {
    char s[17];
    std::snprintf(s, sizeof s, "%016llX", static_cast<unsigned long long>(id));
    return sd_root() / "luma" / "titles" / s;
}

const Locale &locale() { return current; }

// Luma3DS opens games of any region, but some then look for the files of the console's: Tomodachi Life's
// European version stopped at its first text on an American console, until a locale.txt said "EUR ES"
static void own_region(uint64_t id, const fs::path &title) {
    if (uint32_t(id >> 32) != 0x00040000 || title.empty()) return;
    uint8_t smdh[0x201C] = {};
    std::ifstream f(title / "icon.bin", std::ios::binary);
    if (!f.read(reinterpret_cast<char *>(smdh), sizeof smdh) || std::memcmp(smdh, "SMDH", 4) != 0) return;
    uint32_t sold = 0;
    std::memcpy(&sold, smdh + 0x2018, 4);
    sold &= 0x7F; // JPN, USA, EUR, AUS, CHN, KOR, TWN
    if (!sold || sold >> hle::console_identity().region & 1) return;
    for (int region : {2, 1, 0, 3, 4, 5, 6})
        if (sold >> region & 1) {
            current.region = region;
            break;
        }
    LOG("luma: the game is from another region: it is told region %d", current.region);
}

void apply(uint64_t id, const fs::path &title) {
    own_region(id, title);
    const fs::path folder = title_folder(id);
    std::error_code ec;
    // the DSP's firmware, that homebrew programs with sound look for: Rosalina takes it out of the HOME
    // Menu's memory ("Dump DSP firmware"), and so does this, once
    if (id == 0x0004003000008F02ULL && !fs::exists(sd_root() / "3ds" / "dspfirm.cdc", ec)) {
        const std::vector<uint8_t> &code = dump().code();
        for (size_t at = 0x100; at + 8 <= code.size(); at += 4) {
            uint32_t size = 0;
            if (std::memcmp(&code[at], "DSP1", 4) != 0) continue;
            std::memcpy(&size, &code[at + 4], 4);
            if (size < 0x300 || size > 0x40000 || at - 0x100 + size > code.size()) continue;
            fs::create_directories(sd_root() / "3ds", ec);
            std::ofstream(sd_root() / "3ds" / "dspfirm.cdc", std::ios::binary).write(reinterpret_cast<const char *>(&code[at - 0x100]), std::streamsize(size));
            LOG("luma: the DSP's firmware is in /3ds/dspfirm.cdc (%u bytes)", size);
            break;
        }
    }
    // Luma's own settings, which programs read (NetPass looks at whether the system modules' patches of
    // /luma/sysmodules are on). A console's are changed holding Select as it turns on; here, this file
    if (id == 0x0004003000008F02ULL && !fs::exists(sd_root() / "luma" / "config.ini", ec)) {
        fs::create_directories(sd_root() / "luma", ec);
        std::ofstream(sd_root() / "luma" / "config.ini", std::ios::binary)
            << "; Luma3DS configuration\n[boot]\nenable_external_firm_and_modules = 1\nenable_game_patching = 1\n";
    }
    if (!fs::is_directory(folder, ec)) return;
    if (std::ifstream ini(sd_root() / "luma" / "config.ini"); ini) // "Enable game patching" (luma_config.h)
        for (std::string line; std::getline(ini, line);) {
            std::erase_if(line, [](char c) { return c == ' ' || c == '\t' || c == '\r'; });
            if (line == "enable_game_patching=0") return LOG("luma: game patching is off: %s isn't used", folder.u8string().c_str()), void();
        }
    if (std::ifstream f(folder / "locale.txt"); f) {
        static const char *regions[] = {"JPN", "USA", "EUR", "AUS", "CHN", "KOR", "TWN"};
        static const char *languages[] = {"JP", "EN", "FR", "DE", "IT", "ES", "ZH", "KO", "NL", "PT", "RU", "TW"};
        std::string region, language;
        f >> region >> language;
        for (std::string *s : {&region, &language})
            for (char &c : *s) c = char(std::toupper(static_cast<unsigned char>(c)));
        for (int i = 0; i < 7; i++)
            if (region == regions[i]) current.region = i;
        for (int i = 0; i < 12; i++)
            if (language == languages[i]) current.language = i;
        LOG("luma: locale.txt: region %d, language %d", current.region, current.language);
    }
    dump().layer(folder / "romfs");
}

void write_crash(uint64_t id, const char *message, uint32_t fault_address) {
    static std::atomic<bool> written{false};
    kernel::Thread *t = kernel::current_thread();
    if (!t || written.exchange(true)) return;
    const Ctx &c = t->ctx;
    // the recompiled code doesn't keep the program counter: where the message says, or else who called
    const auto address = [&](const char *before) -> uint32_t {
        const char *at = message ? std::strstr(message, before) : nullptr;
        return at ? uint32_t(std::strtoul(at + std::strlen(before), nullptr, 16)) : 0;
    };
    const bool stop = message && std::strstr(message, "svcBreak"), jump = address("jump to ") != 0;
    uint32_t pc = stop ? address(" at ") : address("jump to ");
    if (!pc) pc = c.r[14];
    const bool thumb = pc & 1;
    pc &= ~1u;
    const uint32_t type = jump ? 2 : 3; // prefetch abort, data abort (Luma's own for svcBreak too)
    uint32_t registers[23] = {};
    std::memcpy(registers, c.r, 15 * 4);
    registers[15] = pc;
    registers[16] = 0x10 | (thumb ? 0x20 : 0) | c.n << 31 | c.z << 30 | c.c << 29 | c.v << 28; // cpsr, user mode
    registers[17] = !jump && !stop ? 5 : stop ? 2 : 0;                                         // dfsr: no memory there; a stop
    registers[18] = jump ? 5 : 0, registers[19] = jump ? pc : fault_address;
    const auto bytes = [](uint32_t from, uint32_t to) {
        std::vector<uint8_t> v;
        for (uint32_t a = from; a < to && mem::is_committed(a); a++) v.push_back(*static_cast<const uint8_t *>(mem::ptr(a)));
        return v;
    };
    // the code up to the instruction it failed at, and the stack from its pointer on
    const uint32_t size = thumb ? 2 : 4;
    std::vector<uint8_t> code = bytes(pc >= 0x60 ? pc + size - 0x60 : 0, pc + size), stack = bytes(c.r[13], c.r[13] + 0x1000 - (c.r[13] & 0xFFF));
    if (code.size() != 0x60) code.clear();
    std::vector<uint8_t> more(16);
    std::memcpy(more.data(), dump().exheader().data(), 8); // its name
    std::memcpy(&more[8], &id, 8);
    const uint32_t header[10] = {0xDEADC0DE, 0xDEADCAFE, 1u << 16 | 2, 11 | uint32_t(t->core) << 16, type,
                                 uint32_t(sizeof header + sizeof registers + code.size() + stack.size() + more.size()),
                                 sizeof registers, uint32_t(code.size()), uint32_t(stack.size()), uint32_t(more.size())};
    const fs::path folder = sd_root() / "luma" / "dumps" / "arm11";
    std::error_code ec;
    fs::create_directories(folder, ec);
    char name[40];
    for (uint32_t i = 0; i < 100000; i++) {
        std::snprintf(name, sizeof name, "crash_dump_%08u.dmp", i);
        if (!fs::exists(folder / name, ec)) break;
    }
    std::ofstream f(folder / name, std::ios::binary);
    const auto put = [&](const void *p, size_t n) { f.write(static_cast<const char *>(p), std::streamsize(n)); };
    put(header, sizeof header), put(registers, sizeof registers), put(code.data(), code.size()), put(stack.data(), stack.size()), put(more.data(), more.size());
    if (f.flush()) std::fprintf(stderr, "luma: the error is in /luma/dumps/arm11/%s\n", name);
}

} // namespace luma
