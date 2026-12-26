#include "rosalina_tools.h"
#include "rosalina_filter.h" // glslang -V rosalina_filter.frag --vn ROSALINA_FILTER
#include "virtual_gamepad.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <thread>
#include <vector>

namespace rosalina {

Settings settings;

bool Filter::changes() const {
    if (cct != 6500 || invert || enhance) return true;
    for (int i = 0; i < 3; i++)
        if (std::fabs(gamma[i] - 1) > 0.001f || std::fabs(contrast[i] - 1) > 0.001f) return true;
    return false;
}

// ---- the settings' file: <sd>/luma/rosalina.ini ----

static std::filesystem::path file_of(const std::filesystem::path &sd) { return sd / "luma" / "rosalina.ini"; }

void Settings::load(const std::filesystem::path &sd) {
    std::ifstream f(file_of(sd));
    for (std::string line; std::getline(f, line);) {
        const size_t eq = line.find('=');
        if (eq == line.npos) continue;
        const std::string key = line.substr(0, eq);
        std::istringstream v(line.substr(eq + 1));
        for (int s = 0; s < 2; s++)
            if (key == (s ? "bottom" : "top")) {
                Filter n, &t = screen[s];
                int invert = 0, enhance = 0;
                if (v >> n.cct >> n.gamma[0] >> n.gamma[1] >> n.gamma[2] >> n.contrast[0] >> n.contrast[1] >> n.contrast[2] >> invert >> enhance) {
                    n.cct = std::clamp(n.cct, 1000, 25100), n.invert = invert, n.enhance = enhance;
                    for (int i = 0; i < 3; i++) n.gamma[i] = std::clamp(n.gamma[i], 0.0f, 1411.0f), n.contrast[i] = std::clamp(n.contrast[i], 0.0f, 255.0f);
                    t = n;
                }
            }
        long long n = 0;
        if (key == "hb_title" || key == "combo") v >> std::hex;
        v >> n;
        if (v.fail()) continue;
        if (key == "volume") volume = int(std::clamp(n, -1LL, 100LL));
        else if (key == "led") led = int(std::clamp(n, -1LL, 100LL));
        else if (key == "wifi") wifi = int(std::clamp(n, 0LL, 2LL));
        else if (key == "audio") audio = int(std::clamp(n, 0LL, 2LL));
        else if (key == "depth") depth = int(std::clamp(n, 0LL, 100LL));
        else if (key == "power_button") power_button = n;
        else if (key == "fahrenheit") fahrenheit = n;
        else if (key == "plugins") plugins = n;
        else if (key == "overlay") overlay = n;
        else if (key == "l2") l2 = n;
        else if (key == "fast") fast = n;
        else if (key == "combo" && n) combo = uint32_t(n) & 0xFFF;
        else if (key == "hb_title") hb_title = uint64_t(n);
        else if (key == "time_offset") time_offset = n;
    }
}

bool Settings::save(const std::filesystem::path &sd) const {
    std::error_code ec;
    std::filesystem::create_directories(sd / "luma", ec);
    std::ofstream f(file_of(sd), std::ios::trunc);
    for (int s = 0; s < 2; s++) {
        const Filter &t = screen[s];
        f << (s ? "bottom=" : "top=") << t.cct;
        for (float g : t.gamma) f << ' ' << g;
        for (float c : t.contrast) f << ' ' << c;
        f << ' ' << t.invert << ' ' << t.enhance << "\n";
    }
    f << "volume=" << volume << "\nled=" << led << "\nwifi=" << wifi << "\naudio=" << audio << "\ndepth=" << depth << "\npower_button=" << power_button
      << "\nfahrenheit=" << fahrenheit << "\nplugins=" << plugins << "\noverlay=" << overlay << "\nl2=" << l2 << "\nfast=" << fast
      << "\ntime_offset=" << time_offset << "\ncombo=" << std::hex << combo << "\nhb_title=" << hb_title << "\n";
    return bool(f.flush());
}

// ---- volume, LED, process ----

// this program's own volume in Windows' mixer
static void set_volume(float level) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator *devices = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), reinterpret_cast<void **>(&devices)))) return;
    IMMDeviceCollection *all = nullptr;
    UINT count = 0;
    if (SUCCEEDED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &all))) all->GetCount(&count);
    for (UINT i = 0; i < count; i++) { // on every output: the sound can go to any of them
        IMMDevice *device = nullptr;
        IAudioSessionManager *sessions = nullptr;
        ISimpleAudioVolume *volume = nullptr;
        if (SUCCEEDED(all->Item(i, &device)) &&
            SUCCEEDED(device->Activate(__uuidof(IAudioSessionManager), CLSCTX_ALL, nullptr, reinterpret_cast<void **>(&sessions))) &&
            SUCCEEDED(sessions->GetSimpleAudioVolume(nullptr, FALSE, &volume)))
            volume->SetMasterVolume(level, nullptr);
        if (volume) volume->Release();
        if (sessions) sessions->Release();
        if (device) device->Release();
    }
    if (all) all->Release();
    devices->Release();
}

