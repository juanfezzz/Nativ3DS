// See phone_screen.h
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <bcrypt.h>
#include <objbase.h>
#include <wincodec.h>

#include "phone_screen.h"
#include "virtual_gamepad.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace phone {
namespace {

using Bytes = std::vector<uint8_t>;
using Id = std::array<uint8_t, 16>;
using Key = std::array<uint8_t, 32>;

constexpr int MAX_IN_FLIGHT = 2;   // pictures sent and not yet shown on the phone
constexpr uint64_t MIN_DOWN_MS = 50, MIN_UP_MS = 35; // the console samples the touchscreen 60 times a second
constexpr uint32_t MAX_MESSAGE = 4096; // from the phone

void (*say_line)(const char *) = nullptr;
void say(const char *format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (say_line) say_line(line);
}

std::string utf8(const std::filesystem::path &p) {
    const auto u = p.u8string();
    return std::string(u.begin(), u.end());
}

void random(void *out, size_t size) {
    BCryptGenRandom(nullptr, static_cast<PUCHAR>(out), ULONG(size), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}

Key hmac(const Key &key, const uint8_t *data, size_t size) {
    Key out{};
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) == 0) {
        if (BCryptCreateHash(alg, &hash, nullptr, 0, const_cast<PUCHAR>(key.data()), ULONG(key.size()), 0) == 0) {
            BCryptHashData(hash, const_cast<PUCHAR>(data), ULONG(size), 0);
            BCryptFinishHash(hash, out.data(), ULONG(out.size()), 0);
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return out;
}

template <size_t N> bool same(const std::array<uint8_t, N> &a, const uint8_t *b) {
    uint8_t d = 0;
    for (size_t i = 0; i < N; i++) d |= a[i] ^ b[i];
    return d == 0;
}

template <size_t N> std::string hex(const std::array<uint8_t, N> &v) {
    std::string s;
    char b[3];
    for (uint8_t c : v) std::snprintf(b, sizeof b, "%02x", c), s += b;
    return s;
}
template <size_t N> bool unhex(const std::string &s, std::array<uint8_t, N> &v) {
    if (s.size() != N * 2) return false;
    for (size_t i = 0; i < N; i++) v[i] = uint8_t(std::strtoul(s.substr(i * 2, 2).c_str(), nullptr, 16));
    return true;
}

// ---- the phones that have typed the code (<data>/phone_devices.txt: id key name; first line, this PC) ----

struct Paired { Key key; std::string name; };
std::filesystem::path devices_file;
std::map<Id, Paired> devices;
Id pc_id{};
std::string pc_name = "PC";

void save_devices() {
    const auto temporary = std::filesystem::path(devices_file).concat(".tmp");
    {
        std::ofstream f(temporary, std::ios::trunc);
        f << "pc " << hex(pc_id) << "\n";
        for (const auto &[id, d] : devices) f << hex(id) << " " << hex(d.key) << " " << d.name << "\n";
        if (!f) return;
    }
    std::error_code ec;
    std::filesystem::rename(temporary, devices_file, ec);
}

void load_devices() {
    devices.clear();
    bool known = false;
    std::ifstream f(devices_file);
    for (std::string line; std::getline(f, line);) {
        std::istringstream in(line);
        std::string a, b, name;
        in >> a >> b;
        std::getline(in >> std::ws, name);
        if (a == "pc") known = unhex(b, pc_id);
        Id id;
        Paired d;
        if (unhex(a, id) && unhex(b, d.key)) d.name = name, devices[id] = d;
    }
    f.close();
    if (!known) random(pc_id.data(), pc_id.size()), save_devices();
}

// ---- state ----

struct Client {
    SOCKET socket = INVALID_SOCKET;
    bool usb = false;
    std::atomic<bool> in{false}, gone{false};
    std::mutex sending;
    std::atomic<uint32_t> sent{0}, shown{0};
    std::string name;

    ~Client() { if (socket != INVALID_SOCKET) closesocket(socket); }
    void drop() { // both threads that use the socket come out of their calls
        if (!gone.exchange(true)) shutdown(socket, SD_BOTH);
    }
    bool send(char type, const void *a, size_t an, const void *b = nullptr, size_t bn = 0) {
        std::lock_guard lk(sending);
        uint8_t head[5] = {uint8_t(type)};
        const uint32_t size = uint32_t(an + bn);
        std::memcpy(head + 1, &size, 4);
        return !gone && all(head, 5) && all(a, an) && all(b, bn);
    }
    bool all(const void *data, size_t size) {
        const char *p = static_cast<const char *>(data);
        while (size) {
            const int n = ::send(socket, p, int(size), 0);
            if (n <= 0) return drop(), false;
            p += n, size -= size_t(n);
        }
        return true;
    }
    bool read(void *data, size_t size) {
        char *p = static_cast<char *>(data);
        while (size) {
            const int n = recv(socket, p, int(size), 0);
            if (n <= 0) return drop(), false;
            p += n, size -= size_t(n);
        }
        return true;
    }
};

struct TouchEvent { bool down; uint16_t x, y; };

std::mutex lock; // what follows
std::shared_ptr<Client> client; // the phone in use
std::string asking, code, address;
int wrong_codes = 0;
std::deque<TouchEvent> touches;
Usb cable = Usb::None;
int fps = 0, round_trip = 0;

std::atomic<bool> running{false}, home_pressed{false}, install_asked{false};
// the buttons on the phone's screen: held now, pressed since the last look (a short press isn't lost)
std::atomic<bool> pad_used{false};
std::atomic<uint32_t> pad_held{0}, pad_pressed{0};
std::atomic<int16_t> pad_x{0}, pad_y{0};
std::atomic<int> connections{0};
Motion motion;
SOCKET listener = INVALID_SOCKET, discovery = INVALID_SOCKET;
std::thread accepting, finding, encoding, cabling;
std::filesystem::path adb, apk, data_folder;

std::shared_ptr<Client> current() {
    std::lock_guard lk(lock);
    return client && client->in && !client->gone ? client : nullptr;
}

void new_code() { // with the lock
    uint32_t r;
    random(&r, sizeof r);
    char b[8];
    std::snprintf(b, sizeof b, "%06u", r % 1000000);
    code = b, wrong_codes = 0;
}

// ---- pictures: copied on the GPU, read, compressed and sent from a thread of their own ----

struct Slot {
    SDL_GPUTexture *target = nullptr;
    SDL_GPUTransferBuffer *buffer = nullptr;
    SDL_GPUFence *fence = nullptr;
    int width = 0, height = 0;
};
constexpr int SLOTS = 2;
Slot slots[SLOTS];
SDL_GPUDevice *gpu = nullptr;
std::mutex picture_lock;
std::condition_variable picture_ready;
std::deque<int> filled;           // slots on their way
bool slot_busy[SLOTS] = {};
Bytes pixels;                     // submit(): without a GPU device
int pixels_width = 0, pixels_height = 0;
bool pixels_new = false;

struct Encoder { // on the encoding thread
    IWICImagingFactory *factory = nullptr;
    Encoder() { CoInitializeEx(nullptr, COINIT_MULTITHREADED), CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)); }
    ~Encoder() { if (factory) factory->Release(); CoUninitialize(); }
    Bytes bgr;

