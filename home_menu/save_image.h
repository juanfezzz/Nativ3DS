// The saves as the console keeps them on its SD card: one file a title, title/<id>/data/00000001.sav. System
// Settings copies that file to its folder backup/ («Copias de datos de guardado»), and back to restore it.
// Here a save is a folder, so the file is made from it when Settings looks for it, and a restored one is
// taken apart once it is whole: its folder is changed in one go, or not at all. (Included by hle/fs.cpp.)
//
//   "HMSAVE1\0", u64 bytes after the head, SHA-256 of them; then, one after another:
//   u32 kind (0 folder, 1 file), u32 bytes of the name, u64 bytes of the file, the name, the file
#pragma once

namespace save_image {

constexpr uint64_t SETTINGS = 0x0004001000021000;
constexpr char MAGIC[8] = "HMSAVE1";
constexpr size_t HEAD = 8 + 8 + 32;

// the title whose data folder (or its file) a path of the SD card is; 0: none
inline uint64_t title_of(const std::string &path, bool file) {
    if (dump().program_id() != SETTINGS) return 0;
    const size_t at = path.find("/title/");
    if (path.rfind("/Nintendo 3DS/", 0) != 0 || at == std::string::npos) return 0;
    std::string rest = path.substr(at + 7); // hhhhhhhh/llllllll/data[/00000001.sav]
    while (!rest.empty() && rest.back() == '/') rest.pop_back();
    if (rest.size() < 22 || rest[8] != '/' || rest.compare(17, 5, "/data") != 0 || rest.substr(22) != (file ? "/00000001.sav" : "")) return 0;
    const std::string id = rest.substr(0, 8) + rest.substr(9, 8);
    if (id.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) return 0;
    return std::strtoull(id.c_str(), nullptr, 16);
}

// where the title's save/ is, with what else belongs to it
inline fs::path folder_of(uint64_t title) {
    return platform::game_dir(title);
}

inline bool belongs(const std::string &name) { return name == "save_format.bin" || (name.rfind("save_secure_value_", 0) == 0 && name.find('/') == std::string::npos); }

inline void put(std::vector<uint8_t> &out, const void *data, size_t size) {
    out.insert(out.end(), static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + size);
}

// makes the file from the folder; nothing if the title has no save
inline void show(uint64_t title, const fs::path &file) {
    std::error_code ec;
    const fs::path root = folder_of(title);
    if (!fs::is_directory(root / "save", ec)) return;
    std::vector<fs::path> all;
    for (const auto &e : fs::directory_iterator(root, ec))
        if (e.is_regular_file(ec) && belongs(e.path().filename().string())) all.push_back(e.path());
    for (const auto &e : fs::recursive_directory_iterator(root / "save", ec)) all.push_back(e.path());
    if (ec) {
        LOG("fs: the save of %016llx can't be read: %s", (unsigned long long)title, ec.message().c_str());
        return;
    }
    std::sort(all.begin(), all.end());
    std::vector<uint8_t> out(HEAD);
    for (const fs::path &p : all) {
        const auto name = p.lexically_relative(root).generic_u8string();
        const bool folder = fs::is_directory(p, ec);
        std::vector<char> data;
        if (!folder) {
            std::ifstream in(p, std::ios::binary);
            data.assign(std::istreambuf_iterator<char>(in), {});
            if (!in || data.size() != fs::file_size(p, ec)) {
                LOG("fs: the save of %016llx can't be read whole", (unsigned long long)title);
                return;
            }
        }
        const uint32_t head[2] = {folder ? 0u : 1u, uint32_t(name.size())};
        const uint64_t size = data.size();
        put(out, head, 8), put(out, &size, 8), put(out, name.data(), name.size()), put(out, data.data(), data.size());
    }
    const uint64_t size = out.size() - HEAD;
    std::memcpy(out.data(), MAGIC, 8), std::memcpy(out.data() + 8, &size, 8);
    sha256(out.data() + HEAD, size, out.data() + 16);
    fs::create_directories(file.parent_path(), ec);
    std::ofstream(file, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char *>(out.data()), std::streamsize(out.size()));
    LOG("fs: the save of %016llx as one file: %zu bytes, %zu files and folders", (unsigned long long)title, out.size(), all.size());
}

// the file has done its work: it goes, with the folders made for it
inline void hide(const fs::path &file) {
    std::error_code ec;
    fs::remove(file, ec);
    fs::path p = file.parent_path();
    for (int i = 0; i < 4 && fs::is_empty(p, ec) && !ec; i++, p = p.parent_path()) fs::remove(p, ec); // data, low, high, title
}

// the file has been written: it becomes the title's save, if it is whole (true: it did)
inline bool restore(uint64_t title, const fs::path &file) {
    std::vector<uint8_t> in;
    {
        std::ifstream f(file, std::ios::binary);
        in.assign(std::istreambuf_iterator<char>(f), {});
    }
    uint64_t size = 0;
    if (in.size() < HEAD || std::memcmp(in.data(), MAGIC, 8)) return false; // being made still, or not one of ours
    std::memcpy(&size, in.data() + 8, 8);
    uint8_t hash[32];
    if (size != in.size() - HEAD) return false;
    sha256(in.data() + HEAD, size, hash);
    if (std::memcmp(hash, in.data() + 16, 32)) return false;
    std::error_code ec;
    const fs::path root = folder_of(title), fresh = root / "save.new", old = root / "save.old";
    fs::remove_all(fresh, ec), fs::remove_all(old, ec);
    fs::create_directories(fresh / "save", ec);
    bool good = !ec;
    std::vector<fs::path> beside;
    for (size_t at = HEAD; good && at < in.size();) {
        uint32_t head[2];
        uint64_t bytes = 0;
        if (in.size() - at < 16) { good = false; break; }
        std::memcpy(head, in.data() + at, 8), std::memcpy(&bytes, in.data() + at + 8, 8), at += 16;
        if (head[1] > in.size() - at || bytes > in.size() - at - head[1]) { good = false; break; }
        const std::string name(reinterpret_cast<const char *>(in.data() + at), head[1]);
        at += head[1];
        const fs::path relative = fs::u8path(name);
        const bool inside = name.rfind("save/", 0) == 0 && !relative.has_root_path() && name.find_first_of("\\:") == std::string::npos &&
                            std::none_of(relative.begin(), relative.end(), [](const fs::path &p) { return p == ".." || p == "."; });
        if (!inside && !belongs(name)) { good = false; break; }
        const fs::path to = fresh / relative;
        if (!head[0]) fs::create_directories(to, ec), good = !ec;
        else {
            std::ofstream f(to, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char *>(in.data() + at), std::streamsize(bytes));
            f.close();
            good = !f.fail();
            if (!inside) beside.push_back(relative);
        }
        at += bytes;
    }
    if (good && fs::exists(root / "save", ec)) fs::rename(root / "save", old, ec), good = !ec;
    if (good) {
        fs::rename(fresh / "save", root / "save", ec);
        if (ec) { // the one there was, back
            good = false;
            std::error_code again;
            if (fs::exists(old, again)) fs::rename(old, root / "save", again);
        }
    }
    if (good) {
        std::vector<fs::path> gone;
        for (const auto &e : fs::directory_iterator(root, ec))
            if (e.is_regular_file(ec) && belongs(e.path().filename().string())) gone.push_back(e.path());
        for (const fs::path &p : gone) fs::remove(p, ec);
        for (const fs::path &p : beside) fs::rename(fresh / p, root / p, ec);
        fs::remove_all(old, ec);
    }
    fs::remove_all(fresh, ec);
    LOG("fs: the save of %016llx %s", (unsigned long long)title, good ? "is the one of the copy" : "can't be changed for the copy's: it stays as it was");
    return good;
}

} // namespace save_image
