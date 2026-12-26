"""The file system's commands that few programs ask for (prepare_runtime.py; 3dbrew "Filesystem services"):
the lists of extra and system saves with their icons (FBI, Checkpoint, System Settings), the game card's slot
(empty), hashes, and the paths and state of the SD card."""


def more_services(edit):
    # the first games (Ocarina of Time 3D) make their save with the older command, always for themselves
    edit("hle/fs.cpp",
         ("            if (req.arg(0) == SAVE_DATA) {\n                std::error_code ec;\n                fs::remove_all(save_root(), ec);",
          """            if (req.id() == 0x080F || req.arg(0) == SAVE_DATA) {
                std::error_code ec;
                const int at = req.id() == 0x080F ? 0 : 3; // size in blocks, dirs, files, their buckets, duplicate data
                const uint32_t made[4] = {req.arg(at) * 512, req.arg(at + 1), req.arg(at + 2), req.arg(at + 5) & 0xFF};
                std::ofstream(game_root() / "save_format.bin", std::ios::binary).write(reinterpret_cast<const char *>(made), sizeof made);
                fs::remove_all(save_root(), ec);"""),
         ("        case 0x084C: // FormatSaveData(",
          "        case 0x080F: // FormatThisUserSaveData(blocks, dirs, files, buckets, buckets, duplicate data)\n        case 0x084C: // FormatSaveData("),
         # what the save (and the extdata) was made with: Super Mario Maker and Swapdoodle compare it, and format again if it differs
         ("""            auto r = req.reply(5, 0);
            r.push(512 << 10);
            r.push(32);
            r.push(32);
            r.push(0);
""", """            uint32_t made[4] = {512 << 10, 32, 32, 0};
            if (req.arg(0) == SAVE_DATA) {
                uint32_t kept[4];
                if (std::ifstream(game_root() / "save_format.bin", std::ios::binary).read(reinterpret_cast<char *>(kept), sizeof kept))
                    std::copy(kept, kept + 4, made);
            } else if (const Path path = read_path(req.arg(1), req.arg(2), req.arg(4)); req.arg(0) == EXT_SAVE_DATA && path.data.size() >= 12) {
                uint32_t id[2], kept[4]; // (its size isn't told: 0)
                std::memcpy(id, path.data.data() + 4, 8);
                fs::path record = extdata_root(id[0], id[1]);
                record += ".format";
                if (std::ifstream(record, std::ios::binary).read(reinterpret_cast<char *>(kept), sizeof kept))
                    std::copy(kept, kept + 4, made);
            }
            auto r = req.reply(5, 0);
            for (uint32_t v : made) r.push(v);
"""))
    # Settings' copies of the saves (save_image.h)
    edit("hle/fs.cpp",
         ("// ---- files ----\n", '#include "save_image.h"\n\n// ---- files ----\n'),
         ("    fs::path host_path;\n\n    File()",
          "    fs::path host_path;\n    uint64_t save_of = 0; // a title's save as one file\n    bool save_written = false;\n"
          "    void save_done() {\n        if (!save_of) return;\n        host.close();\n"
          "        if (!save_written || save_image::restore(save_of, host_path)) save_image::hide(host_path);\n        save_of = 0;\n    }\n"
          "    ~File() override { save_done(); }\n\n    File()"),
         ("        case 0x0808: // Close\n            host.close();\n", "        case 0x0808: // Close\n            host.close();\n            save_done();\n"),
         ("            if (p) p = fill_version(*a, *p);\n",
          "            if (p) p = fill_version(*a, *p);\n"
          "            if (const uint64_t title = p && a->id == SDMC ? save_image::title_of(path.text(), false) : 0) save_image::show(title, *p / \"00000001.sav\");\n"),
         ("        if (!write && !create) p = fill_version(a, *p);\n",
          "        if (!write && !create) p = fill_version(a, *p);\n"
          "        const uint64_t save_of = a.id == SDMC ? save_image::title_of(path.text(), true) : 0;\n"
          "        if (save_of && (!write || !fs::exists(*p)) && !create) save_image::show(save_of, *p);\n"),
         ("        f->host_path = *p;\n        f->host.open(", "        f->host_path = *p;\n        f->save_of = save_of, f->save_written = write;\n        f->host.open("))
    # the NAND's /rw and /ro as archives (homebrew: NetPass keeps its password in nand:/netpass)
    edit("hle/fs.cpp", ("""        case SDMC: {
""", """        case 0x1234567D:   // the NAND's read and write part
        case 0x1234567E: { // and its read-only one
            const fs::path root = platform::state_dir() / (id == 0x1234567D ? "nand_rw" : "nand_ro");
            fs::create_directories(root);
            *out = {id, root};
            return kernel::RESULT_OK;
        }
        case SDMC: {
"""))
    edit("hle/fs.cpp",
         ("class FsUser" if "class FsUser" in edit.read("hle/fs.cpp") else "struct FsUser",
          """// the folders of `root` named by a hexadecimal id of 8 or 16 digits: extra saves, the system's saves
std::vector<uint64_t> saves_in(const fs::path &root) {
    std::vector<uint64_t> ids;
    std::error_code ec;
    for (auto &e : fs::directory_iterator(root, ec)) {
        const std::string name = e.path().filename().string();
        if (e.is_directory(ec) && (name.size() == 8 || name.size() == 16) && name.find_first_not_of("0123456789abcdef") == std::string::npos)
            ids.push_back(std::strtoull(name.c_str(), nullptr, 16));
    }
    std::sort(ids.begin(), ids.end());
    return ids;
}
// an extra save's icon, given when it is made: beside its folder
fs::path icon_of(fs::path root) { return root += ".icon"; }
void keep_format(fs::path root, uint32_t dirs, uint32_t files) {
    const uint32_t made[4] = {0, dirs, files, 0};
    std::ofstream(root += ".format", std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char *>(made), sizeof made);
}
void keep_icon(const fs::path &root, uint32_t size, uint32_t desc, uint32_t address) {
    size = std::min(size, desc >> 4);
    if (!size || !address || size > 0x10000) return;
    std::ofstream(icon_of(root), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char *>(mem::ptr(address)), size);
}

""" + ("class FsUser" if "class FsUser" in edit.read("hle/fs.cpp") else "struct FsUser")),
         ("""            LOG("fs: created extra save data %s", root.string().c_str());
""", """            keep_icon(root, req.arg(8), req.arg(9), req.arg(10));
            keep_format(root, req.arg(4), req.arg(5));
            LOG("fs: created extra save data %s", root.string().c_str());
"""),
         ("""            LOG("fs: created extra save data %08x%08x", req.arg(2), req.arg(1));
""", """            keep_icon(extdata_root(req.arg(1), req.arg(2)), req.arg(3), req.arg(6), req.arg(7));
            keep_format(extdata_root(req.arg(1), req.arg(2)), req.arg(4), req.arg(5));
            LOG("fs: created extra save data %08x%08x", req.arg(2), req.arg(1));
"""),
         ("""            std::error_code ec;
            fs::remove_all(extdata_root(req.arg(1), req.arg(2)), ec);
            req.reply(1, 0);
            break;
        }
""", """            std::error_code ec;
            fs::remove_all(extdata_root(req.arg(1), req.arg(2)), ec);
            fs::remove(icon_of(extdata_root(req.arg(1), req.arg(2))), ec);
            req.reply(1, 0);
            break;
        }
        case 0x0835: { // DeleteExtSaveData of the first systems (media, id)
            std::error_code ec;
            const fs::path root = extdata_root(req.arg(1), 0);
            const bool there = fs::exists(root, ec);
            if (there) fs::remove_all(root, ec), fs::remove(icon_of(root), ec);
            LOG("[fs] DeleteExtSaveData(%08x)%s", req.arg(1), there ? "" : ": there is none");
            req.reply(1, 0, there ? kernel::RESULT_OK : ERR_EXTDATA_NOT_FOUND);
            break;
        }
        case 0x0853: { // ReadExtSaveDataIcon(media, id low, id high, unknown, size; icon) -> bytes read
            const fs::path file = icon_of(extdata_root(req.arg(1), req.arg(2)));
            const uint32_t desc = req.arg(5), to = req.arg(6);
            std::ifstream f(file, std::ios::binary);
            std::vector<char> icon(std::min(req.arg(4), desc >> 4));
            if (f) f.read(icon.data(), std::streamsize(icon.size()));
            const uint32_t n = f.gcount() > 0 ? uint32_t(f.gcount()) : 0;
            if (n) std::memcpy(mem::ptr(to), icon.data(), n);
            auto r = req.reply(2, 2, n ? kernel::RESULT_OK : ERR_FILE_NOT_FOUND);
            r.push(n);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x0855: { // EnumerateExtSaveData(room, media, bytes of an id: 4 or 8, shared; ids) -> how many
            const bool shared = req.arg(3) & 0xFF;
            const uint32_t width = req.arg(2) == 4 ? 4 : 8, desc = req.arg(4), to = req.arg(5), room = std::min(req.arg(0), desc >> 4) / width;
            // the shared ones are the NAND's; the programs' own are the SD card's
            std::vector<uint64_t> ids;
            if (shared == ((req.arg(1) & 0xFF) == 0)) ids = saves_in(platform::state_dir() / "extdata" / (shared ? "shared" : "."));
            const uint32_t n = std::min<uint32_t>(uint32_t(ids.size()), room);
            for (uint32_t i = 0; i < n; i++) std::memcpy(mem::ptr(to + i * width), &ids[i], width);
            LOG("[fs] EnumerateExtSaveData(media %u, shared %u) -> %u", req.arg(1) & 0xFF, shared, n);
            auto r = req.reply(2, 2);
            r.push(n);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x085F: req.reply(1, 0); break; // SwitchCleanupInvalidSaveData: there are none to clean up
        case 0x0860: { // EnumerateSystemSaveData(room; ids of 4 bytes) -> how many
            const std::vector<uint64_t> ids = saves_in(platform::state_dir() / "sysdata");
            const uint32_t desc = req.arg(1), to = req.arg(2);
            const uint32_t n = std::min<uint32_t>(uint32_t(ids.size()), std::min(req.arg(0), desc >> 4) / 4);
            for (uint32_t i = 0; i < n; i++) std::memcpy(mem::ptr(to + i * 4), &ids[i], 4);
            LOG("[fs] EnumerateSystemSaveData -> %u", n);
            auto r = req.reply(2, 2);
            r.push(n);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x083D: { // CheckAuthorityToAccessExtSaveData(media, id, process): yes
            auto r = req.reply(2, 0);
            r.push(1);
            break;
        }
        case 0x0822: // CardSlotPowerOn, CardSlotPowerOff and CardSlotGetCardIFPowerStatus: an empty slot stays off
        case 0x0823:
        case 0x0824:
        case 0x0816: { // GetSdmcFatfsError: none
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x083B: { // GetLegacyRomHeader(media, title id) -> 0x3B4 bytes: the card's in the slot, or a DS title's
            const titles::Title *t = titles::find(uint64_t(req.arg(2)) << 32 | req.arg(1));
            const uint32_t desc = req.arg(3), to = req.arg(4);
            std::vector<char> data(std::min<uint32_t>(desc >> 4, 0x3B4));
            const bool ok = t && !t->ds.empty() && std::ifstream(t->ds, std::ios::binary).read(data.data(), std::streamsize(data.size()));
            if (ok) std::memcpy(mem::ptr(to), data.data(), data.size());
            auto r = req.reply(1, 2, ok ? kernel::RESULT_OK : ERR_FILE_NOT_FOUND);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x0848: { // GetSdmcCtrRootPath(characters; path): the console's folder on its SD card, by two ids
            std::u16string path = u"/Nintendo 3DS/";
            path += std::u16string(32, u'0') + u"/" + std::u16string(32, u'0');
            const uint32_t desc = req.arg(1), to = req.arg(2), room = std::min(req.arg(0), (desc >> 4) / 2);
            if (room) {
                path.resize(std::min<size_t>(path.size(), room - 1));
                std::memcpy(mem::ptr(to), path.c_str(), (path.size() + 1) * 2);
            }
            auto r = req.reply(1, 2);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x084E: { // UpdateSha256Context(state (8), size, 0, 0, last, 0; data) -> SHA-256, 8 words
            const uint32_t desc = req.arg(13), from = req.arg(14), size = std::min(req.arg(8), desc >> 4);
            uint32_t hash[8] = {};
            sha256(size ? mem::ptr(from) : nullptr, size, reinterpret_cast<uint8_t *>(hash));
            auto r = req.reply(9, 2);
            for (uint32_t w : hash) r.push(w);
            r.push(desc);
            r.push(from);
            break;
        }
        // "Format System Memory" of System Settings: this PC's data isn't erased from here
        case 0x0841:   // DeleteSdmcRoot
        case 0x0842:   // DeleteAllExtSaveDataOnNand
        case 0x0843: { // InitializeCtrFileSystem
            LOG("[fs] %s: nothing is erased", req.id() == 0x0841 ? "DeleteSdmcRoot" : req.id() == 0x0842 ? "DeleteAllExtSaveDataOnNand" : "InitializeCtrFileSystem");
            req.reply(1, 0);
            break;
        }
"""),
         ("namespace hle {\nnamespace {\n", "namespace hle {\nvoid sha256(const void *data, size_t size, uint8_t out[32]); // ssl.cpp\nnamespace {\n"),
         ("        case 0x083C:   // GetLegacyBannerData(media, title id) -> buffer: a DS title's icon and names (titles.cpp)\n",
          "        case 0x0879:   // GetLegacyBannerData, a DSi title's (its animated icon follows)\n"
          "        case 0x083C:   // GetLegacyBannerData(media, title id) -> buffer: a DS title's icon and names (titles.cpp)\n"),
         ("            const bool banner = req.id() == 0x083C;\n", "            const bool banner = req.id() == 0x083C || req.id() == 0x0879;\n"))