    bool jpeg(const uint8_t *rgba, int width, int height, Bytes &out) {
        if (!factory) return false;
        bgr.resize(size_t(width) * height * 3);
        for (size_t i = 0, n = size_t(width) * height; i < n; i++)
            bgr[i * 3] = rgba[i * 4 + 2], bgr[i * 3 + 1] = rgba[i * 4 + 1], bgr[i * 3 + 2] = rgba[i * 4];
        IStream *stream = nullptr;
        IWICBitmapEncoder *encoder = nullptr;
        IWICBitmapFrameEncode *frame = nullptr;
        IPropertyBag2 *options = nullptr;
        bool done = false;
        WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
        if (SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
            SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&frame, &options))) {
            PROPBAG2 names[2]{};
            names[0].pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            names[1].pstrName = const_cast<LPOLESTR>(L"JpegYCrCbSubsampling");
            VARIANT values[2];
            VariantInit(&values[0]), VariantInit(&values[1]);
            values[0].vt = VT_R4, values[0].fltVal = 0.88f;
            values[1].vt = VT_UI1, values[1].bVal = 3; // 4:4:4, the small coloured text stays sharp
            options->Write(2, names, values);
            done = SUCCEEDED(frame->Initialize(options)) && SUCCEEDED(frame->SetSize(width, height)) &&
                   SUCCEEDED(frame->SetPixelFormat(&format)) && format == GUID_WICPixelFormat24bppBGR &&
                   SUCCEEDED(frame->WritePixels(height, width * 3, UINT(bgr.size()), bgr.data())) &&
                   SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
        }
        STATSTG info{};
        if (done && SUCCEEDED(stream->Stat(&info, STATFLAG_NONAME))) {
            out.resize(size_t(info.cbSize.QuadPart));
            LARGE_INTEGER zero{};
            ULONG got = 0;
            stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            done = SUCCEEDED(stream->Read(out.data(), ULONG(out.size()), &got)) && got == out.size();
        }
        if (options) options->Release();
        if (frame) frame->Release();
        if (encoder) encoder->Release();
        if (stream) stream->Release();
        return done;
    }
};

