// cam:u / cam:s: the console's cameras, from the PC's webcam (SDL3's camera API). Without a webcam (or
// with HOME_CAMERA=pattern) a moving test picture is given instead, so programs that need a frame
// still get one. The webcam is opened only while a program captures (StartCapture) and closed when
// it stops, so Windows shows it in use only then.
//
// As the console: a program picks a size and format per camera (SetSize/SetOutputFormat), optionally
// a trimming window, registers where a frame goes (SetReceiving: address, port, bytes; the answer is
// an event) and starts capturing; each frame is written there, the event signalled, and the port's
// VSync event too. Formats: YUV422 (Y0 U Y1 V, what Y2R takes) or RGB565.
#include "hle/service.h"
#include "kernel/kernel.h"
#include "log.h"
#include "memory.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <memory>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace hle {
namespace {

constexpr int PORTS = 2;            // bit 0: CAM1 (outer cameras), bit 1: CAM2 (inner camera)
constexpr uint64_t PULSE_NS = 8333333; // 120 a second: every rate of SetFrameRate is a whole number of them
// SetFrameRate's values, in pulses: 15, 15 to 5, 15 to 2, 10, 8.5, 5, 20, 20 to 5, 30, 30 to 5, 15 to 10,
// 20 to 10, 30 to 10 pictures a second (those that slow down in the dark: their fastest)
// SetFrameRate's rates with a lower end ("15 to 2") let the camera expose longer in the dark, up to one
// picture's time: how much more light than the usual 30 to 10 a second (the PC's camera does that much)
constexpr float RATE_LIGHT[13] = {1, 2, 5, 1, 1, 2, 1, 2, 1, 2, 1, 1, 1};
constexpr uint8_t RATE_PULSES[13] = {8, 8, 8, 12, 14, 24, 6, 6, 4, 4, 8, 6, 4};

struct Size {
    uint16_t w, h;
};
// SetSize's sizes: VGA, QVGA, QQVGA, CIF, QCIF, DS LCD, DS LCD x4, CTR top LCD
constexpr Size SIZES[8] = {{640, 480}, {320, 240}, {160, 120}, {352, 288}, {176, 144}, {256, 192}, {512, 384}, {400, 240}};

struct Port {
    bool capturing = false;
    bool receiving = false, finished = true;
    uint32_t dst = 0, bytes = 0, unit = 0;
    std::shared_ptr<kernel::Event> received = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "CAM receive");
    std::shared_ptr<kernel::Event> vsync = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "CAM vsync");
    std::shared_ptr<kernel::Event> error = std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "CAM buffer error");
    bool trimming = false;
    int16_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    uint16_t lines = 0, width = 0, height = 0; // SetTransferLines / SetTransferBytes
    uint32_t due = 0;                          // pulses until its camera's next picture
    uint32_t transfer = 2560;                  // bytes at a time, as either set it
};

struct Camera {
    uint32_t size = 0, format = 0, flip = 0; // per camera, context A (B is the same here)
    uint32_t effect = 0, white = 0;          // SetEffect, SetWhiteBalance
    uint32_t rate = 8;                       // SetFrameRate: 30 a second
    int exposure = 0, contrast = 5;          // SetExposure (-5 to 5), SetContrast (0 to 10)
};

