// Downloadable content (titles 0004008c...): nand/title/<id>/ with contents.txt (cia_installer.h) and
// each content decrypted as <index>.cfa. A content is only given to the game if its ticket has the right.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace dlc {

constexpr uint32_t CATEGORY = 0x0004008C;

struct Content {
    uint16_t index = 0, type = 0; // the TMD's
    uint32_t id = 0;
    uint64_t size = 0;
    bool here = false, owned = false; // the CIA had it; the ticket's content rights have it
};

struct Info {
    uint16_t version = 0;
    uint64_t ticket = 0;
    std::vector<Content> contents;
};

// contents.txt: "version <n> ticket <hex>", then a line per content: index id type size here owned
inline Info read(const std::filesystem::path &folder) {
    Info info;
    std::ifstream f(folder / "contents.txt");
    std::string line, word;
    if (!std::getline(f, line)) return info;
    std::istringstream head(line);
    head >> word >> info.version >> word >> std::hex >> info.ticket;
    while (std::getline(f, line)) {
        std::istringstream s(line);
        Content c;
        int here = 0, owned = 0;
        if (s >> c.index >> std::hex >> c.id >> c.type >> std::dec >> c.size >> here >> owned) {
            c.here = here, c.owned = owned;
            info.contents.push_back(c);
        }
    }
    return info;
}

// the list again, after a content went (written whole, then in its place)
inline bool write(const std::filesystem::path &folder, const Info &info) {
    const auto next = folder / "contents.txt.tmp";
    {
        std::ofstream f(next, std::ios::binary | std::ios::trunc);
        f << "version " << info.version << " ticket " << std::hex << info.ticket << std::dec << "\n";
        for (const Content &c : info.contents)
            f << c.index << " " << std::hex << c.id << " " << c.type << std::dec << " " << c.size << " " << c.here << " " << c.owned << "\n";
        if (!f.flush()) return false;
    }
    std::error_code ec;
    std::filesystem::rename(next, folder / "contents.txt", ec);
    return !ec;
}

inline std::filesystem::path content_path(const std::filesystem::path &folder, uint16_t index) {
    return folder / (std::to_string(index) + ".cfa");
}

} // namespace dlc