bool room_for_picture() {
    const auto c = current();
    return c && int32_t(c->sent - c->shown) < MAX_IN_FLIGHT;
}

void encode_loop() {
    Encoder encoder;
    Bytes rgba, last, jpeg;
    std::shared_ptr<Client> to;
    int width = 0, height = 0, last_width = 0;
    uint64_t since = SDL_GetTicks(), encode_ns = 0, bytes = 0;
    int pictures = 0, logged = 0;
    while (running) {
        int slot = -1;
        {
            std::unique_lock lk(picture_lock);
            picture_ready.wait_for(lk, std::chrono::milliseconds(200), [] { return !filled.empty() || pixels_new || !running; });
            if (!running) break;
            if (!filled.empty()) slot = filled.front(), filled.pop_front();
            else if (pixels_new) rgba = pixels, width = pixels_width, height = pixels_height, pixels_new = false;
            else width = 0;
        }
        if (slot >= 0) {
            Slot &s = slots[slot];
            width = 0;
            if (SDL_WaitForGPUFences(gpu, true, &s.fence, 1)) {
                if (const void *p = SDL_MapGPUTransferBuffer(gpu, s.buffer, false)) {
                    width = s.width, height = s.height;
                    rgba.assign(static_cast<const uint8_t *>(p), static_cast<const uint8_t *>(p) + size_t(width) * height * 4);
                    SDL_UnmapGPUTransferBuffer(gpu, s.buffer);
                }
            }
            SDL_ReleaseGPUFence(gpu, s.fence), s.fence = nullptr;
            std::lock_guard lk(picture_lock);
            slot_busy[slot] = false;
        }
        const auto c = current();
        if (c && width && (c != to || width != last_width || rgba != last)) {
            const uint64_t t = SDL_GetTicksNS();
            if (encoder.jpeg(rgba.data(), width, height, jpeg)) {
                encode_ns += SDL_GetTicksNS() - t;
                uint8_t head[8];
                const uint32_t sequence = c->sent + 1;
                const uint16_t size[2] = {uint16_t(width), uint16_t(height)};
                std::memcpy(head, &sequence, 4), std::memcpy(head + 4, size, 4);
                c->sent = sequence; // before sending: its answer may come at once
                if (c->send('F', head, 8, jpeg.data(), jpeg.size())) pictures++, bytes += jpeg.size();
                last.swap(rgba), last_width = width, to = c;
            }
        }
        if (const uint64_t now = SDL_GetTicks(); now - since >= 1000) {
            std::lock_guard lk(lock);
            fps = int(pictures * 1000 / (now - since));
            if (pictures && logged++ % 10 == 0)
                say("phone: %d pictures/s, %.1f ms to compress each, %llu KB each, round trip %d ms", fps,
                    double(encode_ns) / pictures / 1e6, (unsigned long long)(bytes / pictures / 1024), round_trip);
            since = now, pictures = 0, encode_ns = 0, bytes = 0;
        }
    }
}

// ---- the phone's side of the connection ----

