// am:net / am:u: installing a .cia from a program (FBI), as the console's AM does, into the HOME
// Menu's NAND (<dist>/nand/title/<id>/, the same layout as tools/install_cia.py writes).
//   BeginImportProgram (0x0402) gives a file the program writes the .cia into (<dist>/nand/import/<n>.cia);
//   EndImportProgram (0x0405) installs it with tools/install_cia.py (decrypted with the user's own
//   aes_keys.txt), removes the copy and starts its native build (native_build.h); the menu lists it the
//   next time it asks am:sys (titles::refresh). CancelImportProgram (0x0404) removes the copy.
//   GetProgramInfoFromCia (0x0408), GetSystemMenuDataFromCia (0x0409) and GetRequiredSizeFromCia
//   (0x040D) read a .cia the program opened (its fs file: hle::file_path).
#include "hle/service.h"

#include "am_titles.h"
#include "cia_installer.h"
#include "native_build.h"

#include "log.h"
#include "memory.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace hle {

uint32_t console_device_id(); // act.cpp
std::filesystem::path file_path(kernel::Handle h); // fs.cpp (home_menu/prepare_runtime.py: file_paths)

namespace {
namespace fs = std::filesystem;

constexpr uint32_t ERR_INVALID_CIA = 0xC8A044DC; // AM, invalid content
constexpr uint32_t ERR_INSTALL = 0xD8A08004;     // AM, internal

uint64_t align(uint64_t n, uint64_t a = 64) { return (n + a - 1) / a * a; }
uint32_t be32(const uint8_t *p) { return uint32_t(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint16_t be16(const uint8_t *p) { return uint16_t(p[0] << 8 | p[1]); }

// what the console reads of a .cia: its title, version, contents' size and the SMDH in its meta
struct Cia {
    bool valid = false;
    uint64_t id = 0, size = 0;
    uint16_t version = 0;
    std::vector<uint8_t> smdh;
};

Cia read_cia(const fs::path &path) {
    Cia cia;
    std::ifstream f(path, std::ios::binary);
    uint8_t header[0x20];
    if (!f.read(reinterpret_cast<char *>(header), sizeof header)) return cia;
    // header size, type, version, then the certificates', ticket's, TMD's, meta's and contents' sizes
    uint32_t header_size, certs, ticket, tmd, meta;
    uint64_t content;
    std::memcpy(&header_size, header, 4);
    std::memcpy(&certs, header + 8, 4);
    std::memcpy(&ticket, header + 12, 4);
    std::memcpy(&tmd, header + 16, 4);
    std::memcpy(&meta, header + 20, 4);
    std::memcpy(&content, header + 24, 8);
    if (header_size != 0x2020 || tmd < 0x200 || tmd > 0x100000) return cia;
    const uint64_t at_tmd = align(header_size) + align(certs) + align(ticket);
    std::vector<uint8_t> t(tmd);
    if (!f.seekg(std::streamoff(at_tmd)).read(reinterpret_cast<char *>(t.data()), tmd)) return cia;
    uint32_t body;
    switch (be32(t.data())) {
    case 0x10003: body = 0x240; break;
    case 0x10004: body = 0x140; break;
    case 0x10005: body = 0x80; break;
    default: return cia;
    }
    if (t.size() < body + 0xC4 + 64 * 0x24) return cia;
    cia.id = uint64_t(be32(&t[body + 0x4C])) << 32 | be32(&t[body + 0x50]);
    cia.version = be16(&t[body + 0x9C]);
    const uint32_t count = be16(&t[body + 0x9E]), chunks = body + 0xC4 + 64 * 0x24;
    for (uint32_t i = 0; i < count && chunks + i * 0x30 + 0x10 <= t.size(); i++)
        cia.size += uint64_t(be32(&t[chunks + i * 0x30 + 8])) << 32 | be32(&t[chunks + i * 0x30 + 12]);
    if (meta >= 0x400 + 0x36C0) {
        cia.smdh.resize(0x36C0);
        const uint64_t at_meta = at_tmd + align(tmd) + align(content);
        if (!f.seekg(std::streamoff(at_meta + 0x400)).read(reinterpret_cast<char *>(cia.smdh.data()), 0x36C0))
            cia.smdh.clear();
    }
    cia.valid = true;
    return cia;
}

// runs a command line hidden and waits for it; its exit code (-1 if it didn't start)
int run(std::wstring command, const fs::path &directory) {
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    const std::wstring dir = directory.wstring();
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, dir.c_str(),
                        &si, &pi))
        return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return int(code);
}

// the file a program writes a .cia into, as an fs file
struct CiaFile : Service {
    fs::path path;
    std::fstream file;
    uint64_t written = 0;

