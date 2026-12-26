#pragma once
// A game's wide picture, its logo and its tall cover (600x900), from SteamGridDB with the player's own key: looked for by the game's name
// once, and kept in <data>/cache/artwork/<title>/ (hero.img, logo.img, grid.img, art.txt); the gallery shows all that there are.
// Nothing is asked for without a key, that is kept encrypted for this Windows user (DPAPI).
#include "library.h"

#include <SDL3/SDL.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <wincodec.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

namespace art {
namespace fs = std::filesystem;

inline fs::path folder_of(uint64_t id) { return library::data() / "cache" / "artwork" / native_build::hex(id); }

// ---- pictures: PNG and JPEG, by Windows; a thread needs COM first ----

inline SDL_Surface *decode(const fs::path &file, UINT most = 1920) {
    IWICImagingFactory *w = nullptr;
    IWICBitmapDecoder *d = nullptr;
    IWICBitmapFrameDecode *f = nullptr;
    IWICBitmapScaler *s = nullptr;
    IWICFormatConverter *c = nullptr;
    SDL_Surface *out = nullptr;
    UINT x = 0, y = 0;
    if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&w))) &&
        SUCCEEDED(w->CreateDecoderFromFilename(file.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) && SUCCEEDED(d->GetFrame(0, &f)) &&
        SUCCEEDED(f->GetSize(&x, &y)) && x && y && x < 20000 && y < 20000) {
        const double k = std::min(1.0, double(most) / std::max(x, y));
        x = std::max(1u, UINT(x * k)), y = std::max(1u, UINT(y * k));
        if (SUCCEEDED(w->CreateBitmapScaler(&s)) && SUCCEEDED(s->Initialize(f, x, y, WICBitmapInterpolationModeFant)) && SUCCEEDED(w->CreateFormatConverter(&c)) &&
            SUCCEEDED(c->Initialize(s, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
            out = SDL_CreateSurface(int(x), int(y), SDL_PIXELFORMAT_RGBA32);
            if (out && FAILED(c->CopyPixels(nullptr, UINT(out->pitch), UINT(out->pitch) * y, static_cast<BYTE *>(out->pixels)))) SDL_DestroySurface(out), out = nullptr;
        }
    }
    for (IUnknown *u : std::initializer_list<IUnknown *>{c, s, f, d, w}) if (u) u->Release();
    return out;
}

// ---- the key ----

inline std::string key() {
    const std::string h = library::kept("steamgriddb");
    std::vector<BYTE> b(h.size() / 2);
    for (size_t i = 0; i < b.size(); i++) b[i] = BYTE(std::strtoul(h.substr(2 * i, 2).c_str(), nullptr, 16));
    DATA_BLOB in{DWORD(b.size()), b.data()}, out{};
    if (b.empty() || !CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return "";
    std::string k(reinterpret_cast<char *>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return k;
}
inline void set_key(std::string k) {
    std::string h;
    DATA_BLOB in{DWORD(k.size()), reinterpret_cast<BYTE *>(k.data())}, out{};
    if (!k.empty() && CryptProtectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        char two[3];
        for (DWORD i = 0; i < out.cbData; i++) std::snprintf(two, 3, "%02x", out.pbData[i]), h += two;
        LocalFree(out.pbData);
    }
    library::keep("steamgriddb", h);
}

// ---- the site ----

inline int get(const std::string &url, const std::string &bearer, std::string &body, size_t most = 24u << 20) { // the HTTP status, 0: no answer
    const char *none = std::getenv("HOME_NO_SERVERS");
    if (none && *none && url.find("//127.0.0.1") == std::string::npos) return 0; // tests
    const std::wstring wide = fs::u8path(url).wstring();
    wchar_t host[256], path[4096];
    URL_COMPONENTS u{};
    u.dwStructSize = sizeof u, u.lpszHostName = host, u.dwHostNameLength = 256, u.lpszUrlPath = path, u.dwUrlPathLength = 4096;
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &u)) return 0;
    const HINTERNET s = WinHttpOpen(L"Nativ3DS-Launcher/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
    WinHttpSetTimeouts(s, 5000, 5000, 10000, 15000);
    const HINTERNET c = WinHttpConnect(s, host, u.nPort, 0);
    const HINTERNET r = WinHttpOpenRequest(c, L"GET", path, nullptr, nullptr, nullptr, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    const std::wstring head = bearer.empty() ? L"" : L"Authorization: Bearer " + fs::u8path(bearer).wstring();
    DWORD status = 0, size = sizeof status, n = 0;
    if (WinHttpSendRequest(r, head.empty() ? nullptr : head.c_str(), DWORD(-1), nullptr, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
        std::vector<char> part(65536);
        while (WinHttpReadData(r, part.data(), DWORD(part.size()), &n) && n) {
            body.append(part.data(), n);
            if (body.size() > most) { status = 0; break; }
        }
    }
    WinHttpCloseHandle(r), WinHttpCloseHandle(c), WinHttpCloseHandle(s);
    return int(status);
}
// the objects of an answer's "data" list, each as its own plain fields (what is inside them is skipped)
inline std::vector<std::map<std::string, std::string>> list_of(const std::string &j) {
    std::vector<std::map<std::string, std::string>> all;
    size_t p = j.find("\"data\"");
    if (p == std::string::npos || (p = j.find('[', p)) == std::string::npos) return all;
    int depth = 0;
    std::string name, word;
    bool value = false;
    auto text = [&] {
        std::string s;
        for (p++; p < j.size() && j[p] != '"'; p++) {
            if (j[p] != '\\') { s += j[p]; continue; }
            if (++p >= j.size()) break;
            if (j[p] == 'u') {
                const unsigned u = unsigned(std::strtoul(j.substr(p + 1, 4).c_str(), nullptr, 16));
                if (u < 0x80) s += char(u);
                else if (u < 0x800) s += char(0xC0 | u >> 6), s += char(0x80 | (u & 63));
                else s += char(0xE0 | u >> 12), s += char(0x80 | (u >> 6 & 63)), s += char(0x80 | (u & 63));
                p += 4;
            }
            else s += j[p];
        }
        return s;
    };
    for (; p < j.size(); p++) {
        const char c = j[p];
        if (c == '"') {
            const std::string s = text();
            if (depth == 2) { if (value) all.back()[name] = s, value = false; else name = s; }
        } else if (c == '[' || c == '{') { if (++depth == 2 && c == '{') all.emplace_back(); value = false; }
        else if (c == ']' || c == '}' || c == ',') {
            if (depth == 2 && value && !word.empty() && !all.empty()) all.back()[name] = word;
            word.clear(), value = false;
            if (c != ',' && --depth <= 0) break;
        } else if (c == ':') value = true, word.clear();
        else if (value && c != ' ') word += c;
    }
    return all;
}

// ---- looking for them, one game at a time, in a thread of its own ----

enum Kind { HERO, LOGO, GRID, KINDS };
constexpr const char *FILES[] = {"hero.img", "logo.img", "grid.img"}, *LINES[] = {"hero", "logo", "grid"}; // in art.txt: the address of the one that is used, or "none"
struct Option { std::string url, thumb; };
using Options = std::shared_ptr<const std::vector<Option>>;

inline std::string site() { const char *t = std::getenv("NATIV3DS_STEAMGRIDDB"); return t && *t ? t : "https://www.steamgriddb.com/api/v2"; }
inline bool save(const std::string &url, const fs::path &file) {
    std::string body;
    if (url.empty() || get(url, "", body) != 200 || body.size() < 100) return false;
    const fs::path part = file.wstring() + L".part";
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream(part, std::ios::binary).write(body.data(), std::streamsize(body.size()));
    SDL_Surface *s = decode(part, 64); // it is a picture
    if (!s) return fs::remove(part, ec), false;
    SDL_DestroySurface(s);
    fs::rename(part, file, ec);
    return !ec;
}

class Finder {
public:
    std::atomic<int> bad_key{0}; // the site did not take the key
    void ask(uint64_t id, std::vector<std::string> names, bool first = false) { // the first ones of each kind, once
        std::lock_guard lk(lock_);
        if (asked_.insert(id).second) add({id, std::move(names), FIND, HERO, ""}, first);
    }
    void list(uint64_t id, std::vector<std::string> names, Kind k) { // all that there are
        std::lock_guard lk(lock_);
        if (listed_.insert({id, k}).second) add({id, std::move(names), LIST, k, ""}, true);
    }
    void choose(uint64_t id, Kind k, std::string url) { std::lock_guard lk(lock_); choosing_ = url, add({id, {}, CHOOSE, k, std::move(url)}, true); } // "none": without it
    void other_game(uint64_t id, std::vector<std::string> names) { std::lock_guard lk(lock_); drop(id), add({id, std::move(names), OTHER, HERO, ""}, true); }
    Options options(uint64_t id, Kind k) { std::lock_guard lk(lock_); const auto o = options_.find({id, k}); return o == options_.end() ? nullptr : o->second; }
    std::string choosing() { std::lock_guard lk(lock_); return choosing_; }
    bool working(uint64_t id) { std::lock_guard lk(lock_); return now_ == id || std::any_of(jobs_.begin(), jobs_.end(), [&](const Job &j) { return j.id == id; }); }
    std::set<uint64_t> changed() { std::lock_guard lk(lock_); return std::exchange(done_, {}); }
    void pause(bool on) { std::lock_guard lk(lock_); paused_ = on, there_.notify_one(); } // while a game is played
    void again() { std::lock_guard lk(lock_); asked_.clear(), listed_.clear(), options_.clear(); }

private:
    enum What { FIND, LIST, CHOOSE, OTHER };
    struct Job { uint64_t id; std::vector<std::string> names; What what; Kind kind; std::string url; };
    std::mutex lock_;
    std::condition_variable there_;
    std::deque<Job> jobs_;
    std::set<uint64_t> asked_, done_;
    std::set<std::pair<uint64_t, int>> listed_;
    std::map<std::pair<uint64_t, int>, Options> options_;
    std::string choosing_;
    std::thread thread_;
    uint64_t now_ = 0;
    bool paused_ = false;

    void add(Job j, bool first) {
        first ? jobs_.push_front(std::move(j)) : jobs_.push_back(std::move(j));
        if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
        there_.notify_one();
    }
    void drop(uint64_t id) { for (int k = 0; k < KINDS; k++) listed_.erase({id, k}), options_.erase({id, k}); }
    static std::string escaped(const std::string &s) {
        std::string r;
        char x[4];
        for (const unsigned char c : s) { if (std::isalnum(c)) r += char(c); else std::snprintf(x, 4, "%%%02X", c), r += x; }
        return r;
    }
    static std::vector<std::string> split(const std::string &s) { std::vector<std::string> v; std::istringstream i(s); for (std::string w; i >> w;) v.push_back(w); return v; }
    bool asked(const std::string &path, const std::string &k, std::string &body) {
        const int status = get(site() + path, k, body);
        if (status == 401 || status == 403) bad_key = 1;
        return status == 200 || status == 404; // 404: it has none
    }
    // `all`: every page of them
    bool fetch(const std::string &game, Kind kind, bool all, const std::string &k, std::vector<Option> &out) {
        const std::string common = "?types=static&nsfw=false&humor=false&mimes=";
        std::vector<std::string> paths;
        if (kind == HERO) paths = {"/heroes/game/" + game + common + "image/png,image/jpeg"};
        else if (kind == LOGO) paths = {"/logos/game/" + game + common + "image/png" + (all ? "" : "&styles=official,white,custom")}; // a black one is not seen here
        else paths = {"/grids/game/" + game + common + "image/png,image/jpeg&dimensions=600x900"};
        bool answered = true;
        std::set<std::string> known;
        for (const std::string &path : paths) {
            if (!all && !out.empty()) break;
            for (int page = 0; page < (all ? 6 : 1); page++) {
                std::string body;
                if (!asked(path + (page ? "&page=" + std::to_string(page) : ""), k, body)) { answered = answered && page; break; }
                const auto list = list_of(body);
                size_t fresh = 0;
                for (const auto &p : list) {
                    const auto u = p.find("url"), t = p.find("thumb");
                    if (u == p.end() || u->second.find(' ') != std::string::npos || !known.insert(u->second).second) continue;
                    out.push_back({u->second, t == p.end() ? u->second : t->second}), fresh++;
                }
                if (!fresh || list.size() < 50) break;
            }
        }
        return answered;
    }
    void finish(const Job &j) {
        std::lock_guard lk(lock_);
        done_.insert(j.id);
        if (j.what == CHOOSE && choosing_ == j.url) choosing_.clear();
    }
    void find(const Job &j) {
        const fs::path folder = folder_of(j.id), about = folder / "art.txt";
        std::error_code ec;
        if (j.what == CHOOSE) {
            if (j.url == "none") fs::remove(folder / FILES[j.kind], ec), library::write_line(about, LINES[j.kind], "none");
            else if (save(j.url, folder / FILES[j.kind])) library::write_line(about, LINES[j.kind], j.url);
            return;
        }
        const std::string k = key();
        if (k.empty() || bad_key || (j.what == FIND && library::line_of(about, "version") == "3")) return;
        std::string games = library::line_of(about, "games");
        if (games.empty() || library::line_of(about, "names").empty()) {
            std::string names;
            bool answered = false;
            games.clear();
            for (const std::string &name : j.names) {
                std::string body;
                if (!asked("/search/autocomplete/" + escaped(name), k, body)) continue;
                answered = true;
                int n = 0;
                for (const auto &g : list_of(body))
                    if (const auto i = g.find("id"), t = g.find("name"); i != g.end() && n++ < 8) {
                        std::string s = t == g.end() ? "?" : t->second;
                        std::replace(s.begin(), s.end(), '|', '/');
                        games += (games.empty() ? "" : " ") + i->second, names += (names.empty() ? "" : "|") + s;
                    }
                if (!games.empty()) break;
            }
            if (!answered) return; // no network: another time
            fs::create_directories(folder, ec);
            library::write_line(about, "games", games.empty() ? "none" : games), library::write_line(about, "names", names.empty() ? "none" : names);
        }
        const auto ids = split(games);
        if (games == "none" || ids.empty()) return;
        size_t at = size_t(std::atoi(library::line_of(about, "game").c_str())) % ids.size();
        if (j.what == OTHER) at = (at + 1) % ids.size(), library::write_line(about, "game", std::to_string(at));
        if (j.what == LIST) {
            auto o = std::make_shared<std::vector<Option>>();
            const bool ok = fetch(ids[at], j.kind, true, k, *o);
            std::lock_guard lk(lock_);
            options_[{j.id, j.kind}] = o;
            if (!ok) listed_.erase({j.id, j.kind});
            return;
        }
        bool whole = true;
        for (const Kind kind : {GRID, HERO, LOGO}) {
            if (j.what == FIND && fs::exists(folder / FILES[kind], ec)) continue; // an earlier launcher's
            std::vector<Option> o;
            if (!fetch(ids[at], kind, false, k, o)) { whole = false; continue; }
            if (j.what == OTHER) fs::remove(folder / FILES[kind], ec), library::write_line(about, LINES[kind], "none");
            for (size_t i = 0; i < std::min<size_t>(o.size(), 3); i++) if (save(o[i].url, folder / FILES[kind])) { library::write_line(about, LINES[kind], o[i].url); break; }
        }
        if (whole) library::write_line(about, "version", "3");
    }
    void work() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            Job j;
            {
                std::unique_lock lk(lock_);
                now_ = 0;
                there_.wait(lk, [&] { return !paused_ && !jobs_.empty(); });
                j = jobs_.front(), jobs_.pop_front(), now_ = j.id;
            }
            find(j), finish(j);
        }
    }
};

// ---- the gallery's small pictures: a few at once, the last ones asked for first ----

class Thumbs {
public:
    enum State { COMING, THERE, FAILED };
    static fs::path folder() { return library::data() / "cache" / "thumbs"; }
    State get(const Option &o, fs::path &file) {
        std::lock_guard lk(lock_);
        const auto [at, fresh] = known_.try_emplace(o.url, COMING);
        char name[24];
        std::snprintf(name, sizeof name, "%016llx.img", static_cast<unsigned long long>(std::hash<std::string>{}(o.url)));
        file = folder() / name;
        if (fresh) {
            jobs_.push_front({o, file}), there_.notify_one();
            if (threads_.size() < 5) threads_.emplace_back([this] { work(); });
        }
        return at->second;
    }
    void clear() { // the gallery has closed
        std::lock_guard lk(lock_);
        jobs_.clear(), known_.clear();
        std::error_code ec;
        fs::remove_all(folder(), ec);
    }

private:
    std::mutex lock_;
    std::condition_variable there_;
    std::deque<std::pair<Option, fs::path>> jobs_;
    std::map<std::string, State> known_;
    std::vector<std::thread> threads_;
    void work() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        for (;;) {
            std::pair<Option, fs::path> j;
            {
                std::unique_lock lk(lock_);
                there_.wait(lk, [&] { return !jobs_.empty(); });
                j = jobs_.front(), jobs_.pop_front();
            }
            const bool ok = save(j.first.thumb, j.second) || (j.first.thumb != j.first.url && save(j.first.url, j.second)); // some small ones are WebP
            std::lock_guard lk(lock_);
            if (const auto k = known_.find(j.first.url); k != known_.end()) k->second = ok ? THERE : FAILED;
        }
    }
};

// what to look for: the long name of its SMDH in English, and the short one
inline std::vector<std::string> names_of(const library::Game &g) {
    auto clean = [](std::string s) {
        for (const char *mark : {"\u2122", "\u00AE", "\u00A9"}) for (size_t p; (p = s.find(mark)) != std::string::npos;) s.erase(p, std::strlen(mark));
        std::string r;
        for (const char c : s) if (c != ' ' || (!r.empty() && r.back() != ' ')) r += c;
        while (!r.empty() && r.back() == ' ') r.pop_back();
        return r;
    };
    std::vector<std::string> v;
    if (g.kind == library::NDS) v.push_back(clean(title_identity::of_nds(g.file, 1).name));
    else if (const auto s = library::bytes_of(native_build::title_folder(g.id) / "icon.bin"); s.size() >= 0x2008) {
        uint16_t t[0x80];
        std::memcpy(t, s.data() + 8 + 0x200 + 0x80, sizeof t);
        v.push_back(clean(title_identity::utf8_of(t, 0x80)));
    }
    v.push_back(clean(g.name));
    v.erase(std::remove(v.begin(), v.end(), ""), v.end());
    return v;
}

} // namespace art