void serve(std::shared_ptr<Client> c) {
    struct Count { ~Count() { connections--; } } count;
    uint8_t head[22], n = 0;
    const DWORD patience = 8000; // to say hello
    setsockopt(c->socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&patience), sizeof patience);
    // four bytes first: anything else (a browser) is not a phone
    if (!c->read(head, 4) || std::memcmp(head, "3DSP", 4) || !c->read(head + 4, 17) || head[4] != 1 || !c->read(&n, 1)) return;
    Id id;
    std::memcpy(id.data(), head + 5, 16);
    std::string name(n, 0);
    if (n && !c->read(name.data(), n)) return;
    for (char &ch : name) if (uint8_t(ch) < 32) ch = ' ';
    if (name.empty()) name = "Android";
    c->name = name;
    Key nonce;
    random(nonce.data(), nonce.size());
    auto hello = [&](uint8_t status) {
        Bytes b{status};
        b.insert(b.end(), pc_id.begin(), pc_id.end());
        b.insert(b.end(), nonce.begin(), nonce.end());
        b.insert(b.end(), pc_name.begin(), pc_name.end());
        return c->send('H', b.data(), b.size());
    };
    auto enter = [&](const Key *key) {
        std::shared_ptr<Client> before;
        {
            std::lock_guard lk(lock);
            if (key) devices[id] = {*key, name}, save_devices();
            before = std::exchange(client, c);
            touches.clear();
            touches.push_back({false, 0, 0});
            if (asking == name) asking.clear(), code.clear();
            c->in = true;
        }
        if (before && before != c) before->drop();
        say("phone: %s is the touchscreen (%s)", name.c_str(), c->usb ? "USB" : "WiFi");
        // it pings every second: silence means the WiFi has gone
        const DWORD silence = 5000;
        setsockopt(c->socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&silence), sizeof silence);
        return c->send('K', key ? key->data() : nullptr, key ? key->size() : 0);
    };
    auto ask_code = [&] {
        {
            std::lock_guard lk(lock);
            asking = name;
            if (code.empty()) new_code();
        }
        const DWORD minutes = 180000;
        setsockopt(c->socket, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&minutes), sizeof minutes);
        say("phone: %s asks to be the touchscreen: it needs the code", name.c_str());
        return hello(1);
    };
    bool known = false;
    Key key{};
    {
        std::lock_guard lk(lock);
        if (auto d = devices.find(id); d != devices.end()) known = true, key = d->second.key;
    }
    if (c->usb) {
        if (!hello(0) || !enter(nullptr)) return;
    } else if (!(known ? hello(2) : ask_code())) return;

    Bytes body;
    while (running && !c->gone) {
        if (!c->read(head, 5)) break;
        uint32_t size;
        std::memcpy(&size, head + 1, 4);
        if (size > MAX_MESSAGE) break;
        body.resize(size);
        if (size && !c->read(body.data(), size)) break;
        const char type = char(head[0]);
        if (!c->in) {
            if (type == 'R' && known && size == 32) {
                if (same(hmac(key, nonce.data(), nonce.size()), body.data())) {
                    if (!enter(nullptr)) break;
                } else if (known = false; !ask_code()) break;
            } else if (type == 'C' && size == 6) {
                bool right;
                {
                    std::lock_guard lk(lock);
                    right = code.size() == 6 && !std::memcmp(code.data(), body.data(), 6);
                    if (!right && ++wrong_codes >= 5) new_code(); // no guessing: another one
                }
                if (right) {
                    random(key.data(), key.size());
                    if (!enter(&key)) break;
                } else {
                    say("phone: %s: wrong code", name.c_str());
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    const uint8_t reason = 1;
                    if (!c->send('E', &reason, 1)) break;
                }
            } else if (type != 'P') break;
            continue;
        }
        if (type == 'A' && size == 4) {
            uint32_t shown;
            std::memcpy(&shown, body.data(), 4);
            c->shown = shown;
        } else if (type == 'T' && size == 5) {
            uint16_t at[2];
            std::memcpy(at, body.data() + 1, 4);
            const TouchEvent t{body[0] != 0, uint16_t(at[0] * 320u >> 16), uint16_t(at[1] * 240u >> 16)};
            std::lock_guard lk(lock);
            // a finger that only moved: its last place is enough
            if (t.down && !touches.empty() && touches.back().down && touches.size() > 1) touches.back() = t;
            else if (touches.size() < 256) touches.push_back(t);
        } else if (type == 'M' && size == 24) {
            float v[6];
            std::memcpy(v, body.data(), 24);
            for (int i = 0; i < 6; i++) motion.value[i] = v[i] > -1000 && v[i] < 1000 ? v[i] : 0;
            motion.at_ms = SDL_GetTicks();
        } else if (type == 'G' && size == 8) {
            uint32_t held;
            int16_t stick[2];
            std::memcpy(&held, body.data(), 4), std::memcpy(stick, body.data() + 4, 4);
            pad_pressed |= held & ~pad_held.exchange(held);
            pad_x = stick[0], pad_y = stick[1];
            pad_used = true;
        } else if (type == 'B' && size == 1) {
            if (body[0] == 1) home_pressed = true;
        } else if (type == 'P' && size <= 32) {
            if (size == 10) { // its last measured round trip
                uint16_t ms;
                std::memcpy(&ms, body.data() + 8, 2);
                std::lock_guard lk(lock);
                round_trip = ms;
            }
            if (!c->send('P', body.data(), body.size())) break;
        }
    }
    c->drop();
    std::lock_guard lk(lock);
    if (client == c) {
        client.reset();
        touches.clear();
        pad_held = 0, pad_pressed = 0, pad_x = 0, pad_y = 0, pad_used = false;
        say("phone: %s has left", name.c_str());
    } else if (!c->in && asking == name) asking.clear(), code.clear();
}