    explicit CiaFile(fs::path p) : Service("am cia file"), path(std::move(p)) {
        std::error_code ec;
        fs::create_directories(path.parent_path(), ec);
        file.open(path, std::ios::binary | std::ios::in | std::ios::out | std::ios::trunc);
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0803: { // Write(offset, size, flush flags) from a mapped buffer
            const uint64_t offset = uint64_t(req.arg(0)) | uint64_t(req.arg(1)) << 32;
            const uint32_t len = req.arg(2), desc = req.arg(4), src = req.arg(5);
            file.clear();
            file.seekp(std::streamoff(offset));
            file.write(reinterpret_cast<const char *>(mem::ptr(src)), len);
            written = std::max(written, offset + len);
            auto r = req.reply(2, 2, file ? kernel::RESULT_OK : ERR_INSTALL);
            r.push(file ? len : 0);
            r.push(desc);
            r.push(src);
            break;
        }
        case 0x0804: { // GetSize
            auto r = req.reply(3, 0);
            r.push64(written);
            break;
        }
        case 0x0805: // SetSize
        case 0x0808: // Close (the program then ends or cancels the import with its handle)
        case 0x0809: // Flush
            file.flush();
            req.reply(1, 0);
            break;
        default: unimplemented(*this, req);
        }
    }

    void close() {
        if (file.is_open()) file.close();
    }
};

struct AmNet : Service {
    uint32_t imports = 0;

    explicit AmNet(const char *name) : Service(name) {}

    static std::shared_ptr<CiaFile> import_file(kernel::Handle h) {
        auto s = kernel::get<kernel::Session>(h);
        return s ? std::dynamic_pointer_cast<CiaFile>(s->service) : nullptr;
    }

    static void delete_program(uint64_t id) {
        const fs::path folder = native_build::nand() / "title" / native_build::hex(id);
        std::error_code ec;
        // a downloadable content title has its list instead of a program
        if (id && (fs::exists(folder / "ncch.bin", ec) || (uint32_t(id >> 32) == dlc::CATEGORY && fs::exists(folder / "contents.txt", ec)))) {
            fs::remove_all(folder, ec);
            LOG("am: DeleteProgram %016llx", static_cast<unsigned long long>(id));
        }
    }

    // installed here (cia_installer.h, no Python), without the kernel lock (a game takes a while); what
    // happened goes to nand/import/install.log as well
    static bool install(Request &req, const fs::path &cia) {
        const fs::path dist = native_build::dist();
        req.lock->unlock();
        const cia_installer::Result r = cia_installer::install(cia, dist);
        req.lock->lock();
        std::ofstream(native_build::import_dir() / "install.log", std::ios::app) << r.message << "\n";
        LOG("am: %s", r.message.c_str());
        return r.ok;
    }