// the output whose name says what it is; 0: none
static SDL_AudioDeviceID output_named(int which) {
    static const char *const headphones[] = {"headphone", "headset", "auricular", "audífono", "casco", "earphone", "buds", "airpods"};
    static const char *const speakers[] = {"speaker", "altavoc", "altavoz", "parlante", "bocina"};
    int n = 0;
    SDL_AudioDeviceID found = 0;
    SDL_AudioDeviceID *ids = SDL_GetAudioPlaybackDevices(&n);
    for (int i = 0; ids && i < n && !found; i++) {
        const char *name = SDL_GetAudioDeviceName(ids[i]);
        auto has = [&](const char *word) { return name && SDL_strcasestr(name, word); };
        if (which == 1 ? std::any_of(std::begin(headphones), std::end(headphones), has) : std::any_of(std::begin(speakers), std::end(speakers), has)) found = ids[i];
    }
    SDL_free(ids);
    return found;
}

void apply() {
    const Settings &s = settings;
    const SDL_PropertiesID g = SDL_GetGlobalProperties();
    SDL_SetNumberProperty(g, "home.wifi", s.wifi);
    SDL_SetBooleanProperty(g, "luma.plugins", s.plugins); // plugins.cpp, when a game opens
    SDL_SetNumberProperty(g, "home.time_offset", s.time_offset);
    SDL_SetFloatProperty(g, "home.stereo_depth", float(s.depth) / 100);
    SDL_SetNumberProperty(g, "home.audio_device", s.audio ? output_named(s.audio) : 0);
    static int volume = -1, led = -1;
    if (volume != s.volume) set_volume(s.volume < 0 ? 1.0f : float(s.volume) / 100), volume = s.volume;
    if (led != s.led) {
        led = s.led;
        int n = 0;
        SDL_JoystickID *pads = SDL_GetGamepads(&n);
        for (int i = 0; pads && i < n; i++)
            if (SDL_Gamepad *pad = SDL_OpenGamepad(pads[i])) {
                const Uint8 v = Uint8((led < 0 ? 100 : led) * 255 / 100);
                SDL_SetGamepadLED(pad, 0, v / 3, v);
                SDL_CloseGamepad(pad);
            }
        SDL_free(pads);
    }
    static bool l2 = false, fast = false;
    if (l2 != s.l2) { // Windows never slows this process down to save power
        l2 = s.l2;
        PROCESS_POWER_THROTTLING_STATE state{};
        state.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        state.ControlMask = l2 ? PROCESS_POWER_THROTTLING_EXECUTION_SPEED : 0;
        SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof state);
    }
    if (fast != s.fast) fast = s.fast, SetPriorityClass(GetCurrentProcess(), fast ? ABOVE_NORMAL_PRIORITY_CLASS : NORMAL_PRIORITY_CLASS);
}

// ---- the screen filters ----

// a black body's colour beside daylight's (6500 K)
static void white_point(int kelvin, float out[3]) {
    auto colour = [](float t, float c[3]) {
        t /= 100;
        c[0] = t <= 66 ? 255 : 329.7f * std::pow(t - 60, -0.1332f);
        c[1] = t <= 66 ? 99.47f * std::log(t) - 161.12f : 288.12f * std::pow(t - 60, -0.0755f);
        c[2] = t >= 66 ? 255 : t <= 19 ? 0 : 138.52f * std::log(t - 10) - 305.04f;
    };
    float a[3], b[3];
    colour(float(kelvin), a), colour(6500, b);
    for (int i = 0; i < 3; i++) out[i] = std::clamp(a[i] / b[i], 0.0f, 1.0f);
    if (kelvin == 6500) out[0] = out[1] = out[2] = 1;
}