void accept_loop() {
    while (running) {
        sockaddr_in from{};
        int size = sizeof from;
        const SOCKET s = accept(listener, reinterpret_cast<sockaddr *>(&from), &size);
        if (s == INVALID_SOCKET) {
            if (!running) break;
            Sleep(100);
            continue;
        }
        if (connections >= 8) {
            closesocket(s);
            continue;
        }
        const BOOL yes = TRUE;
        const DWORD stuck = 5000;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&yes), sizeof yes);
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&stuck), sizeof stuck);
        auto c = std::make_shared<Client>();
        c->socket = s;
        c->usb = (ntohl(from.sin_addr.s_addr) >> 24) == 127;
        connections++;
        std::thread(serve, c).detach();
    }
}

// the app asks "3DSTOUCH?" over the network: where this PC is
void discovery_loop() {
    while (running) {
        char text[64];
        sockaddr_in from{};
        int size = sizeof from;
        const int n = recvfrom(discovery, text, sizeof text, 0, reinterpret_cast<sockaddr *>(&from), &size);
        if (n <= 0) {
            if (running) Sleep(50);
            continue;
        }
        if (n < 9 || std::memcmp(text, "3DSTOUCH?", 9)) continue;
        Bytes b;
        for (char ch : std::string("3DSTOUCH!")) b.push_back(uint8_t(ch));
        b.insert(b.end(), pc_id.begin(), pc_id.end());
        b.insert(b.end(), pc_name.begin(), pc_name.end());
        sendto(discovery, reinterpret_cast<const char *>(b.data()), int(b.size()), 0, reinterpret_cast<sockaddr *>(&from), size);
    }
}

// ---- the USB cable: adb ----

