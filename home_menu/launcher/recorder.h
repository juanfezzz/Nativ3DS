#pragma once
// The song of a game whose music is part of its program (NES, SNES and Game Gear ones, and a few others), only when the user
// asks for it: the console plays the game once, hidden and silent, over a copy of its data, and what would be heard is written
// to a file. The title's music is taken from it: <data>/cache/songs/<id>.wav.
#include "pc.h"
#include "tune.h"

#include <future>
#include <set>

namespace recorder {
namespace fs = std::filesystem;

constexpr int SECONDS = 62;

class Recorder {
public:
    void want(uint64_t id) { turns_.erase(id), asked_.insert(id), next_ = 0; }
    bool wanted(uint64_t id) const { return asked_.count(id) || (busy() && id_ == id); }
    bool failed = false; // the last one had none
    bool busy() const { return process_ != nullptr || cutting_.valid(); }
    void start(const std::vector<library::Game> &games) {
        if (asked_.empty() || busy() || SDL_GetTicks() < next_) return;
        next_ = SDL_GetTicks() + 4000;
        const library::Game *g = nullptr;
        for (const auto &o : games) if (needed(o) && !g) g = &o;
        if (!g) return;
        if (const HANDLE h = pc::console_running()) { CloseHandle(h); return; }
        std::error_code ec;
        pc::seed(work());
        const auto how = fs::copy_options::recursive | fs::copy_options::overwrite_existing; // with its save it goes past what it asks the first time
        const std::string own = native_build::hex(g->id), extra = native_build::hex(g->id >> 8 & 0xFFFFFF);
        fs::create_directories(work() / "games", ec), fs::create_directories(work() / "extdata", ec);
        fs::copy(library::data() / "games" / own, work() / "games" / own, how, ec);
        fs::copy(library::data() / "extdata" / extra, work() / "extdata" / extra, how, ec);
        std::ofstream(work() / "settings.ini") << "internal_scale=1\n";
        fs::create_directories(work() / "control", ec);
        const int turn = turns_[g->id]++;
        {
            std::ofstream c(work() / "control" / "cmd", std::ios::binary); // in the second turn, what a title or a notice waits for
            if (turn || g->kind == library::SNES || g->kind == library::NES) c << "wait 420\nhold b 10\nwait 120\nhold b 10\nwait 200\nhold b 10\n";
            if (turn) c << "wait 120\nhold start 10\nwait 120\nhold start 10\nwait 150\ntap 128 100 10\nwait 240\nhold start 10\nwait 200\nhold a 10\n";
            else c << "wait 9000\n";
        }
        if (g->kind == library::NDS) {
            const fs::path to = work() / "sdmc" / "roms" / "nds";
            fs::create_directories(to, ec);
            fs::create_hard_link(g->file, to / g->file.filename(), ec);
            if (ec) fs::copy_file(g->file, to / g->file.filename(), ec);
        }
        id_ = g->id, last_ = turn > 0, ends_ = SDL_GetTicks() + SECONDS * 1000;
        process_ = pc::hidden(work(), L" --launch " + fs::path(native_build::hex(g->id)).wstring(),
                              {{L"HOME_CONTROL", (work() / "control").wstring()}, {L"SDL_AUDIO_DRIVER", L"disk"}, {L"SDL_AUDIO_DISK_OUTPUT_FILE", heard().wstring()}});
    }
    // true when a game has got its song
    bool look() {
        if (cutting_.valid()) {
            if (cutting_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
            const bool good = cutting_.get();
            clean();
            if (failed = !good && last_; good || last_) asked_.erase(id_);
            return good || last_;
        }
        if (!process_ || (WaitForSingleObject(process_, 0) != WAIT_OBJECT_0 && SDL_GetTicks() < ends_)) return false;
        end();
        cutting_ = std::async(std::launch::async, [from = heard(), to = tune::recording(id_)] {
            const auto b = library::bytes_of(from);
            std::vector<int16_t> all(b.size() / 2);
            std::memcpy(all.data(), b.data(), all.size() * 2);
            tune::Tune t;
            std::error_code ec;
            fs::create_directories(to.parent_path(), ec);
            return tune::best_of(all, t) && tune::write(to, t);
        });
        return false;
    }
    void stop() { // a game is opened: this one is left for another time
        if (cutting_.valid()) cutting_.wait(), cutting_ = {};
        const bool some = process_ != nullptr;
        if (process_) turns_[id_]--, end();
        if (some) clean();
    }

private:
    HANDLE process_ = nullptr;
    std::future<bool> cutting_;
    std::set<uint64_t> asked_;
    std::map<uint64_t, int> turns_;
    uint64_t id_ = 0, ends_ = 0, next_ = 0;
    bool last_ = false;
    static fs::path work() { return library::data() / "cache" / "song-work"; }
    static fs::path heard() { return work() / "heard.raw"; }
    bool needed(const library::Game &g) const { return g.ready && !g.building && asked_.count(g.id); }
    void end() { TerminateProcess(process_, 0), WaitForSingleObject(process_, 3000), CloseHandle(process_), process_ = nullptr; }
    static void clean() { std::error_code ec; fs::remove_all(work(), ec); }
};

} // namespace recorder