// what a camera's own settings do to a picture's colours, one table per channel. The PC's camera keeps its
// automatic exposure and balance: these go on top
struct Look {
    bool plain = true, one_colour = false;
    uint8_t table[3][256];
    explicit Look(const Camera &c) {
        // SetEffect: 1 black and white, 2 sepia, 3 negative, 4 a negative's film, 5 sepia (another one)
        one_colour = c.effect == 1 || c.effect == 2 || c.effect == 4 || c.effect == 5;
        plain = !c.effect && !c.exposure && c.contrast == 5 && c.white < 2;
        if (plain) return;
        // red and blue of the light each setting makes white: 3200 K lamps to 7000 K shade (5200 K: as it is)
        static const float warm[6][2] = {{1, 1}, {0.72f, 1.35f}, {0.86f, 1.15f}, {1, 1}, {1.07f, 0.92f}, {1.14f, 0.84f}};
        const float gain = std::pow(2.0f, float(c.exposure) * 0.1f), slope = 1 + float(c.contrast - 5) * 0.1f;
        for (int ch = 0; ch < 3; ch++)
            for (int i = 0; i < 256; i++) {
                float v = float(i) * gain;
                if (c.white < 6 && ch != 1) v *= warm[c.white][ch / 2];
                v = (v - 128) * slope + 128;
                if (c.effect == 3 || c.effect == 4) v = 255 - v;
                if (c.effect == 2 || c.effect == 5) v *= ch == 0 ? 1.0f : ch == 1 ? 0.84f : 0.64f;
                table[ch][i] = uint8_t(std::clamp(v, 0.0f, 255.0f));
            }
    }
    void apply(uint8_t *p) const {
        if (plain) return;
        if (one_colour) p[0] = p[1] = p[2] = uint8_t((77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8);
        for (int ch = 0; ch < 3; ch++) p[ch] = table[ch][p[ch]];
    }
};

// The PC's camera on a thread of its own: it opens the camera (and looks again every 2 s while there's
// none: one plugged in mid-game is taken), takes its frames and closes it. The emulated kernel only
// copies the latest picture: SDL's camera calls can take a while or wait on Windows (Media Foundation),
// and made from the kernel's timer thread, with its lock held, a camera opened again after the HOME
// Menu froze the whole game (and left open, it closed the window). The host starts SDL's camera
// support on its main thread, where SDL notices cameras plugged in or out.
struct Webcam {
    std::thread thread;
    std::mutex lock;
    std::condition_variable wake;
    bool wanted = false, hurry = false, quit = false, is_open = false;
    std::vector<uint8_t> picture; // RGBA32
    int width = 0, height = 0;
    uint64_t serial = 0, taken = 0; // pictures made / the last one copied

    static constexpr uint64_t LINGER_MS = 5000;

    void want(bool on, bool at_once = false) {
        {
            std::lock_guard lk(lock);
            wanted = on, hurry = at_once;
            if (on && !thread.joinable()) thread = std::thread([this] { run(); });
        }
        wake.notify_all();
    }
    bool open() {
        std::lock_guard lk(lock);
        return is_open;
    }
    // a picture newer than the last one copied, into `out`
    bool latest(std::vector<uint8_t> &out, int &w, int &h) {
        std::lock_guard lk(lock);
        if (serial == taken || picture.empty()) return false;
        out = picture, w = width, h = height, taken = serial;
        return true;
    }
    ~Webcam() {
        if (thread.joinable()) thread.detach(); // stop() joins it; this only keeps a thread alive from aborting
    }
    void stop() {
        {
            std::lock_guard lk(lock);
            quit = true;
        }
        wake.notify_all();
        if (thread.joinable()) thread.join();
    }

