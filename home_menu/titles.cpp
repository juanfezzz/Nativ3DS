#include "titles.h"
#include "dlc.h"
#include "ds_titles.h"
#include "luma.h"
#include "native_build.h"

#include "log.h"
#include "console_model.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <set>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <fstream>
#include <iterator>
#include <memory>

namespace titles {
namespace {
constexpr uint32_t MEDIA_UNIT = 0x200;

uint32_t u32(const uint8_t *p) {
    uint32_t v;
    std::memcpy(&v, p, sizeof v);
    return v;
}

bool read(std::ifstream &f, uint64_t at, void *out, size_t size) {
    f.clear();
    return bool(f.seekg(std::streamoff(at)).read(static_cast<char *>(out), std::streamsize(size)));
}

std::vector<uint8_t> whole(const std::filesystem::path &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

// A folder of installed titles, one per subfolder: ncch.bin (the NCCH header), icon.bin (SMDH),
// banner.bin (CBMD); and, from tools/install_cia.py, content.cxi (the whole program, decrypted) and
// manual.cfa (its e-manual; also for the system's applications and applets). Their programs are modules the host finds (titles/<id>.dll), not here.
// the title's version (its TMD's): version.txt next to the system's titles (tools/title_versions.py),
// "version" of title.json for what was installed (tools/install_cia.py, cia_installer.h); 0 if neither
uint16_t title_version(const std::filesystem::path &folder) {
    const std::vector<uint8_t> text = whole(folder / "version.txt");
    if (!text.empty()) return uint16_t(std::strtoul(std::string(text.begin(), text.end()).c_str(), nullptr, 10));
    const std::vector<uint8_t> json = whole(folder / "title.json");
    const std::string s(json.begin(), json.end());
    const size_t at = s.find("\"version\":");
    return at == std::string::npos ? 0 : uint16_t(std::strtoul(s.c_str() + at + 10, nullptr, 10));
}

void add_folder(const std::filesystem::path &folder, std::vector<Title> &found) {
    std::error_code ec;
    std::vector<Title> titles;
    for (const auto &entry : std::filesystem::directory_iterator(folder, ec)) {
        if (std::filesystem::exists(entry.path() / "contents.txt", ec)) { // downloadable content (dlc.h)
            const dlc::Info info = dlc::read(entry.path());
            Title d;
            d.id = std::strtoull(entry.path().filename().string().c_str(), nullptr, 16);
            d.folder = entry.path();
            d.content = dlc::content_path(entry.path(), 0);
            d.version = info.version;
            for (const dlc::Content &c : info.contents) d.size += c.here ? c.size : 0;
            std::vector<uint8_t> head(0x200);
            std::ifstream first(d.content, std::ios::binary);
            if (first.read(reinterpret_cast<char *>(head.data()), std::streamsize(head.size()))) {
                d.product_code.assign(reinterpret_cast<const char *>(head.data() + 0x150), 16);
                d.product_code.resize(std::strlen(d.product_code.c_str()));
            }
            titles.push_back(d);
            continue;
        }
        const std::vector<uint8_t> header = whole(entry.path() / "ncch.bin");
        if (header.size() < 0x200 || std::memcmp(header.data() + 0x100, "NCCH", 4)) continue;
        Title t;
        std::memcpy(&t.id, header.data() + 0x118, sizeof t.id);
        const uint32_t category = uint32_t(t.id >> 32);
        t.media = category == 0x00040010 || category == 0x00040030 ? MEDIA_NAND : MEDIA_SD;
        t.product_code.assign(reinterpret_cast<const char *>(header.data() + 0x150), 16);
        t.product_code.resize(std::strlen(t.product_code.c_str()));
        t.size = uint64_t(u32(header.data() + 0x104)) * MEDIA_UNIT;
        t.icon = entry.path() / "icon.bin";
        t.banner = entry.path() / "banner.bin";
        if (!std::filesystem::exists(t.icon, ec)) continue;
        if (std::filesystem::exists(entry.path() / "content.cxi", ec)) t.content = entry.path() / "content.cxi";
        // a system application or applet has its manual even before it is native (the Browser's program
        // is an applet module, not here)
        if (std::filesystem::exists(entry.path() / "manual.cfa", ec)) t.manual = entry.path() / "manual.cfa";
        t.version = title_version(entry.path());
        if (std::any_of(found.begin(), found.end(), [&](const Title &o) { return o.id == t.id; })) continue;
        titles.push_back(t);
        // its update (tools/install_cia.py, cia_installer.h: update.cxi + update.json next to the game) is a
        // title of its own on the SD card, 0004000e..., as the console lists it: the HOME Menu compares
        // its version with the version list (mmVerDl) and, without it, says a new update is out
        const std::filesystem::path updated = category == 0x00040010 ? native_build::update_folder(t.id) : entry.path();
        if (const std::vector<uint8_t> update = whole(updated / "update.json"); !update.empty()) {
            Title u;
            u.id = (t.id & ~(0xFFFFull << 32)) | (0x0004000Eull << 32);
            u.media = MEDIA_SD;
            u.content = updated / "update.cxi";
            u.size = std::filesystem::file_size(u.content, ec);
            if (ec) u.size = 0, ec.clear();
            const std::string json(update.begin(), update.end());
            const size_t at = json.find("\"version\":");
            u.version = at == std::string::npos ? 0 : uint16_t(std::strtoul(json.c_str() + at + 10, nullptr, 10));
            std::vector<uint8_t> head(0x200);
            std::ifstream program(u.content, std::ios::binary);
            if (program.read(reinterpret_cast<char *>(head.data()), std::streamsize(head.size()))) {
                u.product_code.assign(reinterpret_cast<const char *>(head.data() + 0x150), 16);
                u.product_code.resize(std::strlen(u.product_code.c_str()));
            }
            if (std::none_of(found.begin(), found.end(), [&](const Title &o) { return o.id == u.id; })) titles.push_back(u);
        }
    }
    std::sort(titles.begin(), titles.end(), [](const Title &a, const Title &b) { return a.id < b.id; });
    for (const Title &t : titles) {
        LOG("titles: %08x%08x %s (%s)", uint32_t(t.id >> 32), uint32_t(t.id), t.product_code.c_str(),
            t.media == MEDIA_NAND ? "NAND" : "SD");
        found.push_back(t);
    }
}

// the native ports' list is followed by what was installed and the system's applications
void add_installed(const std::filesystem::path &directory, std::vector<Title> &found) {
    add_folder(native_build::nand() / "title", found);
    add_folder(directory / "system-apps", found);
    for (const ds_titles::Game &g : ds_titles::scan(luma::sd_root())) { // DS games on the SD card
        Title t;
        t.id = g.id;
        t.media = MEDIA_NAND; // where the console has its DS titles
        t.ds = g.file;
        t.size = g.size;
        t.product_code = g.code.empty() ? "TWL-N-HOMEBREW" : "TWL-N-" + g.code;
        LOG("titles: %08x%08x %s (DS)", uint32_t(t.id >> 32), uint32_t(t.id), t.product_code.c_str());
        found.push_back(t);
    }
    // a New 3DS has its own Internet Browser (0004003020009402, SKATER) and the HOME Menu opens that
    // one: without it, it asks for a system update. The native Browser stands for it (the host opens it
    // by its applet id, 0x114, whichever title it is)
    if (console_model::is_new()) {
        constexpr uint64_t OLD_BROWSER = 0x0004003000009402ull, NEW_BROWSER = 0x0004003020009402ull;
        auto old = std::find_if(found.begin(), found.end(), [](const Title &t) { return t.id == OLD_BROWSER; });
        if (old != found.end() && std::none_of(found.begin(), found.end(), [](const Title &t) { return t.id == NEW_BROWSER; })) {
            Title browser = *old;
            browser.id = NEW_BROWSER;
            found.push_back(browser);
            LOG("titles: %08x%08x the New 3DS's Browser: the native one", uint32_t(NEW_BROWSER >> 32), uint32_t(NEW_BROWSER));
        }
    }
}
} // namespace

namespace {
// what nand/title holds: a title installed or removed while the menu runs (FBI, am:net) changes it
std::string nand_stamp() {
    std::string stamp;
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(native_build::nand() / "title", ec))
        if (std::filesystem::exists(entry.path() / "icon.bin", ec) || std::filesystem::exists(entry.path() / "contents.txt", ec)) stamp += entry.path().filename().string() + ";";
    for (const ds_titles::Game &g : ds_titles::scan(luma::sd_root())) {
        char id[20];
        std::snprintf(id, sizeof id, "%016llx;", (unsigned long long)g.id);
        stamp += id;
    }
    return stamp;
}

std::vector<Title> scan() {
    return [] {
        std::vector<Title> found;
        const char *base = SDL_GetBasePath();
        const auto directory = std::filesystem::u8path(base ? base : ".");
        add_installed(directory, found);
        return found;
    }();
}

// every list made stays: a Title found in an earlier one is still valid
std::vector<std::unique_ptr<std::vector<Title>>> &lists() {
    static std::vector<std::unique_ptr<std::vector<Title>>> all;
    return all;
}
std::string stamp;
} // namespace

const std::vector<Title> &installed() {
    if (lists().empty()) {
        stamp = nand_stamp();
        lists().push_back(std::make_unique<std::vector<Title>>(scan()));
    }
    return *lists().back();
}

bool refresh() {
    installed();
    std::string now = nand_stamp();
    if (now == stamp) return false;
    stamp = std::move(now);
    lists().push_back(std::make_unique<std::vector<Title>>(scan()));
    LOG("titles: nand/title changed, %zu titles", lists().back()->size());
    return true;
}

const Title *find(uint64_t id) {
    for (const Title &t : installed())
        if (t.id == id) return &t;
    return nullptr;
}

namespace {
std::vector<uint8_t> exefs_file_as_is(const Title &title, const std::string &name, bool lend = true);
}

// The icon (SMDH) of a title with every region allowed (its region lockout, 0x2018): the menu hides the
// titles of other regions, as a console without Luma3DS's region-free patch does (a European Minecraft
// on this American menu). The program itself isn't changed.
std::vector<uint8_t> exefs_file(const Title &title, const std::string &name) {
    std::vector<uint8_t> data = exefs_file_as_is(title, name);
    if (name == "icon" && data.size() >= 0x201C && std::memcmp(data.data(), "SMDH", 4) == 0) {
        const uint32_t all = 0x7FFFFFFF;
        std::memcpy(data.data() + 0x2018, &all, 4);
    }
    return data;
}

namespace {
std::vector<uint8_t> lent_logo();
std::vector<uint8_t> exefs_file_as_is(const Title &title, const std::string &name, bool lend) {
    if (title.content.empty()) { // only its icon and banner are here
        if (name == "icon") return whole(title.icon);
        if (name == "banner") return whole(title.banner);
        // the menu reads a title's logo before it starts it, and stops for good without one: the
        // first title with its whole NCCH lends its own
        return name == "logo" ? lent_logo() : std::vector<uint8_t>{};
    }
    std::ifstream f(title.content, std::ios::binary);
    uint8_t header[0x200], table[0x200];
    if (!f || !read(f, 0, header, sizeof header)) return {};
    const uint64_t exefs = uint64_t(u32(header + 0x1A0)) * MEDIA_UNIT;
    if (!exefs || !read(f, exefs, table, sizeof table)) return {};
    for (int i = 0; i < 8; i++) {
        const uint8_t *e = table + i * 16;
        char entry[9] = {};
        std::memcpy(entry, e, 8);
        if (name != entry || u32(e + 12) > 0x1000000) continue;
        std::vector<uint8_t> data(u32(e + 12));
        if (!read(f, exefs + sizeof table + u32(e + 8), data.data(), data.size())) return {};
        return data;
    }
    if (name != "logo") return {};
    // newer titles keep it in the NCCH's own logo region; some homebrew has none: another title's
    if (const uint64_t at = uint64_t(u32(header + 0x198)) * MEDIA_UNIT, size = uint64_t(u32(header + 0x19C)) * MEDIA_UNIT;
        at && size && size <= 0x100000) {
        std::vector<uint8_t> data(size);
        if (read(f, at, data.data(), data.size())) return data;
    }
    return lend ? lent_logo() : std::vector<uint8_t>{};
}
std::vector<uint8_t> lent_logo() {
    for (const bool system : {true, false}) // the console's own applications have the plain one
        for (const Title &t : installed())
            if (!t.content.empty() && (uint32_t(t.id >> 32) == 0x00040010) == system)
                if (auto data = exefs_file_as_is(t, "logo", false); !data.empty()) return data;
    return {};
}
} // namespace

// the RomFS level 3 of the NCCH (a CFA) at path
std::vector<uint8_t> romfs_of(const std::filesystem::path &path) {
    std::ifstream f(path, std::ios::binary);
    uint8_t header[0x200], ivfc[0x60];
    if (!f || !read(f, 0, header, sizeof header) || std::memcmp(header + 0x100, "NCCH", 4)) return {};
    const uint64_t romfs = uint64_t(u32(header + 0x1B0)) * MEDIA_UNIT, size = uint64_t(u32(header + 0x1B4)) * MEDIA_UNIT;
    if (!romfs || !read(f, romfs, ivfc, sizeof ivfc) || std::memcmp(ivfc, "IVFC", 4)) return {};
    // level 3 follows the header and the master hash, aligned to its block size
    uint64_t level3_size;
    std::memcpy(&level3_size, ivfc + 0x44, sizeof level3_size);
    const uint32_t block = 1u << std::min<uint32_t>(u32(ivfc + 0x4C), 20);
    const uint64_t level3 = (0x60 + u32(ivfc + 8) + block - 1) / block * block;
    if (level3 + level3_size > size || level3_size > 0x20000000) return {};
    std::vector<uint8_t> data(level3_size);
    if (!read(f, romfs + level3, data.data(), data.size())) return {};
    return data;
}


std::vector<uint8_t> manual_romfs(const Title &title) { return romfs_of(title.manual); }

std::filesystem::path system_data(uint64_t id) {
    const char *base = SDL_GetBasePath();
    char name[24];
    std::snprintf(name, sizeof name, "%016llx.cfa", static_cast<unsigned long long>(id));
    const auto path = std::filesystem::u8path(base ? base : ".") / "system-data" / name;
    std::error_code ec;
    return std::filesystem::exists(path, ec) ? path : std::filesystem::path{};
}

std::vector<uint8_t> system_data_romfs(uint64_t id) {
    const auto path = system_data(id);
    return path.empty() ? std::vector<uint8_t>{} : romfs_of(path);
}

std::vector<uint8_t> ds_whitelist() {
    std::set<std::array<uint8_t, 5>> games;
    for (const Title &t : installed()) {
        if (t.ds.empty()) continue;
        uint8_t head[0x20] = {};
        if (std::ifstream(t.ds, std::ios::binary).read(reinterpret_cast<char *>(head), sizeof head))
            games.insert({head[0x0C], head[0x0D], head[0x0E], head[0x0F], head[0x1E]});
    }
    std::vector<uint8_t> list(0x88 + games.size() * 48);
    std::memcpy(list.data(), "NDHT", 4);
    const uint32_t count = uint32_t(games.size());
    std::memcpy(&list[0x84], &count, 4);
    size_t at = 0x88;
    for (const auto &g : games) std::copy(g.begin(), g.end(), list.begin() + std::ptrdiff_t(at)), at += 48;
    return list;
}

} // namespace titles