static SDL_Texture *under = nullptr; // what filter_begin has drawn to
static SDL_GPURenderState *state_of(SDL_Renderer *renderer) {
    static SDL_GPURenderState *state = nullptr;
    static bool tried = false;
    if (tried) return state;
    tried = true;
    auto *device = static_cast<SDL_GPUDevice *>(SDL_GetPointerProperty(SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_GPU_DEVICE_POINTER, nullptr));
    if (!device || !(SDL_GetGPUShaderFormats(device) & SDL_GPU_SHADERFORMAT_SPIRV)) return nullptr;
    SDL_GPUShaderCreateInfo shader{};
    shader.code = reinterpret_cast<const Uint8 *>(ROSALINA_FILTER), shader.code_size = sizeof ROSALINA_FILTER;
    shader.entrypoint = "main", shader.format = SDL_GPU_SHADERFORMAT_SPIRV, shader.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    shader.num_samplers = 1, shader.num_uniform_buffers = 1;
    SDL_GPURenderStateCreateInfo info{};
    info.fragment_shader = SDL_CreateGPUShader(device, &shader);
    if (info.fragment_shader) state = SDL_CreateGPURenderState(renderer, &info);
    return state;
}

static bool wanted() { return settings.screen[0].changes() || settings.screen[1].changes(); }

void filter_begin(SDL_Renderer *renderer) {
    if (!wanted() || !state_of(renderer)) return;
    int w = 0, h = 0;
    SDL_GetRenderOutputSize(renderer, &w, &h); // the window's own pixels: "current" is the logical size
    if (under && (under->w != w || under->h != h)) SDL_DestroyTexture(under), under = nullptr;
    if (!under) under = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
    if (!under) return;
    // what the module left set for the window holds for the texture too
    int lw = 0, lh = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    float sx = 1, sy = 1;
    SDL_GetRenderLogicalPresentation(renderer, &lw, &lh, &mode);
    SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_SetRenderTarget(renderer, under);
    SDL_SetRenderLogicalPresentation(renderer, lw, lh, mode);
    SDL_SetRenderScale(renderer, sx, sy);
}

void filter_draw(SDL_Renderer *renderer, SDL_Texture *picture, bool whole) {
    SDL_GPURenderState *state = wanted() ? state_of(renderer) : nullptr;
    if (state) {
        struct { float lower[4], scale[2][4], gamma[2][4]; } u{{2, 2, 2, 2}, {}, {}};
        SDL_FRect r[2]{};
        const char *rects = SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.screen_rects", "");
        if (!whole && std::sscanf(rects, "%f %f %f %f %f %f %f %f", &r[0].x, &r[0].y, &r[0].w, &r[0].h, &r[1].x, &r[1].y, &r[1].w, &r[1].h) == 8 && r[1].w > 0)
            u.lower[0] = r[1].x / float(picture->w), u.lower[1] = r[1].y / float(picture->h), u.lower[2] = (r[1].x + r[1].w) / float(picture->w),
            u.lower[3] = (r[1].y + r[1].h) / float(picture->h);
        for (int s = 0; s < 2; s++) {
            const Filter &f = settings.screen[s];
            float white[3];
            white_point(f.cct, white);
            for (int i = 0; i < 3; i++) u.scale[s][i] = f.contrast[i] * white[i], u.gamma[s][i] = f.gamma[i];
            u.scale[s][3] = f.invert, u.gamma[s][3] = f.enhance ? 1.25f : 1.0f;
        }
        SDL_SetGPURenderStateFragmentUniforms(state, 0, &u, sizeof u);
        SDL_SetGPURenderState(renderer, state);
    }
    SDL_SetTextureBlendMode(picture, SDL_BLENDMODE_NONE);
    SDL_RenderTexture(renderer, picture, nullptr, nullptr);
    if (state) SDL_SetGPURenderState(renderer, nullptr);
}