// runs adb with no window; what it says comes through a file, because the server it leaves running
// would keep a pipe open for ever. Only that file is inherited, none of this program's handles
bool run_adb(const std::string &arguments, std::string *said, DWORD timeout = 15000) {
    const auto file = data_folder / "phone-adb.txt";
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE out = CreateFileW(file.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &inherit,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return false;
    STARTUPINFOEXW start{};
    start.StartupInfo.cb = sizeof start;
    start.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    start.StartupInfo.hStdOutput = start.StartupInfo.hStdError = out;
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
    std::vector<uint8_t> list(size);
    start.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
    InitializeProcThreadAttributeList(start.lpAttributeList, 1, 0, &size);
    UpdateProcThreadAttribute(start.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &out, sizeof out, nullptr, nullptr);
    std::wstring command = L"\"" + adb.wstring() + L"\" " + std::filesystem::u8path(arguments).wstring();
    PROCESS_INFORMATION process{};
    const bool started = CreateProcessW(adb.c_str(), command.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &start.StartupInfo, &process);
    DeleteProcThreadAttributeList(start.lpAttributeList);
    CloseHandle(out);
    if (!started) return false;
    DWORD result = 1;
    if (WaitForSingleObject(process.hProcess, timeout) != WAIT_OBJECT_0) TerminateProcess(process.hProcess, 1);
    else GetExitCodeProcess(process.hProcess, &result);
    CloseHandle(process.hThread), CloseHandle(process.hProcess);
    if (said) {
        std::ifstream f(file, std::ios::binary);
        said->assign(std::istreambuf_iterator<char>(f), {});
    }
    return result == 0;
}

void cable_loop() {
    std::string checked; // the phone whose app was looked for
    bool has_app = false, started = false;
    const std::string port = "tcp:" + std::to_string(PORT);
    auto set = [&](Usb u) {
        std::lock_guard lk(lock);
        cable = u;
    };
    while (running) {
        const auto c = current();
        if (!(c && c->usb)) { // connected through the cable: nothing to do
            std::string text;
            if (!started) run_adb("start-server", nullptr), started = true;
            Usb state = Usb::None;
            if (run_adb("devices", &text)) {
                std::istringstream lines(text);
                std::string serial;
                for (std::string line; std::getline(lines, line);) {
                    const size_t tab = line.find('\t');
                    if (tab == std::string::npos) continue;
                    if (line.find("unauthorized", tab) != std::string::npos && state == Usb::None) state = Usb::Unauthorized;
                    if (line.find("\tdevice") == std::string::npos) continue;
                    const std::string s = line.substr(0, tab);
                    run_adb("-s " + s + " reverse " + port + " " + port, nullptr);
                    if (serial.empty()) serial = s;
                }
                if (!serial.empty()) {
                    if (serial != checked) {
                        has_app = run_adb("-s " + serial + " shell pm path " + PACKAGE, &text) && text.find("package:") != std::string::npos;
                        checked = serial;
                        say("phone: %s on the USB cable, the app is %s", serial.c_str(), has_app ? "installed" : "not installed");
                    }
                    if (install_asked.exchange(false) && !apk.empty()) {
                        set(Usb::Installing);
                        has_app = run_adb("-s " + serial + " install -r \"" + utf8(apk) + "\"", &text, 120000);
                        if (has_app) run_adb("-s " + serial + " shell am start -n " + PACKAGE + "/.MainActivity", nullptr);
                        else say("phone: the app could not be installed: %s", text.c_str());
                        state = has_app ? Usb::Ready : Usb::InstallFailed;
                    } else state = has_app ? Usb::Ready : Usb::NoApp;
                } else checked.clear();
            }
            set(state);
        }
        for (int i = 0; i < 30 && running && !install_asked; i++) Sleep(100);
    }
}

// of the network card the router is behind: not a VPN's (their routes come first)
std::string local_address() {
    ULONG size = 32 * 1024;
    std::vector<uint64_t> memory(size / 8);
    auto *list = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(memory.data());
    ULONG result = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, list, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        memory.resize(size / 8 + 1);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(memory.data());
        result = GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, list, &size);
    }
    std::string best;
    int best_score = -1;
    for (auto *a = result ? nullptr : list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        MIB_IF_ROW2 row{};
        row.InterfaceLuid = a->Luid;
        const bool card = GetIfEntry2(&row) == NO_ERROR && row.InterfaceAndOperStatusFlags.HardwareInterface;
        const int score = (card ? 4 : 0) + (a->FirstGatewayAddress ? 2 : 0) + (a->IfType == IF_TYPE_IEEE80211 || a->IfType == IF_TYPE_ETHERNET_CSMACD ? 1 : 0);
        char text[64] = "";
        const auto *in = reinterpret_cast<const sockaddr_in *>(a->FirstUnicastAddress->Address.lpSockaddr);
        if (score > best_score && inet_ntop(AF_INET, &in->sin_addr, text, sizeof text)) best = text, best_score = score;
    }
    return best;
}

} // namespace

