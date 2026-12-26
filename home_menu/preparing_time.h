#pragma once
// How far the making of a native program is (native_build.h), and how long it still takes: install_title.ps1
// says in its log when each half began and how big it is ("@convert", "@compile"), and keeps what the last
// programs took on this PC (build/titles/timings.txt).
#include "native_build.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace preparing {

struct Estimate {
    bool waiting = false;  // for another program's turn
    float so_far = 0, left = 0; // seconds; left 0: not known
};

inline Estimate look(uint64_t id) {
    // what one MB takes (seconds of the first half per MB of code, of the second per MB of C, and MB of C per MB of code)
    double first_rate = 5.7, compile_rate = 0.27, growth = 30.0;
    {
        std::ifstream f(places::source_tree(native_build::dist()) / "build" / "titles" / "timings.txt");
        std::vector<std::array<double, 4>> last;
        for (std::string line; std::getline(f, line);) {
            std::istringstream s(line);
            std::array<double, 4> v{};
            if (s >> v[0] >> v[1] >> v[2] >> v[3] && v[0] > 0 && v[2] > 0) last.push_back(v);
        }
        if (last.size() > 6) last.erase(last.begin(), last.end() - 6);
        double sum[4] = {};
        for (const auto &v : last)
            for (int i = 0; i < 4; i++) sum[i] += v[size_t(i)];
        if (!last.empty()) first_rate = sum[1] / sum[0], compile_rate = sum[3] / sum[2], growth = sum[2] / sum[0];
    }
    std::ifstream f(native_build::import_dir() / (native_build::hex(id) + ".build.log"), std::ios::binary);
    const std::string log{std::istreambuf_iterator<char>(f), {}};
    const double now = double(std::time(nullptr));
    double began = 0, code = 0, compile_began = 0, c = 0;
    const size_t at = log.rfind("@convert "), at2 = log.rfind("@compile ");
    Estimate e;
    if (at == std::string::npos || std::sscanf(log.c_str() + at, "@convert %lf %lf", &began, &code) != 2) {
        // nothing written yet: it is only starting, or it waits for its turn
        std::error_code ec;
        const auto asked = std::filesystem::last_write_time(native_build::import_dir() / (native_build::hex(id) + ".building"), ec);
        e.waiting = !ec && std::filesystem::file_time_type::clock::now() - asked > std::chrono::seconds(5);
        e.left = 0;
        return e;
    }
    code = std::max(code, 0.2);
    double left;
    if (at2 == std::string::npos || at2 < at || std::sscanf(log.c_str() + at2, "@compile %lf %lf", &compile_began, &c) != 2) {
        const double first = first_rate * code, so_far = now - began;
        // past what was expected: a little more each time, never "nothing left"
        left = (so_far < first * 0.9 ? first - so_far : first * 0.1 + (so_far - first * 0.9) * 0.3) + compile_rate * growth * code;
    } else {
        const double expected = compile_rate * c + 3, so_far = now - compile_began;
        const double from_time = so_far < expected * 0.9 ? expected - so_far : expected * 0.1;
        int done = 0, all = 0;
        for (size_t p = log.rfind("\n["); p != std::string::npos && p > at2; p = log.rfind("\n[", p - 1))
            if (std::sscanf(log.c_str() + p + 2, "%d/%d]", &done, &all) == 2 && all > 0) break;
        const double part = all > 0 ? double(done) / all : 0;
        const double from_files = part > 0 ? so_far / part * (1 - part) + 1 : from_time;
        left = from_time + (from_files - from_time) * std::min(1.0, part * 2);
    }
    e.left = float(std::max(1.0, left));
    e.so_far = float(std::max(0.0, now - began));
    return e;
}

// the same, smoothly: the seconds go down one by one, and the percentage never goes back
class Progress {
public:
    Estimate is;
    float percent = 0, left = -1; // left < 0: not known yet

    void start(uint64_t id) { *this = Progress(), id_ = id; }
    void advance(uint64_t now) { // now: milliseconds
        const float dt = moved_at_ && now - moved_at_ < 500 ? (now - moved_at_) / 1000.0f : 0;
        moved_at_ = now;
        if (!looked_at_ || now - looked_at_ > 500) looked_at_ = now, is = look(id_);
        if (is.left <= 0) return;
        if (left < 0) left = is.left;
        left = std::max(1.0f, left - dt);
        left += (is.left - left) * std::min(1.0f, dt * 0.4f);
        const float so_far = is.so_far + (now - looked_at_) / 1000.0f;
        percent = std::max(percent, std::min(99.0f, 100 * so_far / (so_far + left)));
    }
    std::string time_left(bool spanish) const {
        char t[64];
        const int s = int(left);
        if (is.waiting || left < 0) return "";
        if (s >= 90) std::snprintf(t, sizeof t, spanish ? "Quedan unos %d min" : "About %d min left", (s + 30) / 60);
        else if (s >= 58) return spanish ? "Queda 1 min" : "About 1 min left";
        else if (s >= 8) std::snprintf(t, sizeof t, spanish ? "Quedan unos %d s" : "About %d s left", (s + 4) / 5 * 5);
        else return spanish ? "Ya casi está..." : "Almost there...";
        return t;
    }

private:
    uint64_t id_ = 0, looked_at_ = 0, moved_at_ = 0;
};

} // namespace preparing