void filter_end(SDL_Renderer *renderer, bool whole) {
    if (!under || SDL_GetRenderTarget(renderer) != under) return;
    SDL_SetRenderTarget(renderer, nullptr);
    int w = 0, h = 0;
    SDL_RendererLogicalPresentation mode;
    float sx = 1, sy = 1;
    SDL_GetRenderLogicalPresentation(renderer, &w, &h, &mode);
    SDL_GetRenderScale(renderer, &sx, &sy);
    SDL_Rect viewport{}, clip{};
    const bool has_viewport = SDL_RenderViewportSet(renderer), has_clip = SDL_RenderClipEnabled(renderer);
    SDL_GetRenderViewport(renderer, &viewport), SDL_GetRenderClipRect(renderer, &clip);
    SDL_SetRenderLogicalPresentation(renderer, 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderScale(renderer, 1, 1);
    SDL_SetRenderViewport(renderer, nullptr), SDL_SetRenderClipRect(renderer, nullptr);
    filter_draw(renderer, under, whole);
    SDL_SetRenderLogicalPresentation(renderer, w, h, mode);
    SDL_SetRenderScale(renderer, sx, sy);
    SDL_SetRenderViewport(renderer, has_viewport ? &viewport : nullptr), SDL_SetRenderClipRect(renderer, has_clip ? &clip : nullptr);
}

// ---- InputRedirection ----

static SOCKET input_socket = INVALID_SOCKET;
static std::unique_ptr<frontend::VirtualGamepad> input_pad;
static uint32_t input_last = 0;

static void sockets() {
    static const bool once = [] {
        WSADATA d;
        return WSAStartup(MAKEWORD(2, 2), &d) == 0;
    }();
    (void)once;
}

bool input_on() { return input_socket != INVALID_SOCKET; }

bool input_start(std::string &why) {
    sockets();
    if (input_on()) return true;
    input_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in a{};
    a.sin_family = AF_INET, a.sin_port = htons(4950), a.sin_addr.s_addr = INADDR_ANY;
    u_long yes = 1;
    if (input_socket == INVALID_SOCKET || bind(input_socket, reinterpret_cast<sockaddr *>(&a), sizeof a) != 0 || ioctlsocket(input_socket, FIONBIO, &yes) != 0) {
        why = "UDP port 4950 is in use.";
        input_stop();
        return false;
    }
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    input_pad = std::make_unique<frontend::VirtualGamepad>("InputRedirection");
    if (*input_pad) return true;
    why = "No gamepad could be made for it.";
    input_stop();
    return false;
}

void input_stop() {
    if (input_on()) closesocket(input_socket);
    input_socket = INVALID_SOCKET;
    if (input_pad) SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.phone_touch", 0);
    input_pad.reset();
    input_last = 0;
}

InputPress input_update() {
    if (!input_on() || !input_pad) return InputPress::None;
    uint32_t w[5];
    bool any = false;
    for (int i = 0; i < 64; i++) {
        uint32_t next[5] = {0xFFF, 0x02000000, 0x007FF7FF, 0x80800081, 0};
        const int n = recv(input_socket, reinterpret_cast<char *>(next), sizeof next, 0);
        if (n == SOCKET_ERROR) break;
        if (n >= 12) std::memcpy(w, next, sizeof w), any = true;
    }
    if (!any) return InputPress::None;
    const uint32_t held = ~w[0] & 0xFFF;
    static constexpr struct { uint32_t bit; SDL_GamepadButton button; } BUTTONS[] = {
        {A, SDL_GAMEPAD_BUTTON_EAST}, {B, SDL_GAMEPAD_BUTTON_SOUTH}, {SELECT, SDL_GAMEPAD_BUTTON_BACK}, {START, SDL_GAMEPAD_BUTTON_START},
        {RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT}, {LEFT, SDL_GAMEPAD_BUTTON_DPAD_LEFT}, {UP, SDL_GAMEPAD_BUTTON_DPAD_UP}, {DOWN, SDL_GAMEPAD_BUTTON_DPAD_DOWN},
        {R, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {L, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER}, {X, SDL_GAMEPAD_BUTTON_NORTH}, {Y, SDL_GAMEPAD_BUTTON_WEST}};
    for (const auto &b : BUTTONS) input_pad->button(b.button, held & b.bit);
    auto axis = [](int v, int middle, int most) { return int16_t(std::clamp((v - middle) * 32767 / most, -32767, 32767)); };
    input_pad->axis(SDL_GAMEPAD_AXIS_LEFTX, axis(int(w[2] & 0xFFF), 0x7FF, 0x5D0));
    input_pad->axis(SDL_GAMEPAD_AXIS_LEFTY, int16_t(-axis(int(w[2] >> 12 & 0xFFF), 0x7FF, 0x5D0)));
    // the C-stick comes turned 45 degrees; ZR and ZL beside it
    const float px = (float(w[3] >> 24 & 0xFF) - 128) / 127, py = (float(w[3] >> 16 & 0xFF) - 128) / 127, k = std::sqrt(0.5f);
    auto stick = [](float v) { return std::fabs(v) < 0.05f ? int16_t(0) : int16_t(std::clamp(v, -1.0f, 1.0f) * 32767); };
    input_pad->axis(SDL_GAMEPAD_AXIS_RIGHTX, stick((px + py) * k)), input_pad->axis(SDL_GAMEPAD_AXIS_RIGHTY, int16_t(-stick((py - px) * k)));
    input_pad->axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, w[3] >> 8 & 2 ? 32767 : -32768);
    input_pad->axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER, w[3] >> 8 & 4 ? 32767 : -32768);
    const Sint64 x = Sint64(w[1] & 0xFFF) * 320 / 0x1000, y = Sint64(w[1] >> 12 & 0xFFF) * 240 / 0x1000;
    SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.phone_touch", w[1] >> 24 & 1 ? Sint64(1) << 32 | y << 16 | x : 0);
    const uint32_t pressed = w[4] & ~input_last;
    input_last = w[4];
    return pressed & 1 ? InputPress::Home : pressed & 6 ? InputPress::Power : InputPress::None;
}

