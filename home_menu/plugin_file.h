#pragma once
// Which plugin (.3gx) Luma3DS would load for a title: the first in <sd>/luma/plugins/<ID>/, or default.3gx
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <vector>

namespace plugins {

inline std::filesystem::path own_file(const std::filesystem::path &sd, uint64_t title) { // the title's; empty: none
    char id[17];
    std::snprintf(id, sizeof id, "%016llX", (unsigned long long)title);
    std::error_code ec;
    std::vector<std::filesystem::path> found;
    for (const auto &e : std::filesystem::directory_iterator(sd / "luma" / "plugins" / id, ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".3gx") found.push_back(e.path());
    return found.empty() ? std::filesystem::path() : *std::min_element(found.begin(), found.end());
}
inline std::filesystem::path file_for(const std::filesystem::path &sd, uint64_t title) {
    std::filesystem::path p = own_file(sd, title);
    std::error_code ec;
    if (p.empty() && std::filesystem::is_regular_file(sd / "luma" / "plugins" / "default.3gx", ec)) p = sd / "luma" / "plugins" / "default.3gx";
    return p;
}

} // namespace plugins
