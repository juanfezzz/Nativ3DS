#pragma once
// What is known of each game: GameTDB's lists (gametdb.com), downloaded whole, so nothing is said of which games are here.
// Only those of this library are kept, in <data>/cache/gametdb.txt. And the names of titles that aren't here (3dsdb).
#include "art.h"
#include "pc.h"

#include <mutex>
#include <regex>
#include <thread>

namespace info {
namespace fs = std::filesystem;

struct Facts { std::string text, developer, publisher, date, genre, rating; int players = 0, online = 0, rank = 0; bool found = false; }; // rank of the text: 2 in the language wanted, 1 in English

// the lists have, for some, the notice of an update instead of what the game is
inline bool of_update(const std::string &s) {
    static const std::regex notice("(hay|nueva) una? actualizaci|actualizaci.{1,3}n (disponible|para |de software)|descarg\\w+ (esta|la) actualizaci|this (is an )?update|update (is )?(now )?available|updated? data|download this update|versi.{1,3}n 1\\.\\d|version \\d\\.\\d|bug fixes", std::regex::icase);
    size_t odd = 0;
    for (const unsigned char c : s) odd += c >= 0xE3 && c < 0xF0; // Japanese, Chinese or Korean
    return odd * 6 > s.size() || std::regex_search(s.substr(0, 700), notice);
}

inline fs::path cache() { return library::data() / "cache"; }
inline std::string plain(std::string s) {
    static const std::pair<const char *, const char *> all[] = {{"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}, {"&#13;", ""}, {"&amp;", "&"}};
    for (const auto &[a, b] : all) for (size_t i = 0; (i = s.find(a, i)) != std::string::npos; i += std::strlen(b)) s.replace(i, std::strlen(a), b);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    return s;
}
inline std::string escaped(const std::string &s) { std::string r; for (const char c : s) if (c == '\n') r += "\\n"; else if (c != '\r' && c != '\t') r += c; return r; }
inline std::string opened(std::string s) { for (size_t i = 0; (i = s.find("\\n", i)) != std::string::npos; i++) s.replace(i, 2, "\n"); return s; }
inline std::vector<std::string> cells(const std::string &line) {
    std::vector<std::string> r{""};
    for (const char c : line) if (c == '\t') r.emplace_back(); else if (c != '\r') r.back() += c;
    return r;
}

class Book {
public:
    std::atomic<bool> changed{false};
    const Facts *of(const std::string &code) {
        std::lock_guard lk(lock_);
        const auto i = all_.find(code);
        return i == all_.end() || !i->second.found ? nullptr : &i->second; // never taken out while the launcher runs
    }
    // those that aren't known yet are looked for, once in a while
    void want(const std::vector<library::Game> &games, bool spanish) {
        std::lock_guard lk(lock_);
        if (!read_) read_ = true, spanish_ = spanish, load();
        if (busy_ || SDL_GetTicks() < next_) return;
        std::set<std::string> ctr, ntr;
        for (const auto &g : games) if (g.code.size() == 4 && !all_.count(g.code)) (g.kind == library::NDS ? ntr : ctr).insert(g.code);
        if (ctr.empty() && ntr.empty()) return;
        busy_ = true, next_ = SDL_GetTicks() + 600000;
        std::thread([this, ctr, ntr] {
            for (const auto &[name, codes] : {std::pair{"3dstdb", ctr}, std::pair{"dstdb", ntr}}) if (!codes.empty()) look(name, codes);
            std::lock_guard l(lock_);
            busy_ = false, changed = true;
        }).detach();
    }
    // the name of a title that isn't installed; "" while it is looked for
    std::string title(uint64_t id) {
        std::lock_guard lk(lock_);
        if (const auto i = titles_.find(id); i != titles_.end()) return i->second;
        if (!std::exchange(titles_read_, true)) {
            std::ifstream f(cache() / "titles.txt");
            for (std::string line; std::getline(f, line);) if (const auto c = cells(line); c.size() == 2) titles_[std::strtoull(c[0].c_str(), nullptr, 16)] = c[1];
            if (const auto i = titles_.find(id); i != titles_.end()) return i->second;
        }
        if (naming_ || SDL_GetTicks() < names_next_) return "";
        naming_ = true, names_next_ = SDL_GetTicks() + 600000;
        std::thread([this] {
            std::map<uint64_t, std::string> found;
            for (const char *l : {"US", "GB"}) {
                std::string b;
                if (art::get(std::string("https://raw.githubusercontent.com/hax0kartik/3dsdb/master/jsons/list_") + l + ".json", "", b) != 200) continue;
                for (const auto &o : art::list_of("{\"data\":" + b + "}"))
                    if (const auto t = o.find("TitleID"), n = o.find("Name"); t != o.end() && n != o.end() && t->second.rfind("00040000", 0) == 0) found.emplace(std::strtoull(t->second.c_str(), nullptr, 16), n->second);
            }
            std::lock_guard l(lock_);
            naming_ = false, changed = true;
            if (found.empty()) return;
            std::error_code ec;
            fs::create_directories(cache(), ec);
            std::ofstream f(cache() / "titles.txt", std::ios::trunc);
            for (const auto &[i, n] : found) f << native_build::hex(i) << '\t' << escaped(n) << '\n';
            titles_.merge(found);
        }).detach();
        return "";
    }

private:
    std::mutex lock_;
    std::map<std::string, Facts> all_;
    std::map<uint64_t, std::string> titles_;
    bool read_ = false, busy_ = false, spanish_ = false, titles_read_ = false, naming_ = false;
    uint64_t next_ = 0, names_next_ = 0;

    std::string mark() const { return spanish_ ? "GameTDB\tES\t3" : "GameTDB\tEN\t3"; }
    void load() {
        std::ifstream f(cache() / "gametdb.txt");
        std::string line;
        if (!std::getline(f, line) || line != mark()) return; // another language: made again
        while (std::getline(f, line)) {
            const auto c = cells(line);
            if (c.size() < 9) continue;
            Facts &x = all_[c[0]];
            x = {opened(c[1]), c[2], c[3], c[4], c[5], c[6], std::atoi(c[7].c_str()), std::atoi(c[8].c_str()), 0, !(c[1] + c[2] + c[3] + c[4]).empty()};
        }
    }
    void save() {
        std::error_code ec;
        fs::create_directories(cache(), ec);
        std::ofstream f(cache() / "gametdb.txt", std::ios::trunc);
        f << mark() << '\n';
        for (const auto &[code, x] : all_) f << code << '\t' << escaped(x.text) << '\t' << escaped(x.developer) << '\t' << escaped(x.publisher) << '\t' << x.date << '\t' << x.genre << '\t' << x.rating << '\t' << x.players << '\t' << x.online << '\n';
    }
    static std::string_view inside(std::string_view s, std::string_view from, std::string_view to) {
        const size_t a = s.find(from);
        if (a == s.npos) return {};
        const size_t b = s.find(to, a + from.size());
        return b == s.npos ? std::string_view{} : s.substr(a + from.size(), b - a - from.size());
    }
    Facts parse(std::string_view g) const {
        Facts x;
        x.found = true;
        for (const char *l : {spanish_ ? "ES" : "EN", "EN"}) if (x.text.empty()) {
            x.text = plain(std::string(inside(inside(g, std::string("<locale lang=\"") + l + "\"", "</locale>"), "<synopsis>", "</synopsis>")));
            if (of_update(x.text)) x.text.clear();
            if (!x.text.empty()) x.rank = std::string(l) == (spanish_ ? "ES" : "EN") ? 2 : 1;
        }
        x.developer = plain(std::string(inside(g, "<developer>", "</developer>"))), x.publisher = plain(std::string(inside(g, "<publisher>", "</publisher>")));
        x.genre = plain(std::string(inside(g, "<genre>", "</genre>")));
        const auto date = inside(g, "<date ", ">");
        for (const char *p : {"year=\"", "month=\"", "day=\""}) x.date += (x.date.empty() ? "" : "-") + std::string(inside(date, p, "\""));
        if (std::atoi(x.date.c_str()) < 1980) x.date.clear();
        if (const auto r = inside(g, "<rating ", ">"); !r.empty()) x.rating = std::string(inside(r, "type=\"", "\"")) + " " + std::string(inside(r, "value=\"", "\""));
        x.players = std::atoi(std::string(inside(inside(g, "<input ", ">"), "players=\"", "\"")).c_str());
        x.online = std::atoi(std::string(inside(inside(g, "<wi-fi ", ">"), "players=\"", "\"")).c_str());
        return x;
    }
    void look(const std::string &name, const std::set<std::string> &codes) {
        std::error_code ec;
        const fs::path zip = cache() / (name + ".zip"), work = cache() / "gametdb-work";
        fs::create_directories(cache(), ec);
        const auto age = fs::file_time_type::clock::now() - fs::last_write_time(zip, ec);
        if (ec || age > std::chrono::hours(24 * 30)) {
            std::string b;
            if (art::get("https://www.gametdb.com/" + name + ".zip", "", b) == 200 && b.rfind("PK", 0) == 0) std::ofstream(zip, std::ios::binary | std::ios::trunc) << b;
            else if (!fs::exists(zip, ec)) return;
        }
        fs::remove_all(work, ec), fs::create_directories(work, ec);
        wchar_t windows[MAX_PATH];
        GetSystemDirectoryW(windows, MAX_PATH);
        if (const HANDLE h = pc::run(L"\"" + std::wstring(windows) + L"\\tar.exe\" -xf \"" + zip.wstring() + L"\" -C \"" + work.wstring() + L"\" " + fs::path(name + ".xml").wstring(), CREATE_NO_WINDOW)) WaitForSingleObject(h, 60000), CloseHandle(h);
        std::string all;
        {
            std::ifstream f(work / (name + ".xml"), std::ios::binary);
            all.assign(std::istreambuf_iterator<char>(f), {});
        }
        fs::remove_all(work, ec);
        if (all.size() < 1000) return;
        std::map<std::string, Facts> own, near_; // the same game of another region has the text that one lacks
        for (size_t at = all.find("<game "); at != all.npos;) {
            const size_t next = all.find("<game ", at + 6);
            const std::string_view g(all.data() + at, (next == all.npos ? all.size() : next) - at);
            const std::string id(inside(g, "<id>", "</id>"));
            if (id.size() >= 4)
                for (const std::string &c : codes) {
                    if (id.compare(0, 4, c) == 0 && !own.count(c)) own[c] = parse(g);
                    else if (id.compare(0, 3, c, 0, 3) == 0) {
                        Facts x = parse(g);
                        if (!near_.count(c)) near_[c] = x;
                        else if (Facts &o = near_[c]; x.rank > o.rank) o.text = x.text, o.rank = x.rank;
                    }
                }
            at = next;
        }
        std::lock_guard lk(lock_);
        for (const std::string &c : codes) {
            Facts x = own.count(c) ? own[c] : near_.count(c) ? near_[c] : Facts{};
            if (own.count(c) && near_.count(c)) {
                const Facts &o = near_[c];
                for (const auto p : {&Facts::text, &Facts::developer, &Facts::publisher, &Facts::date, &Facts::genre, &Facts::rating}) if ((x.*p).empty()) x.*p = o.*p;
                if (o.rank > x.rank) x.text = o.text;
                if (!x.players) x.players = o.players;
                if (!x.online) x.online = o.online;
            }
            all_.emplace(c, x);
        }
        save();
    }
};

inline std::string genre_es(const std::string &g) {
    static const std::map<std::string, std::string> all{{"action", "Acción"}, {"adventure", "Aventura"}, {"role-playing", "Rol"}, {"simulation", "Simulación"}, {"puzzle", "Puzles"}, {"platformer", "Plataformas"}, {"2d platformer", "Plataformas 2D"}, {"3d platformer", "Plataformas 3D"}, {"sports", "Deportes"}, {"action rpg", "Rol de acción"}, {"strategy", "Estrategia"}, {"arcade", "Arcade"}, {"health", "Salud"}, {"party", "Fiesta"}, {"software", "Programa"}, {"virtual pet", "Mascota virtual"}, {"fighting", "Lucha"}, {"2d fighting", "Lucha 2D"}, {"3d fighting", "Lucha 3D"}, {"educational", "Educativo"}, {"racing", "Carreras"}, {"football", "Fútbol"}, {"soccer", "Fútbol"}, {"fantasy", "Fantasía"}, {"compilation", "Recopilación"}, {"life simulation", "Simulación de vida"}, {"business simulation", "Gestión"}, {"management simulation", "Gestión"}, {"construction simulation", "Construcción"}, {"shooter", "Disparos"}, {"music", "Música"}, {"drawing", "Dibujo"}, {"coaching", "Entrenamiento"}, {"strategy rpg", "Rol táctico"}, {"rhythm", "Ritmo"}, {"board game", "Mesa"}, {"turn-based strategy", "Estrategia por turnos"}, {"kart racing", "Karts"}, {"cooking", "Cocina"}, {"survival horror", "Terror"}, {"horror", "Terror"}, {"golf", "Golf"}, {"fishing", "Pesca"}, {"visual novel", "Novela visual"}, {"beat 'em up", "Peleas"}, {"sci-fi", "Ciencia ficción"}, {"point-and-click", "Aventura gráfica"}, {"first-person shooter", "Disparos"}, {"sandbox", "Mundo abierto"}, {"trivia", "Preguntas"}, {"cards", "Cartas"}, {"brain training", "Entrenamiento mental"}, {"stealth action", "Sigilo"}, {"flight simulation", "Vuelo"}};
    const auto i = all.find(g);
    return i == all.end() ? g : i->second;
}
inline std::string genres(const std::string &all, bool spanish, size_t most) {
    std::string r;
    size_t n = 0;
    std::istringstream s(all);
    for (std::string g; n < most && std::getline(s, g, ',');) {
        while (!g.empty() && g[0] == ' ') g.erase(0, 1);
        if (spanish) g = genre_es(g);
        if (!g.empty()) g[0] = char(std::toupper(static_cast<unsigned char>(g[0])));
        if (!g.empty() && r.find(g) == r.npos) r += (r.empty() ? "" : ", ") + g, n++;
    }
    return r;
}

} // namespace info