def console_clock(edit):
    """The date and time System Settings sets (console_clock.h), and "Format System Memory" (format.h)."""
    edit("hle/ptm.cpp",
         ("        case 0x000B: { // GetStepHistory(hours",
          """        case 0x000F: { // GetStepHistoryAll(two sizes; two buffers): the PC takes no steps
            for (int i = 0; i < 2; i++)
                if (req.arg(i) && req.in[4 + i * 2]) std::memset(mem::ptr(req.in[4 + i * 2]), 0, std::min(req.arg(i), req.in[3 + i * 2] >> 4));
            auto r = req.reply(1, 4, 0);
            for (int i = 3; i < 7; i++) r.push(req.in[i]);
            break;
        }
        case 0x000B: { // GetStepHistory(hours"""))
    edit("hle/ptm.cpp",
         ('            if (req.normal_count() == 0) { // ptm:gets GetSystemTime: local time, ms since 2000\n'
          '                const auto now = std::chrono::system_clock::now() + std::chrono::milliseconds(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.time_offset", 0));\n',
          '            if (req.normal_count() == 0) { // ptm:gets GetSystemTime: local time, ms since 2000\n'
          '                const auto now = console_clock::now();\n'),
         ("        case 0x080C: // SetUserTime\n", ""),
         ("        case 0x0409: // RebootAsync\n", ""),
         ("        case 0x0402: // ReplySleepQuery\n",
          """        case 0x0409: // RebootAsync
            LOG("ptm: RebootAsync%s", console_clock::restart_after_format() ? " after the format" : "");
            req.reply(1, 0);
            break;
        case 0x080C: // SetUserTime(ms since 2000, local time)
            console_clock::set_local(platform::state_dir(), int64_t(uint64_t(req.arg(1)) << 32 | req.arg(0)) + 946684800000ll);
            kernel::publish_time();
            LOG("ptm: the clock is set: %lld s from the PC's", (long long)(console_clock::offset_ms() / 1000));
            req.reply(1, 0);
            break;
        case 0x0402: // ReplySleepQuery
"""),
         ("namespace hle {\n", "#include \"console_clock.h\"\n#include \"log.h\"\nnamespace kernel { void publish_time(); }\nnamespace hle {\n"))
    path = "kernel/kernel.cpp"
    text = edit.read(path)
    first = text.index("    // DATETIME_0: the console clock, local time in ms since 1900")
    last = text.index("    k().timer_thread = std::thread(timer_loop);", first)
    edit(path,
         (text[first:last], "    publish_time();\n"),
         ("    guest_paused = paused; // the timer loop looks every 5 ms\n",
          "    guest_paused = paused; // the timer loop looks every 5 ms\n"
          "    if (!paused && published_offset != console_clock::offset_ms()) publish_time(); // set by another program meanwhile\n"),
         ("void set_paused(bool paused) {\n", "void publish_time();\nstatic int64_t published_offset = 0;\nvoid set_paused(bool paused) {\n"),
         ("void run(const GameImage &game) {\n",
          """// The shared page's clock: local time in ms since 1900 and the tick it was read at; programs add the ticks
// since. Two copies: the counter at 0 says which one holds (even: the first), so a change goes in the other
void publish_time() {
    published_offset = console_clock::offset_ms();
    const uint32_t count = mem::read32(mem::SHARED_PAGE), next = count + 1, at = mem::SHARED_PAGE + (next & 1 ? 0x40 : 0x20);
    const uint64_t date_time = uint64_t(console_clock::local_ms() + 2208988800000ll), tick = ticks(); // 1900 to 1970
    const uint32_t words[8] = {uint32_t(date_time), uint32_t(date_time >> 32), uint32_t(tick), uint32_t(tick >> 32),
                               uint32_t(TICKS_PER_SECOND), 0, 0, 0}; // then the tick rate and a tick offset
    for (int i = 0; i < 8; i++) mem::write32(at + 4 * i, words[i]);
    std::atomic_thread_fence(std::memory_order_seq_cst);
    mem::write32(mem::SHARED_PAGE, next);
}

void run(const GameImage &game) {
"""),
         ('#include <SDL3/SDL.h>\n', '#include <SDL3/SDL.h>\n#include "console_clock.h"\n'))
    edit("hle/fs.cpp",
         ('            LOG("[fs] %s: nothing is erased",',
          '            // what it erases is done once the console restarts (format.h); the restart is ns:s RebootSystem\n'
          '            if (req.id() == 0x0843) SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.format", true);\n'
          '            LOG("[fs] %s: left for the restart",'))