    void handle(Request &req) override {
        switch (req.id()) {
        case 0x0007: // DeleteTicket(title id): tickets aren't kept apart from the title
            req.reply(1, 0);
            break;
        case 0x000A: { // GetDeviceId -> 0, device id: the console's, the one act gives the account server
            const uint32_t id = console_device_id();
            LOG("am: GetDeviceId: %s", id ? "the console's" : "none (no otp.bin in the identity folder)");
            auto r = req.reply(3, 0);
            r.push(0);
            r.push(id);
            break;
        }
        case 0x0014: // DoCleanup(media)
        case 0x0018: // InitializeTitleDatabase(media, overwrite)
            req.reply(1, 0);
            break;
        case 0x0013: { // NeedsCleanup(media): no
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0019: { // QueryAvailableTitleDatabase(media): yes
            auto r = req.reply(2, 0);
            r.push(1);
            break;
        }
        case 0x040F: // UpdateFirmwareAuto: there is no firmware to update
            req.reply(1, 0);
            break;
        case 0x0822: { // GetNumCurrentContentInfos (of the import under way)
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        // DSi software kept on the SD card: none was ever moved there
        case 0x001B: // ExportTwlBackup
        case 0x001C: // ImportTwlBackup
        case 0x001E: // ReadTwlBackupInfo
        case 0x0028: // ReadTwlBackupInfoEx
            am_titles::echo(req, 0xD8A083FA, 0, false); // am: not found
            break;
        case 0x0418:   // BeginImportProgramForOverWrite(media): a title installed again replaces itself anyway
        case 0x0402: { // BeginImportProgram(media) -> the file to write the .cia into
            const fs::path path = native_build::import_dir() / ("import-" + std::to_string(imports++) + ".cia");
            auto file = std::make_shared<CiaFile>(path);
            LOG("am: BeginImportProgram(media %u) -> %s", req.arg(0), native_build::utf8(path).c_str());
            if (!file->file) {
                req.reply(1, 0, ERR_INSTALL);
                break;
            }
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(std::make_shared<kernel::Session>(file))}, true);
            break;
        }
        case 0x0404: { // CancelImportProgram(file)
            if (auto file = import_file(req.arg(1))) {
                file->close();
                std::error_code ec;
                fs::remove(file->path, ec);
                LOG("am: CancelImportProgram (%llu bytes written)", static_cast<unsigned long long>(file->written));
            }
            req.reply(1, 0);
            break;
        }
        case 0x0405: { // EndImportProgram(file): installed, then made native in the background
            auto file = import_file(req.arg(1));
            if (!file) {
                req.reply(1, 0, ERR_INSTALL);
                break;
            }
            file->close();
            const Cia cia = read_cia(file->path);
            LOG("am: EndImportProgram %016llx v%u (%llu bytes)", static_cast<unsigned long long>(cia.id), cia.version,
                static_cast<unsigned long long>(file->written));
            bool ok = cia.valid && install(req, file->path);
            std::error_code ec;
            fs::remove(file->path, ec);
            if (ok) {
                std::string why;
                native_build::start(native_build::game_of(cia.id), why);
                LOG("am: %016llx installed; native program: %s", static_cast<unsigned long long>(cia.id), why.c_str());
            }
            req.reply(1, 0, ok ? kernel::RESULT_OK : cia.valid ? ERR_INSTALL : ERR_INVALID_CIA);
            break;
        }
        case 0x0408: { // GetProgramInfoFromCia(media, file) -> title id, size, version, type
            const Cia cia = read_cia(file_path(req.arg(2)));
            LOG("am: GetProgramInfoFromCia -> %016llx v%u", static_cast<unsigned long long>(cia.id), cia.version);
            auto r = req.reply(7, 0, cia.valid ? kernel::RESULT_OK : ERR_INVALID_CIA);
            r.push64(cia.id);
            r.push64(cia.size);
            r.push(cia.version);
            r.push(0);
            break;
        }
        case 0x0409: { // GetSystemMenuDataFromCia(file, buffer): its SMDH
            const Cia cia = read_cia(file_path(req.arg(1)));
            const uint32_t desc = req.arg(2), dest = req.arg(3), room = desc >> 4;
            if (!cia.smdh.empty()) std::memcpy(mem::ptr(dest), cia.smdh.data(), std::min<size_t>(room, cia.smdh.size()));
            auto r = req.reply(1, 2, cia.smdh.empty() ? ERR_INVALID_CIA : kernel::RESULT_OK);
            r.push(desc);
            r.push(dest);
            break;
        }
        case 0x040D: { // GetRequiredSizeFromCia(media, file)
            const Cia cia = read_cia(file_path(req.arg(2)));
            auto r = req.reply(3, 0, cia.valid ? kernel::RESULT_OK : ERR_INVALID_CIA);
            r.push64(cia.size);
            break;
        }
        case 0x0029: { // DeleteUserProgramsAtomically(media, count; title ids): Configuración's, several at once
            for (uint32_t i = 0; i < std::min(req.arg(1), (req.arg(2) >> 4) / 8); i++) delete_program(am_titles::id_at(req.arg(3) + i * 8));
            am_titles::echo(req, 0, 0, false);
            break;
        }
        case 0x0004:   // DeleteUserProgram(media, title id): Configuración's data management
        case 0x0410: { // DeleteProgram(media, title id): a title installed here (nand/title), never the system's
            delete_program(uint64_t(req.arg(2)) << 32 | req.arg(1));
            req.reply(1, 0);
            break;
        }
        default:
            if (!am_titles::handle(req)) unimplemented(*this, req); // the installed titles, for FBI
        }
    }
};
} // namespace

void register_cia_install() {
    register_service({"am:net"}, std::make_shared<AmNet>("am:net"));
    register_service({"am:sys"}, std::make_shared<AmNet>("am:sys")); // Configuración, eShop (the menu has its own)
    register_service({"am:u"}, std::make_shared<AmNet>("am:u"));
}

} // namespace hle