bool start(const std::filesystem::path &data, const std::filesystem::path &program, void (*log)(const char *line)) {
    if (running) return true;
    say_line = log;
    data_folder = data;
    std::error_code ec;
    std::filesystem::create_directories(data, ec);
    devices_file = data / "phone_devices.txt";
    wchar_t computer[64];
    DWORD size = 64;
    if (GetComputerNameW(computer, &size)) pc_name = utf8(computer);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    // not inherited by the programs this one runs
    listener = WSASocketW(AF_INET, SOCK_STREAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    discovery = WSASocketW(AF_INET, SOCK_DGRAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    const BOOL yes = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char *>(&yes), sizeof yes);
    sockaddr_in at{};
    at.sin_family = AF_INET, at.sin_port = htons(PORT);
    if (bind(listener, reinterpret_cast<sockaddr *>(&at), sizeof at) || listen(listener, 4)) {
        say("phone: port %u is taken (another window?)", PORT);
        closesocket(listener), closesocket(discovery);
        listener = discovery = INVALID_SOCKET;
        return false;
    }
    if (bind(discovery, reinterpret_cast<sockaddr *>(&at), sizeof at)) say("phone: the app won't find this PC by itself (UDP %u is taken)", PORT);
    {
        std::lock_guard lk(lock);
        load_devices();
        address = local_address();
        cable = Usb::None, asking.clear(), code.clear();
    }
    // adb: next to the program, or the Android SDK's
    adb.clear(), apk.clear();
    if (std::getenv("HOME_PHONE_NO_ADB") == nullptr) {
        const wchar_t *local = _wgetenv(L"LOCALAPPDATA");
        for (const auto &p : {program / "adb" / "adb.exe", std::filesystem::path(local ? local : L"") / "Android/Sdk/platform-tools/adb.exe"})
            if (adb.empty() && std::filesystem::is_regular_file(p, ec)) adb = p;
    }
    if (const auto p = program / "PantallaTactil.apk"; std::filesystem::is_regular_file(p, ec)) apk = p;
    running = true;
    accepting = std::thread(accept_loop);
    finding = std::thread(discovery_loop);
    encoding = std::thread(encode_loop);
    if (!adb.empty()) cabling = std::thread(cable_loop);
    say("phone: waiting for a phone on %s:%u%s", address.c_str(), PORT, adb.empty() ? "" : " and on the USB cable");
    return true;
}

void stop() {
    if (!running) return;
    running = false;
    closesocket(listener), closesocket(discovery);
    listener = discovery = INVALID_SOCKET;
    if (const auto c = [] { std::lock_guard lk(lock); return client; }()) c->drop();
    picture_ready.notify_all();
    for (std::thread *t : {&accepting, &finding, &encoding, &cabling}) if (t->joinable()) t->join();
    {
        std::lock_guard lk(picture_lock);
        for (int i : filled) { // nobody waits for them any more
            SDL_WaitForGPUFences(gpu, true, &slots[i].fence, 1);
            SDL_ReleaseGPUFence(gpu, slots[i].fence), slots[i].fence = nullptr;
            slot_busy[i] = false;
        }
        filled.clear();
    }
    std::lock_guard lk(lock);
    client.reset(), asking.clear(), code.clear(), touches.clear();
    say("phone: off");
}

Status status() {
    std::lock_guard lk(lock);
    Status s;
    s.on = running;
    if (client && client->in && !client->gone) s.connected = true, s.usb = client->usb, s.name = client->name;
    s.asking = asking, s.code = code, s.address = address, s.cable = cable;
    s.has_adb = !adb.empty(), s.has_apk = !apk.empty();
    s.fps = fps, s.round_trip_ms = round_trip;
    return s;
}

void install_app() { install_asked = true; }

// The phone's buttons as one more gamepad, there while they are used: the default bindings make its east
// button A, as on the console. Main thread
void update_pad(bool connected) {
    static std::unique_ptr<frontend::VirtualGamepad> pad;
    static uint64_t until[32] = {};
    static bool failed = false;
    if (!connected || !pad_used) {
        if (pad) pad.reset(), std::fill(std::begin(until), std::end(until), 0);
        return;
    }
    if (!pad) {
        if (failed) return;
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); // the hands are on the phone, not on this window
        pad = std::make_unique<frontend::VirtualGamepad>("Phone");
        if (!*pad) return failed = true, pad.reset(), say("phone: no gamepad for its buttons: %s", SDL_GetError());
        say("phone: its buttons are a gamepad");
    }
    static constexpr struct { int bit; SDL_GamepadButton button; } BUTTONS[] = {
        {0, SDL_GAMEPAD_BUTTON_EAST}, {1, SDL_GAMEPAD_BUTTON_SOUTH}, {2, SDL_GAMEPAD_BUTTON_BACK}, {3, SDL_GAMEPAD_BUTTON_START},
        {4, SDL_GAMEPAD_BUTTON_DPAD_RIGHT}, {5, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {6, SDL_GAMEPAD_BUTTON_DPAD_UP}, {7, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {8, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {9, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {10, SDL_GAMEPAD_BUTTON_NORTH}, {11, SDL_GAMEPAD_BUTTON_WEST}};
    const uint64_t now = SDL_GetTicks();
    const uint32_t pressed = pad_pressed.exchange(0), held = pad_held;
    for (int i = 0; i < 32; i++)
        if (pressed >> i & 1) until[i] = now + MIN_DOWN_MS;
    const auto down = [&](int bit) { return (held >> bit & 1) || now < until[bit]; };
    for (const auto &b : BUTTONS) pad->button(b.button, down(b.bit));
    pad->axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, down(14) ? 32767 : -32768);
    pad->axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, down(15) ? 32767 : -32768);
    pad->axis(SDL_GAMEPAD_AXIS_LEFTX, pad_x);
    pad->axis(SDL_GAMEPAD_AXIS_LEFTY, int16_t(-std::max<int>(pad_y, -32767)));
}

bool update() {
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    static bool shown = false, down = false;
    static uint64_t changed = 0;
    static Sint64 published = 0;
    const bool now_connected = running && current() != nullptr;
    if (now_connected != shown) {
        shown = now_connected;
        SDL_SetBooleanProperty(g, "home.phone_screen", shown);
        SDL_SetPointerProperty(g, "home.phone_motion", shown ? &motion : nullptr);
        if (!shown) down = false, SDL_SetNumberProperty(g, "home.phone_touch", published = 0);
    }
    if (shown) {
        // a tap lasts long enough for the console to see it, down and up
        const uint64_t now = SDL_GetTicks();
        Sint64 value = published;
        std::lock_guard lk(lock);
        while (!touches.empty()) {
            const TouchEvent t = touches.front();
            if (t.down != down) {
                if (now - changed < (down ? MIN_DOWN_MS : MIN_UP_MS)) break;
                down = t.down, changed = now;
            }
            value = t.down ? Sint64(1) << 32 | Sint64(t.x) | Sint64(t.y) << 16 : 0;
            touches.pop_front();
        }
        if (value != published) SDL_SetNumberProperty(g, "home.phone_touch", published = value);
    }
    update_pad(shown);
    return home_pressed.exchange(false) && shown;
}

void capture(SDL_GPUDevice *device, SDL_Texture *screen) {
    if (!running || !device || !screen || !room_for_picture()) return;
    auto *source = static_cast<SDL_GPUTexture *>(SDL_GetPointerProperty(SDL_GetTextureProperties(screen), SDL_PROP_TEXTURE_GPU_TEXTURE_POINTER, nullptr));
    if (!source) return;
    int slot = -1;
    {
        std::lock_guard lk(picture_lock);
        if (!filled.empty()) return; // the previous one hasn't been picked up
        for (int i = 0; i < SLOTS; i++) if (!slot_busy[i]) slot = i;
    }
    if (slot < 0) return;
    const auto c = current();
    const int width = c && c->usb ? 960 : 640, height = width * 3 / 4; // the cable carries more
    Slot &s = slots[slot];
    gpu = device;
    if (s.width != width) {
        if (s.target) SDL_ReleaseGPUTexture(device, s.target);
        if (s.buffer) SDL_ReleaseGPUTransferBuffer(device, s.buffer);
        SDL_GPUTextureCreateInfo t{};
        t.type = SDL_GPU_TEXTURETYPE_2D, t.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        t.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        t.width = Uint32(width), t.height = Uint32(height), t.layer_count_or_depth = 1, t.num_levels = 1;
        SDL_GPUTransferBufferCreateInfo b{};
        b.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, b.size = Uint32(width * height * 4);
        s.target = SDL_CreateGPUTexture(device, &t), s.buffer = SDL_CreateGPUTransferBuffer(device, &b);
        s.width = width, s.height = height;
        if (!s.target || !s.buffer) return void(s.width = 0);
    }
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(device);
    if (!commands) return;
    SDL_GPUBlitInfo blit{};
    blit.source.texture = source, blit.source.w = Uint32(screen->w), blit.source.h = Uint32(screen->h);
    blit.destination.texture = s.target, blit.destination.w = Uint32(width), blit.destination.h = Uint32(height);
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE, blit.filter = SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(commands, &blit);
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(commands);
    SDL_GPUTextureRegion region{};
    region.texture = s.target, region.w = Uint32(width), region.h = Uint32(height), region.d = 1;
    SDL_GPUTextureTransferInfo to{};
    to.transfer_buffer = s.buffer;
    SDL_DownloadFromGPUTexture(copy, &region, &to);
    SDL_EndGPUCopyPass(copy);
    s.fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
    if (!s.fence) return;
    {
        std::lock_guard lk(picture_lock);
        slot_busy[slot] = true;
        filled.push_back(slot);
    }
    picture_ready.notify_one();
}

bool wants_pixels() {
    if (!running || !room_for_picture()) return false;
    std::lock_guard lk(picture_lock);
    return !pixels_new;
}

void submit(const uint8_t *rgba, int width, int height) {
    {
        std::lock_guard lk(picture_lock);
        pixels.assign(rgba, rgba + size_t(width) * height * 4);
        pixels_width = width, pixels_height = height, pixels_new = true;
    }
    picture_ready.notify_one();
}

} // namespace phone