    void run() {
        SDL_Camera *camera = nullptr;
        uint64_t next_look = 0;
        uint64_t let_go = 0; // when to close it, no longer wanted
        bool said_none = false, last_wanted = false;
        std::string opened; // which one was asked for: Settings, the port's page (its name, "off", or nothing: the first)
        auto close = [&] {
            if (!camera) return;
            SDL_CloseCamera(camera);
            camera = nullptr;
            std::lock_guard lk(lock);
            is_open = false;
            LOG("cam: the PC's camera is closed");
        };
        for (;;) {
            bool on;
            {
                std::unique_lock lk(lock);
                // with a camera, its next frame in a moment; without, a look every 250 ms (a new one every
                // 2 s); a change of mind at once
                wake.wait_for(lk, std::chrono::milliseconds(camera ? 5 : 250), [&] { return quit || wanted != last_wanted; });
                if (quit) break;
                if (hurry) let_go = 1; // the HOME Menu: another program may want it now
                const bool asked = wanted && !last_wanted; // asked (again): look at once
                on = last_wanted = wanted;
                if (asked) next_look = 0;
            }
            // kept a few seconds more: programs stop one camera and start the other (both are this one), and
            // some take seconds to open (a phone's, over the network)
            if (on) let_go = 0;
            else if (camera && !let_go) let_go = SDL_GetTicks() + LINGER_MS;
            if (!on && (!camera || SDL_GetTicks() >= let_go)) {
                close();
                continue;
            }
            const uint64_t now = SDL_GetTicks();
            const std::string chosen = SDL_GetStringProperty(SDL_GetGlobalProperties(), "home.camera", "");
            if (chosen != opened) close(), opened = chosen, next_look = 0, said_none = false;
            if (chosen == "off") {
                std::lock_guard lk(lock);
                picture.clear();
                continue;
            }
            if (now >= next_look) { // a camera to open, or is the open one still there?
                next_look = now + 2000;
                int count = 0;
                SDL_CameraID *ids = SDL_WasInit(SDL_INIT_CAMERA) ? SDL_GetCameras(&count) : nullptr;
                if (camera) {
                    bool there = false;
                    for (int i = 0; ids && i < count; i++) there |= ids[i] == SDL_GetCameraID(camera);
                    if (!there) LOG("cam: the PC's camera was unplugged: the test picture"), close();
                } else if (!ids || count <= 0) {
                    if (!said_none) LOG("cam: the PC has no camera: a test picture until one is plugged in");
                    said_none = true;
                } else {
                    SDL_CameraSpec spec{};
                    spec.format = SDL_PIXELFORMAT_RGBA32;
                    spec.colorspace = SDL_COLORSPACE_SRGB;
                    spec.width = 640, spec.height = 480;
                    spec.framerate_numerator = 30, spec.framerate_denominator = 1;
                    SDL_CameraID id = ids[0];
                    for (int i = 0; i < count; i++)
                        if (const char *name = SDL_GetCameraName(ids[i]); name && chosen == name) id = ids[i];
                    camera = SDL_OpenCamera(id, &spec);
                    if (!camera) camera = SDL_OpenCamera(id, nullptr);
                    LOG("cam: %s %s", camera ? "the PC's camera:" : "couldn't open the PC's camera:",
                        camera ? SDL_GetCameraName(id) : SDL_GetError());
                    std::lock_guard lk(lock);
                    is_open = camera != nullptr;
                }
                SDL_free(ids);
            }
            if (!camera) continue;
            Uint64 ts = 0;
            SDL_Surface *frame = SDL_AcquireCameraFrame(camera, &ts);
            if (!frame) continue;
            SDL_Surface *c = frame->format == SDL_PIXELFORMAT_RGBA32 ? frame : SDL_ConvertSurface(frame, SDL_PIXELFORMAT_RGBA32);
            if (c) {
                std::vector<uint8_t> rows(size_t(c->w) * c->h * 4);
                for (int y = 0; y < c->h; y++)
                    std::memcpy(&rows[size_t(y) * c->w * 4], static_cast<uint8_t *>(c->pixels) + size_t(y) * c->pitch, size_t(c->w) * 4);
                std::lock_guard lk(lock);
                picture.swap(rows), width = c->w, height = c->h, serial++;
            }
            if (c && c != frame) SDL_DestroySurface(c);
            SDL_ReleaseCameraFrame(camera, frame);
        }
        close();
    }
};

struct Cam : Service {
    Port ports[PORTS];
    Camera cameras[3]; // OUT1, IN, OUT2
    uint32_t active = 0; // Activate's selection
    uint32_t sleeping = 0; // SetSleepCamera's
    bool timer_started = false;
    Webcam webcam;            // the PC's camera, on its own thread
    bool dark_pattern = false;
    std::vector<float> light; // expose_longer: what has come in so far
    float longer = 1;
    bool no_webcam = false;   // HOME_CAMERA=pattern: the test picture only
    std::vector<uint8_t> rgb; // the latest picture, RGBA32
    int rgb_w = 0, rgb_h = 0;
    uint32_t frame_count = 0;
    std::set<uint32_t> told;

    Cam() : Service("cam:u") {
        const char *mode = std::getenv("HOME_CAMERA");
        dark_pattern = mode && std::strcmp(mode, "dark") == 0; // the test picture in a dark room
        no_webcam = dark_pattern || (mode && std::strcmp(mode, "pattern") == 0);
    }

    static int port_index(uint32_t mask) { return mask & 2 ? 1 : 0; }
    // a setting for every port named (System Settings and the Camera set both with one order)
    template <typename F> void each_port(uint32_t mask, F f) {
        for (int i = 0; i < PORTS; i++)
            if (mask & (1u << i)) f(ports[i]);
    }
    // the camera a port shows. A 3D picture takes both outer ones, OUT1 through CAM1 and OUT2 through
    // CAM2; the inner one goes through whichever port the program reads
    Camera &camera_of(int port) {
        if (port == 1) return cameras[active & 4 ? 2 : 1];
        return cameras[!(active & 1) && (active & 2) ? 1 : 0];
    }