// ---- the time servers, the GPU's temperature, the address ----

bool ntp_offset(int64_t &ms, std::string &why) {
    sockets();
    addrinfo hints{}, *found = nullptr;
    hints.ai_family = AF_INET, hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo("pool.ntp.org", "123", &hints, &found) != 0 || !found) return why = "Can't find the time server.", false;
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    DWORD wait = 3000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&wait), sizeof wait);
    uint8_t p[48] = {0x1B};
    auto now = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); };
    const int64_t sent = now();
    const bool answered = connect(s, found->ai_addr, int(found->ai_addrlen)) == 0 && send(s, reinterpret_cast<char *>(p), sizeof p, 0) == int(sizeof p) &&
                          recv(s, reinterpret_cast<char *>(p), sizeof p, 0) == int(sizeof p);
    const int64_t got = now();
    closesocket(s);
    freeaddrinfo(found);
    auto be = [&](int at) { return uint32_t(p[at]) << 24 | p[at + 1] << 16 | p[at + 2] << 8 | p[at + 3]; };
    if (!answered || !be(40)) return why = "The time server doesn't answer.", false;
    const int64_t server = (int64_t(be(40)) - 2208988800LL) * 1000 + int64_t(uint64_t(be(44)) * 1000 >> 32);
    ms = server - (sent + got) / 2;
    return true;
}

int gpu_temperature() {
    using Init = int (*)();
    using Handle = int (*)(unsigned, void **);
    using Read = int (*)(void *, int, unsigned *);
    static void *device = nullptr;
    static Read read = nullptr;
    static const bool ready = [] {
        const HMODULE dll = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll) return false;
        const auto init = reinterpret_cast<Init>(reinterpret_cast<void *>(GetProcAddress(dll, "nvmlInit_v2")));
        const auto handle = reinterpret_cast<Handle>(reinterpret_cast<void *>(GetProcAddress(dll, "nvmlDeviceGetHandleByIndex_v2")));
        read = reinterpret_cast<Read>(reinterpret_cast<void *>(GetProcAddress(dll, "nvmlDeviceGetTemperature")));
        return init && handle && read && init() == 0 && handle(0, &device) == 0;
    }();
    unsigned t = 0;
    return ready && read(device, 0, &t) == 0 ? int(t) : -1;
}

// the network card's (a VPN's address is no use to another device at home; net.cpp's card_address)
static std::string card_address() {
    ULONG size = 64 * 1024;
    std::vector<uint64_t> memory(size / 8);
    auto *list = reinterpret_cast<IP_ADAPTER_ADDRESSES *>(memory.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS, nullptr, list, &size)) return "";
    for (auto *a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress || !a->FirstGatewayAddress) continue;
        MIB_IF_ROW2 row{};
        row.InterfaceLuid = a->Luid;
        char text[32] = "";
        if (GetIfEntry2(&row) == NO_ERROR && row.InterfaceAndOperStatusFlags.HardwareInterface)
            return inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in *>(a->FirstUnicastAddress->Address.lpSockaddr)->sin_addr, text, sizeof text) ? text : "";
    }
    return "";
}

static std::string find_address();
std::string local_address() { // the menu asks for it at each picture
    static std::string known;
    static uint64_t asked = 0;
    if (!asked || SDL_GetTicks() > asked + 5000) known = find_address(), asked = SDL_GetTicks() + 1;
    return known;
}

static std::string find_address() {
    if (const std::string card = card_address(); !card.empty()) return card;
    sockets();
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP); // nothing is sent: only which card it would use
    sockaddr_in to{}, own{};
    to.sin_family = AF_INET, to.sin_port = htons(9), to.sin_addr.s_addr = htonl(0xC0000201);
    int size = sizeof own;
    char text[32] = "";
    if (connect(s, reinterpret_cast<sockaddr *>(&to), sizeof to) == 0 && getsockname(s, reinterpret_cast<sockaddr *>(&own), &size) == 0)
        inet_ntop(AF_INET, &own.sin_addr, text, sizeof text);
    closesocket(s);
    return text;
}

} // namespace rosalina
