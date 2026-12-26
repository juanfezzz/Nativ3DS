#pragma once
// Discord Rich Presence: what is running, on the profile of whoever has Discord open on this PC.
// Discord's local IPC: the named pipe \\.\pipe\discord-ipc-N (N = 0..9), frames of {opcode u32,
// length u32, JSON}, little endian; 0 handshake {"v":1,"client_id"}, 1 a command (SET_ACTIVITY) and
// its answer, 2 closed. Needs the id of an application from the Discord Developer Portal (its name
// is what Discord shows: "Playing <name>"): discord_client_id= in userdata/settings.ini. Without
// Discord it tries again every 15 s; nothing here waits on Discord but its own thread.

#include <windows.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace discord_presence {

constexpr const char *LOGO = "https://cdn.discordapp.com/app-icons/1579937398182121667/1d9832de49637298c1800a3d40c5117d.png?size=256"; // Nativ3DS' own

struct Activity {
    std::string details, state, large_image = "3ds", large_text = "Nintendo 3DS", name; // name: instead of the application's
    int64_t started = 0; // Unix seconds, 0 = none
};

namespace detail {
inline std::mutex lock;
inline std::condition_variable changed;
inline Activity wanted;
inline uint64_t version = 0;
inline bool hidden = false; // the player turned it off (settings_port.cpp)
inline std::string client;
inline void (*log)(const char *) = nullptr;

inline std::string json(const std::string &s) {
    std::string out = "\"";
    for (const unsigned char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += char(c);
        else if (c < 0x20) {
            char hex[8];
            std::snprintf(hex, sizeof hex, "\\u%04x", c);
            out += hex;
        } else out += char(c);
    }
    return out + "\"";
}

inline bool send(HANDLE pipe, uint32_t opcode, const std::string &body) {
    std::string frame(8, '\0');
    const uint32_t n = uint32_t(body.size());
    std::memcpy(frame.data(), &opcode, 4), std::memcpy(frame.data() + 4, &n, 4);
    frame += body;
    DWORD written = 0;
    return WriteFile(pipe, frame.data(), DWORD(frame.size()), &written, nullptr) && written == frame.size();
}

// one frame: its opcode, or -1 if the pipe broke
inline int receive(HANDLE pipe, std::string &body) {
    uint32_t header[2];
    DWORD got = 0;
    if (!ReadFile(pipe, header, sizeof header, &got, nullptr) || got != sizeof header) return -1;
    body.assign(header[1], '\0');
    for (DWORD done = 0; done < header[1]; done += got)
        if (!ReadFile(pipe, body.data() + done, header[1] - done, &got, nullptr) || !got) return -1;
    return int(header[0]);
}

inline HANDLE connect() {
    for (int i = 0; i < 10; ++i) {
        const std::wstring name = L"\\\\.\\pipe\\discord-ipc-" + std::to_wstring(i);
        HANDLE pipe = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) continue;
        std::string answer;
        if (send(pipe, 0, "{\"v\":1,\"client_id\":" + json(client) + "}") && receive(pipe, answer) == 1) return pipe;
        if (log) log(("discord: refused: " + answer.substr(0, 200)).c_str());
        CloseHandle(pipe);
    }
    return INVALID_HANDLE_VALUE;
}

inline std::string activity_json(const Activity &a) {
    std::string s = "{";
    if (!a.name.empty()) s += "\"name\":" + json(a.name) + ",";
    if (!a.details.empty()) s += "\"details\":" + json(a.details) + ",";
    if (!a.state.empty()) s += "\"state\":" + json(a.state) + ",";
    if (a.started) s += "\"timestamps\":{\"start\":" + std::to_string(a.started) + "},";
    s += "\"assets\":{\"large_image\":" + json(a.large_image) + ",\"large_text\":" + json(a.large_text) + "}}";
    return s;
}

inline void run() {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    uint64_t sent = 0;
    for (int nonce = 1;; ++nonce) {
        if (pipe == INVALID_HANDLE_VALUE) {
            pipe = connect();
            if (pipe == INVALID_HANDLE_VALUE) {
                std::this_thread::sleep_for(std::chrono::seconds(15));
                continue;
            }
            if (log) log("discord: connected");
            sent = 0;
        }
        Activity a;
        bool nothing;
        {
            std::unique_lock<std::mutex> l(lock);
            changed.wait_for(l, std::chrono::seconds(15), [&] { return version != sent; });
            a = wanted, nothing = hidden;
            if (version == sent) { // nothing new: is Discord still there?
                DWORD available = 0;
                if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
                    CloseHandle(pipe), pipe = INVALID_HANDLE_VALUE;
                    if (log) log("discord: gone");
                }
                continue;
            }
            sent = version;
        }
        const std::string command = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(GetCurrentProcessId()) +
                                    ",\"activity\":" + (nothing ? "null" : activity_json(a)) + "},\"nonce\":\"" + std::to_string(nonce) + "\"}";
        std::string answer;
        if (!send(pipe, 1, command) || receive(pipe, answer) != 1) {
            CloseHandle(pipe), pipe = INVALID_HANDLE_VALUE;
            if (log) log("discord: the connection broke");
            continue;
        }
        if (answer.find("\"evt\":\"ERROR\"") != std::string::npos && log) log(("discord: " + answer.substr(0, 300)).c_str());
    }
}
} // namespace detail

// starts the thread (once); without an id nothing happens
inline void start(const std::string &client_id, void (*log)(const char *)) {
    if (client_id.empty() || !detail::client.empty()) return;
    detail::client = client_id, detail::log = log;
    std::thread(detail::run).detach();
}

inline void set(const Activity &a) {
    {
        std::lock_guard<std::mutex> l(detail::lock);
        detail::wanted = a;
        ++detail::version;
    }
    detail::changed.notify_all();
}

inline void show(bool on) {
    {
        std::lock_guard<std::mutex> l(detail::lock);
        detail::hidden = !on;
        ++detail::version;
    }
    detail::changed.notify_all();
}

} // namespace discord_presence