    // the PC's camera, or nothing (the test picture) until the next look, 2 s later: a camera plugged in
    // while a game runs is taken then, one pulled out gives way to the test picture. The host starts
    // SDL's camera support on its main thread (it notices cameras coming and going there)
    void open_webcam() {
        if (!no_webcam) webcam.want(true);
    }
    void close_webcam() { webcam.want(false); }

    // the low-light lens (rates down to 2 a second): in the dark, the light of several pictures in one, as
    // a longer exposure: brighter, less noise, and what moves leaves a trail
    void expose_longer() {
        float most = 1;
        for (int i = 0; i < 3; i++)
            if (active & (1u << i)) most = std::max(most, RATE_LIGHT[std::min<uint32_t>(cameras[i].rate, 12)]);
        if (most <= 1) {
            light.clear(), longer = 1;
            return;
        }
        uint64_t sum = 0, n = 0;
        for (size_t i = 0; i + 3 < rgb.size(); i += 4 * 37) sum += (77 * rgb[i] + 150 * rgb[i + 1] + 29 * rgb[i + 2]) >> 8, n++;
        const float mean = n ? std::max(float(sum) / float(n), 1.0f) : 255.0f;
        // from the picture's values to light and back (gamma 2.2); it settles in about a second
        const float want = std::clamp(std::pow(105.0f / mean, 2.2f), 1.0f, most);
        longer += (want - longer) * 0.15f;
        if (light.size() != rgb.size()) light.assign(rgb.begin(), rgb.end());
        const float part = 1 / longer, gain = std::pow(longer, 1 / 2.2f);
        for (size_t i = 0; i < rgb.size(); i++) {
            if ((i & 3) == 3) continue;
            light[i] += (float(rgb[i]) - light[i]) * part;
            rgb[i] = uint8_t(std::min(light[i] * gain, 255.0f));
        }
    }

    // the newest webcam frame into `rgb` (kept when there's none yet), or the test picture
    void update_picture() {
        open_webcam(); // a frame is wanted: the camera too (let go during the HOME Menu, taken again here)
        if (!no_webcam && webcam.latest(rgb, rgb_w, rgb_h)) return expose_longer();
        if (!no_webcam && !rgb.empty() && webcam.open()) return; // the last one, until the next comes
        // colour bars with a bar moving across: something to see, and proof frames keep coming
        rgb_w = 640, rgb_h = 480;
        rgb.resize(size_t(rgb_w) * rgb_h * 4);
        static const uint8_t bars[8][3] = {{235, 235, 235}, {235, 235, 16}, {16, 235, 235}, {16, 235, 16},
                                           {235, 16, 235}, {235, 16, 16}, {16, 16, 235}, {16, 16, 16}};
        const int moving = int(frame_count * 4 % uint32_t(rgb_w));
        for (int y = 0; y < rgb_h; y++)
            for (int x = 0; x < rgb_w; x++) {
                uint8_t *p = &rgb[(size_t(y) * rgb_w + x) * 4];
                const uint8_t *b = bars[x * 8 / rgb_w];
                const bool bar = std::abs(x - moving) < 12;
                p[0] = bar ? 255 : b[0], p[1] = bar ? 128 : b[1], p[2] = bar ? 0 : b[2], p[3] = 255;
                if (dark_pattern)
                    for (int ch = 0; ch < 3; ch++) p[ch] /= 5;
            }
        expose_longer();
    }

    // the picture scaled to cover w x h (centre crop, as a camera's field of view), pixel (x, y)
    void sample(int w, int h, int x, int y, uint8_t out[3], const Look &look) const {
        const float scale = std::max(float(w) / rgb_w, float(h) / rgb_h);
        const float ox = (rgb_w * scale - w) / 2, oy = (rgb_h * scale - h) / 2;
        const int sx = std::clamp(int((x + ox) / scale), 0, rgb_w - 1), sy = std::clamp(int((y + oy) / scale), 0, rgb_h - 1);
        const uint8_t *p = &rgb[(size_t(sy) * rgb_w + sx) * 4];
        out[0] = p[0], out[1] = p[1], out[2] = p[2];
        look.apply(out);
    }

    // one frame for a port, in its camera's size, trimming, flip and format
    std::vector<uint8_t> frame_for(int port) {
        const Port &p = ports[port];
        const Camera &c = camera_of(port);
        const Size full = SIZES[std::min<uint32_t>(c.size, 7)];
        int x0 = 0, y0 = 0, w = full.w, h = full.h;
        if (p.trimming && p.x1 > p.x0 && p.y1 > p.y0) {
            x0 = p.x0, y0 = p.y0, w = std::min<int>(p.x1, full.w) - p.x0, h = std::min<int>(p.y1, full.h) - p.y0;
        }
        std::vector<uint8_t> out(size_t(w) * h * 2);
        const Look look(c);
        const bool horizontal = c.flip == 1 || c.flip == 3, vertical = c.flip == 2 || c.flip == 3;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x += 2) {
                uint8_t a[3], b[3];
                const int fy = vertical ? full.h - 1 - (y0 + y) : y0 + y;
                const auto fx = [&](int xx) { return horizontal ? full.w - 1 - (x0 + xx) : x0 + xx; };
                sample(full.w, full.h, fx(x), fy, a, look);
                sample(full.w, full.h, fx(std::min(x + 1, w - 1)), fy, b, look);
                uint8_t *o = &out[(size_t(y) * w + x) * 2];
                if (c.format == 1) { // RGB565
                    const auto pack = [](const uint8_t *s) { return uint16_t((s[0] >> 3) << 11 | (s[1] >> 2) << 5 | s[2] >> 3); };
                    const uint16_t pa = pack(a), pb = pack(b);
                    std::memcpy(o, &pa, 2);
                    if (x + 1 < w) std::memcpy(o + 2, &pb, 2);
                } else { // YUV422: Y0 U Y1 V (BT.601, studio range)
                    const auto Y = [](const uint8_t *s) { return uint8_t(std::clamp(16 + (66 * s[0] + 129 * s[1] + 25 * s[2] + 128) / 256, 0, 255)); };
                    const int r = (a[0] + b[0]) / 2, g = (a[1] + b[1]) / 2, bl = (a[2] + b[2]) / 2;
                    o[0] = Y(a);
                    o[1] = uint8_t(std::clamp(128 + (-38 * r - 74 * g + 112 * bl + 128) / 256, 0, 255));
                    if (x + 1 < w) {
                        o[2] = Y(b);
                        o[3] = uint8_t(std::clamp(128 + (112 * r - 94 * g - 18 * bl + 128) / 256, 0, 255));
                    }
                }
            }
        return out;
    }

    // a port's cameras are on (camera_of). With OUT2 counted for CAM1, Nintendo 3DS Camera waited for ever
    // for CAM2's VSync after HOME and back: it stood still, and "Salir" had to stop it
    // The inner camera is on CAM1, and on CAM2 only with OUT1 on as well: alone, CAM2 is off and silent.
    // The Camera applet waits on CAM2's VSync as one that never comes, and with it coming the picture of
    // the inner camera stopped at the first
    bool port_active(int port) const { return port == 1 ? (active & 4) || (active & 3) == 3 : (active & 3) != 0; }

    // timer thread, kernel lock held: an active camera sends VSync whether it captures or not (the
    // Camera applet waits for one before it starts capturing)
    void tick() {
        bool any = false;
        for (int i = 0; i < PORTS; i++) any |= ports[i].capturing || port_active(i);
        if (!any) return;
        bool picture = false;
        for (int i = 0; i < PORTS; i++) {
            Port &p = ports[i];
            // the camera's own rate: Nintendo 3DS Camera records video at 20 a second, and at 30 its encoder
            // fell behind and it stopped, blaming the SD card
            if (p.due && --p.due) continue;
            p.due = RATE_PULSES[std::min<uint32_t>(camera_of(i).rate, 12)];
            if (p.capturing && p.receiving && p.dst) {
                if (!picture) frame_count++, update_picture(), picture = true;
                const std::vector<uint8_t> f = frame_for(i);
                if (uint8_t *d = mem::ptr(p.dst)) std::memcpy(d, f.data(), std::min<size_t>(f.size(), p.bytes));
                p.receiving = false, p.finished = true;
                p.received->signal();
            }
            if (p.capturing || port_active(i)) p.vsync->signal();
        }
    }

    void start_timer() {
        if (timer_started) return;
        timer_started = true;
        kernel::schedule_periodic(PULSE_NS, [this] { tick(); });
    }

    void reply_word(Request &req, uint32_t v) {
        auto r = req.reply(2, 0);
        r.push(v);
    }

    void handle(Request &req) override {
        static const bool every = std::getenv("HOME_CAM_LOG") != nullptr; // HOME_CAM_LOG=1: every command
        if (told.insert(req.id()).second || every) LOG("cam: command %#06x (%08x %08x %08x)", req.id(), req.arg(0), req.arg(1), req.arg(2));
        const uint32_t mask = req.arg(0);
        // 3dbrew numbers these by their full header; the Camera applet was seen using the ones below
        // them with other arguments, so the header decides
        if (req.header() == 0x00360000 || req.header() == 0x00370202) { // GetSuitableY2rStandardCoefficient,
            reply_word(req, 0);                                           // PlayShutterSoundWithWave
            return;
        }
        if (req.header() == 0x00340140 || req.header() == 0x003501C0) {
            // SetPackageParameterWithContext(camera, context, flip, effect, size) or ...Detail(camera,
            // context, flip, effect, width, height, crop): the size (the nearest), the flip
            const uint32_t w = req.arg(0), select = w & 0xFF, flip = (w >> 16) & 0xFF;
            uint32_t size = req.arg(1) & 0xFF;
            if (req.header() == 0x003501C0) {
                const uint32_t width = req.arg(1) & 0xFFFF, height = req.arg(1) >> 16;
                size = 0;
                for (uint32_t s = 0; s < 8; s++)
                    if (SIZES[s].w == width && SIZES[s].h == height) size = s;
            }
            for (int i = 0; i < 3; i++)
                if (select & (1u << i)) cameras[i].size = size, cameras[i].flip = flip, cameras[i].effect = w >> 24;
            req.reply(1, 0);
            return;
        }
        switch (req.id()) {
        case 0x0001: // StartCapture(ports)
            for (int i = 0; i < PORTS; i++)
                if (mask & (1u << i)) ports[i].capturing = true;
            open_webcam();
            start_timer();
            req.reply(1, 0);
            break;
        case 0x0002: { // StopCapture(ports)
            for (int i = 0; i < PORTS; i++)
                if (mask & (1u << i)) ports[i].capturing = false;
            if (!ports[0].capturing && !ports[1].capturing) close_webcam();
            req.reply(1, 0);
            break;
        }
        case 0x0003: reply_word(req, ports[port_index(mask)].capturing); break; // IsBusy
        case 0x0004: req.reply(1, 0); break;                                    // ClearBuffer
        case 0x0005: { // GetVsyncInterruptEvent(port)
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(ports[port_index(mask)].vsync)});
            break;
        }
        case 0x0006: { // GetBufferErrorInterruptEvent(port)
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(ports[port_index(mask)].error)});
            break;
        }
        case 0x0007: { // SetReceiving(destination, port, bytes, transfer unit; process) -> event
            Port &p = ports[port_index(req.arg(1))];
            p.dst = req.arg(0), p.bytes = req.arg(2), p.unit = req.arg(3);
            p.receiving = true, p.finished = false;
            p.received->clear();
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(p.received)});
            break;
        }
        case 0x0008: reply_word(req, ports[port_index(mask)].finished); break; // IsFinishedReceiving
        case 0x0009: { // SetTransferLines(port, lines, width, height)
            each_port(mask, [&](Port &p) {
                p.lines = uint16_t(req.arg(1)), p.width = uint16_t(req.arg(2)), p.height = uint16_t(req.arg(3));
                p.transfer = uint32_t(p.lines) * p.width * 2;
            });
            req.reply(1, 0);
            break;
        }
        case 0x000A: // GetMaxLines(width, height)
        case 0x000D: { // GetMaxBytes(width, height)
            const uint32_t w = req.arg(0) & 0xFFFF, h = req.arg(1) & 0xFFFF;
            constexpr uint32_t UNIT = 256, BUFFER = 2560;
            if (!w || !h || w * h * 2 % UNIT) {
                req.reply(1, 0, 0xE0E05BFD); // out of range
                break;
            }
            if (req.id() == 0x000A) {
                uint32_t lines = std::min(BUFFER / w, h);
                while (lines && (h % lines || lines * w * 2 % UNIT)) lines--;
                reply_word(req, std::max(lines, 1u));
            } else {
                uint32_t bytes = BUFFER;
                while (bytes > UNIT && w * h * 2 % bytes) bytes -= UNIT;
                reply_word(req, bytes);
            }
            break;
        }
        case 0x000B: { // SetTransferBytes(port, bytes, width, height)
            each_port(mask, [&](Port &p) {
                p.width = uint16_t(req.arg(2)), p.height = uint16_t(req.arg(3));
                p.transfer = req.arg(1);
            });
            req.reply(1, 0);
            break;
        }
        case 0x000C: reply_word(req, ports[port_index(mask)].transfer); break; // GetTransferBytes: programs compare it
        case 0x000E: each_port(mask, [&](Port &p) { p.trimming = (req.arg(1) & 0xFF) != 0; }), req.reply(1, 0); break; // SetTrimming
        case 0x000F: reply_word(req, ports[port_index(mask)].trimming); break;                   // IsTrimming
        case 0x0010: { // SetTrimmingParams(port, x0, y0, x1, y1)
            each_port(mask, [&](Port &p) {
                p.x0 = int16_t(req.arg(1)), p.y0 = int16_t(req.arg(2)), p.x1 = int16_t(req.arg(3)), p.y1 = int16_t(req.arg(4));
            });
            req.reply(1, 0);
            break;
        }
        case 0x0011: { // GetTrimmingParams(port)
            const Port &p = ports[port_index(mask)];
            auto r = req.reply(5, 0);
            r.push(uint32_t(p.x0)), r.push(uint32_t(p.y0)), r.push(uint32_t(p.x1)), r.push(uint32_t(p.y1));
            break;
        }
        case 0x0012: { // SetTrimmingParamsCenter(port, trim width, trim height, camera width, camera height)
            each_port(mask, [&](Port &p) {
                // s16 parameters (Face Raiders' height came as 0x10180)
                const int tw = int16_t(req.arg(1)), th = int16_t(req.arg(2)), cw = int16_t(req.arg(3)), ch = int16_t(req.arg(4));
                p.x0 = int16_t((cw - tw) / 2), p.y0 = int16_t((ch - th) / 2), p.x1 = int16_t(p.x0 + tw), p.y1 = int16_t(p.y0 + th);
            });
            req.reply(1, 0);
            break;
        }
        case 0x0013: // Activate(cameras)
            active = mask;
            if (active) start_timer();
            req.reply(1, 0);
            break;
        case 0x0020: // SetFrameRate(cameras, rate)
            for (int i = 0; i < 3; i++)
                if (mask & (1u << i)) cameras[i].rate = req.arg(1) & 0xFF;
            req.reply(1, 0);
            break;
        case 0x0015: // SetExposure(cameras, -5 to 5)
        case 0x0016: // SetWhiteBalance(cameras, 0 automatic, 1 to 5 from 3200 K to 7000 K)
        case 0x0017: // SetWhiteBalanceWithoutBaseUp
        case 0x0022: // SetEffect(cameras, effect, context)
        case 0x0023: { // SetContrast(cameras, 0 to 10, 5 as it is)
            for (int i = 0; i < 3; i++)
                if (mask & (1u << i)) {
                    Camera &c = cameras[i];
                    const uint8_t v = uint8_t(req.arg(1));
                    if (req.id() == 0x0015) c.exposure = std::clamp<int>(int8_t(v), -5, 5);
                    else if (req.id() == 0x0022) c.effect = v;
                    else if (req.id() == 0x0023) c.contrast = std::min<int>(v, 10);
                    else c.white = v;
                }
            req.reply(1, 0);
            break;
        }
        case 0x001D: // FlipImage(cameras, flip, context)
        case 0x001F: // SetSize(cameras, size, context)
        case 0x0025: { // SetOutputFormat(cameras, format, context)
            for (int i = 0; i < 3; i++)
                if (mask & (1u << i)) {
                    Camera &c = cameras[i == 2 ? 2 : i]; // bits: OUT1, IN, OUT2
                    // u8 parameters: the rest of the word is whatever the program had there (Face
                    // Raiders' SetSize gives 0x806: size 6, 512 x 384; the whole word made it 400 x 240
                    // and every line of the picture came out shifted)
                    if (req.id() == 0x001D) c.flip = req.arg(1) & 0xFF;
                    else if (req.id() == 0x001F) c.size = req.arg(1) & 0xFF;
                    else c.format = req.arg(1) & 0xFF;
                }
            req.reply(1, 0);
            break;
        }
        case 0x001E: { // SetDetailSize(cameras, width, height, crop x0, y0, x1, y1, context): the nearest size
            const uint32_t w = req.arg(1) & 0xFFFF, h = req.arg(2) & 0xFFFF;
            uint32_t best = 0;
            for (uint32_t s = 0; s < 8; s++)
                if (SIZES[s].w == w && SIZES[s].h == h) best = s;
            for (int i = 0; i < 3; i++)
                if (mask & (1u << i)) cameras[i].size = best;
            req.reply(1, 0);
            break;
        }
        case 0x0036: { // SetPackageParameterWithContext(context params): size and format inside
            // CameraSelect, Context, Flip, Effect, Size (bytes 0..4)
            const uint32_t w = req.arg(0);
            const uint32_t select = w & 0xFF, size = (req.arg(1) >> 0) & 0xFF;
            for (int i = 0; i < 3; i++)
                if (select & (1u << i)) cameras[i].size = size, cameras[i].flip = (w >> 16) & 0xFF, cameras[i].effect = w >> 24;
            req.reply(1, 0);
            break;
        }
        case 0x001A: case 0x001C: reply_word(req, 1); break; // IsAutoExposure, IsAutoWhiteBalance
        case 0x002A: { // GetLatestVsyncTiming(port, count) -> s64 times into a static buffer
            std::vector<uint8_t> times(size_t(std::min<uint32_t>(req.arg(1), 5)) * 8);
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, times.data(), uint32_t(times.size()));
            break;
        }
        case 0x002B: { // GetStereoCameraCalibrationData: Citra's defaults (a 3DS's)
            struct {
                uint8_t valid_rotation_xy, pad[3];
                float scale, rotation_z, translation_x, translation_y, rotation_x, rotation_y, view_right, view_left,
                    chart_distance, camera_distance;
                int16_t width, height;
                uint8_t reserved[16];
            } d{0, {}, 1.001776f, 0.008322907f, -87.70327f, -7.640038f, 0, 0, 64.66161f, 64.76056f, 250.0f, 35.0f, 640, 480, {}};
            static_assert(sizeof d == 64);
            auto r = req.reply(17, 0);
            uint32_t words[16];
            std::memcpy(words, &d, sizeof d);
            for (uint32_t w : words) r.push(w);
            break;
        }
        case 0x0037: // GetSuitableY2rStandardCoefficient: ITU-R BT.601
        case 0x0038: reply_word(req, 0); break; // PlayShutterSound (one argument): nothing to play here
        case 0x0032: { // GetImageQualityCalibrationData -> 0x18 bytes: zeros (no calibration)
            auto r = req.reply(7, 0);
            for (int i = 0; i < 6; i++) r.push(0);
            break;
        }
        case 0x003B: reply_word(req, active); break; // GetActivatedCamera
        case 0x003D: sleeping = req.arg(0) & 0xFF, req.reply(1, 0); break; // SetSleepCamera(cameras)
        case 0x003C: reply_word(req, sleeping); break; // GetSleepCamera
        case 0x003A: // DriverFinalize
            for (Port &p : ports) p.capturing = false;
            close_webcam();
            req.reply(1, 0);
            break;
        default: // sharpness, frame rate, photo mode, metering windows, lens correction, noise filter, shutter sound,
                 // DriverInitialize, vsync synchronization: nothing to do with a webcam
            for (uint32_t i = 1; i < 0x40; i++) req.cmd[i] = 0; // a getter among them reads 0
            req.reply(1, 0);
        }
    }

    // closed by camera_stop before the module's DLL goes: closing it here, while Windows unloads the DLL
    // (its loader lock held), waited for SDL's camera thread, which needs that lock to end: the window hung
    ~Cam() override = default;
};

std::shared_ptr<Cam> &service() {
    static std::shared_ptr<Cam> cam;
    return cam;
}

} // namespace

void register_camera() {
    service() = std::make_shared<Cam>();
    register_service({"cam:u", "cam:s", "cam:c"}, service());
}

// the program is suspended (HOME) or goes on: suspended, the PC's camera is let go (a console's cameras
// stop too); it is taken again with the next frame the program asks for
void camera_pause(bool paused) {
    if (!paused || !service()) return;
    service()->webcam.want(false, true); // the camera's thread lets it go
}

// the module stops: the PC's camera closed while nothing is being unloaded yet
void camera_stop() {
    if (!service()) return;
    service()->webcam.stop(); // its thread joined: nothing of it runs once the DLL goes
    // the service itself stays: the camera's timer still points at it until the kernel stops
}

} // namespace hle
