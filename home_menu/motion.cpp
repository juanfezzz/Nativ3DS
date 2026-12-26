// The console's motion sensors (hid's accelerometer and gyroscope), from the PC:
// - a gamepad with sensors (SDL3: DualSense, DualShock 4, Switch Pro Controller, Joy-Con...): moving it
//   moves the console. However it is held is the console held upright (posture()): it is taken once it is
//   in the hands and calm, again after it has lain on a table, and with F7 (home.motion_center)
// - the mouse: while its right button is held over a program the console turns with it (the host hides the
//   pointer and adds its movement up in home.mouse_turn); let go, the console stays where it points
// Every movement counts: the gamepad's samples (200 or more a second) are added up as they arrive, and
// what they add up to is handed out over the console's samples (101 a second), a little smoothed.
// What the programs get (hle::motion_sample, from hid.cpp's update) is on the console's axes: x to the
// LEFT, y up out of the touch screen, z away from the player (up on the D-pad); the acceleration with
// gravity in g (at rest, the lower half lying flat: 0, -1, 0) and the rotation about each axis in degrees
// per second, by the right-hand rule. Measured in Ocarina of Time's first person: y positive looks to the
// left and x positive looks down. In here a gamepad or a phone is on axes easier to follow (x right, y up,
// z towards the player); held() turns them round at the end.
// userdata/settings.ini (HOME_MOTION and HOME_MOTION_INVERT do the same):
//   motion=auto (the default: the gamepad if it has sensors, the mouse otherwise) | gamepad | phone | mouse | off
//   motion_invert=x, y and/or z: the rotation about that axis the other way round
// HOME_MOTION_TEST="ax ay az rx ry rz [on off]": fixed values for tests; with the last two (seconds), the
// rotation only for `on` seconds out of every on + off (a constant one is drift the SDK takes away).
// HOME_MOTION_TEST="turn rx ry rz <seconds> <after>": one turn from upright, gravity with it. With "pad"
// instead of "turn", the same made by a gamepad held flat, on SDL's axes (x: its front up, y: to the left).
#include "log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace hle {
extern void (*motion_sample)(float accel[3], float gyro[3]); // hid.cpp
}
#include "phone_screen.h" // phone::Motion

namespace {

enum class Source { Auto, Gamepad, Phone, Mouse, Off };

constexpr float GRAVITY = 9.80665f, DEGREES = 57.29578f;
constexpr float MOUSE_DEGREES_PER_PIXEL = 0.12f, MOUSE_PITCH_LIMIT = 85.0f;
constexpr float SAMPLE = 1.0f / 101; // seconds between the console's samples: what its programs count on
constexpr float BIAS_LIMIT = 20;      // degrees a second: a Switch Pro Controller lying still says 9
constexpr float SMOOTH = 0.012f;     // seconds: a movement is handed out over about this long

struct Vec {
    float x = 0, y = 0, z = 0;
    float length() const { return std::sqrt(x * x + y * y + z * z); }
};

std::string lower(std::string v) {
    for (auto &c : v) c = char(std::tolower(static_cast<unsigned char>(c)));
    return v;
}

// userdata/settings.ini next to the program: the value of key=, or empty
std::string setting(const char *key, const char *env) {
    if (const char *e = std::getenv(env); e && *e) return lower(e);
    const char *base = SDL_GetBasePath();
    std::string dir = base ? base : ".";
    while (dir.size() > 1 && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    std::ifstream in(std::filesystem::u8path(dir) / "userdata" / "settings.ini");
    const std::string prefix = std::string(key) + "=";
    for (std::string line; std::getline(in, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind(prefix, 0) == 0) return lower(line.substr(prefix.size()));
    }
    return {};
}

Source parse_source(const std::string &v) {
    if (v == "gamepad" || v == "mando") return Source::Gamepad;
    if (v == "phone" || v == "telefono") return Source::Phone;
    if (v == "mouse" || v == "raton") return Source::Mouse;
    if (v == "off" || v == "0") return Source::Off;
    return Source::Auto;
}

struct Motion {
    std::mutex lock;
    Source source = Source::Auto;
    float invert[3] = {1, 1, 1};
    std::string asked; // home.motion as last seen
    bool test = false;
    float test_values[6] = {}, test_on = 0, test_off = 0;
    bool test_turn = false, test_pad = false; // HOME_MOTION_TEST="turn ..." and "pad ..."
    uint64_t test_start = 0;
    Vec test_slow{0, -1, 0};
    std::vector<SDL_Gamepad *> pads; // with their sensors on
    uint64_t last_scan = 0, last_ns = 0;

    // what the gamepad has turned since it was last asked. Filled in SDL's event watch, on the thread that
    // reads the gamepads and with SDL's own lock held: nothing of SDL's is called with this one held
    std::mutex turned_lock;
    std::atomic<SDL_JoystickID> pad_id{0};
    Vec turned;                 // degrees, on the console's axes
    uint64_t last_sensor = 0;
    Vec low, high, sum, bias;   // over the last second, to tell a gamepad left lying: its gyroscope's own error
    int counted = 0;
    float window = 0;
    bool lying = false, learnt = false; // learnt: `bias` is from a table, not from the hands

    Vec pending;                // turned and not handed out yet
    Vec slow{0, -1, 0};         // the gamepad's gravity, averaged
    float calm = 0;             // for how long it hasn't moved much, seconds
    float level_c = 1, level_s = 0; // posture(): the turn about x that makes the way it is held upright
    bool provisional = true;
    Sint64 centered = 0;        // home.motion_center as last seen

    float pitch = 0, yaw = 0, pitch_to = 0, yaw_to = 0; // the mouse's, degrees
    float mouse_x = 0, mouse_y = 0;                     // home.mouse_turn as last seen
    bool with_mouse = false;                            // the last to move was the mouse
    const char *said = nullptr;

    void say(const char *what) {
        if (said == what) return;
        said = what;
        LOG("motion: %s", what);
    }

    // gamepads with a gyroscope, their sensors on (every 2 s: one may be plugged in)
    void scan(uint64_t now) {
        if (last_scan && now - last_scan < 2000000000ull) return;
        last_scan = now;
        int count = 0;
        SDL_JoystickID *ids = SDL_GetGamepads(&count);
        for (int i = 0; ids && i < count; i++) {
            // a reference of this module's own (SDL counts them; this module's SDL objects are closed when
            // it stops): one borrowed from another module could be closed under it
            if (std::any_of(pads.begin(), pads.end(), [&](SDL_Gamepad *p) { return SDL_GetGamepadID(p) == ids[i]; })) continue;
            SDL_Gamepad *g = SDL_OpenGamepad(ids[i]);
            if (!g) continue;
            if (!SDL_GamepadHasSensor(g, SDL_SENSOR_GYRO)) {
                SDL_CloseGamepad(g);
                continue;
            }
            SDL_SetGamepadSensorEnabled(g, SDL_SENSOR_GYRO, true);
            if (SDL_GamepadHasSensor(g, SDL_SENSOR_ACCEL)) SDL_SetGamepadSensorEnabled(g, SDL_SENSOR_ACCEL, true);
            LOG("motion: %s has motion sensors: it moves the console", SDL_GetGamepadName(g));
            pads.push_back(g);
        }
        SDL_free(ids);
        pads.erase(std::remove_if(pads.begin(), pads.end(), [](SDL_Gamepad *g) {
                       if (SDL_GamepadConnected(g)) return false;
                       SDL_CloseGamepad(g);
                       return true;
                   }),
                   pads.end());
    }

    // SDL's axes for a gamepad (x to the right, y out of its face, z towards the player) as the console's
    // lower half lying in the same place: x is x, y (towards the hinge) is SDL's -z, z is SDL's y
    static bool SDLCALL watch(void *self, SDL_Event *e) {
        if (e->type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE && e->gsensor.sensor == SDL_SENSOR_GYRO)
            static_cast<Motion *>(self)->turn(e->gsensor);
        return true;
    }
    void turn(const SDL_GamepadSensorEvent &e) {
        if (e.which != pad_id) return;
        std::lock_guard lk(turned_lock);
        const uint64_t at = e.sensor_timestamp ? e.sensor_timestamp : e.timestamp;
        const float dt = at > last_sensor && last_sensor ? float(at - last_sensor) / 1e9f : 0;
        last_sensor = at;
        if (dt <= 0 || dt > 0.1f) return; // the first one, or after a gap
        const Vec w{e.data[0] * DEGREES, -e.data[2] * DEGREES, e.data[1] * DEGREES};
        turned.x += (w.x - bias.x) * dt, turned.y += (w.y - bias.y) * dt, turned.z += (w.z - bias.z) * dt;
        if (!counted) low = high = w, sum = {}, window = 0;
        low = {std::min(low.x, w.x), std::min(low.y, w.y), std::min(low.z, w.z)};
        high = {std::max(high.x, w.x), std::max(high.y, w.y), std::max(high.z, w.z)};
        sum.x += w.x, sum.y += w.y, sum.z += w.z;
        counted++, window += dt;
        if (window < 1) return;
        // hands always shake more than this: it lies on something, and what it measures is its own error
        const Vec mean{sum.x / counted, sum.y / counted, sum.z / counted};
        const float shake = std::max({high.x - low.x, high.y - low.y, high.z - low.z});
        lying = shake < 1.5f && mean.length() < BIAS_LIMIT;
        // until it has lain somewhere, held still in the hands will do. The other modules go on from it
        if (lying || !learnt && shake < 6 && mean.length() < BIAS_LIMIT) {
            bias = mean, learnt = learnt || lying;
            const SDL_PropertiesID g = SDL_GetGlobalProperties();
            SDL_SetFloatProperty(g, "home.gyro_bias_x", bias.x), SDL_SetFloatProperty(g, "home.gyro_bias_y", bias.y);
            SDL_SetFloatProperty(g, "home.gyro_bias_z", bias.z), SDL_SetNumberProperty(g, "home.gyro_bias_of", e.which);
            SDL_SetBooleanProperty(g, "home.gyro_bias_learnt", learnt);
        }
        counted = 0;
    }

    // the way it is held now, from its gravity, is the console held upright
    void posture() {
        const float r = std::hypot(slow.y, slow.z);
        if (r < 0.4f) return; // on its side
        level_c = -slow.y / r, level_s = -slow.z / r;
    }
    Vec levelled(const Vec &v) const { return {v.x, level_c * v.y + level_s * v.z, level_c * v.z - level_s * v.y}; }

    // a movement of `rate` (degrees a second) and a gravity (g), as they are measured, for the program
    void held(const Vec &gravity, const Vec &rate, bool lies, float turn, float accel[3], float gyro[3]) {
        const float size = gravity.length(), keep = std::exp(-SAMPLE / 0.15f);
        slow = {slow.x * keep + gravity.x * (1 - keep), slow.y * keep + gravity.y * (1 - keep), slow.z * keep + gravity.z * (1 - keep)};
        calm = rate.length() < 25 && std::fabs(size - 1) < 0.15f ? calm + SAMPLE : 0;
        if (lies) provisional = true;
        if (provisional && calm > 0.4f) {
            posture();
            if (!lies) provisional = false;
        }
        const Vec w = levelled(rate);
        Vec g = levelled(gravity);
        if (turn != 1 && size > 0.01f) { // turning more or less than the gamepad: its gravity goes along
            const float angle = std::acos(std::clamp(-g.y / size, -1.0f, 1.0f)), side = std::hypot(g.x, g.z);
            if (side > 0.001f) {
                const float to = std::min(angle * turn, std::max(angle, 1.7f));
                g = {g.x / side * std::sin(to) * size, -std::cos(to) * size, g.z / side * std::sin(to) * size};
            }
        }
        accel[0] = -g.x, accel[1] = g.y, accel[2] = -g.z; // on the console's axes: half a turn about y
        gyro[0] = -w.x * turn, gyro[1] = w.y * turn, gyro[2] = -w.z * turn;
    }

    // what is handed out of a movement in one sample, as degrees a second
    static float hand_out(float &left) {
        static const float part = 1 - std::exp(-SAMPLE / SMOOTH);
        const float now = left * part;
        left -= now;
        return now / SAMPLE;
    }

    bool from_gamepad(float accel[3], float gyro[3], float turn) {
        for (SDL_Gamepad *g : pads) {
            float a[3] = {0, GRAVITY, 0};
            if (!SDL_GamepadConnected(g)) continue;
            if (SDL_GamepadSensorEnabled(g, SDL_SENSOR_ACCEL)) SDL_GetGamepadSensorData(g, SDL_SENSOR_ACCEL, a, 3);
            const SDL_JoystickID id = SDL_GetGamepadID(g);
            const SDL_PropertiesID p = SDL_GetGlobalProperties();
            Vec known; // the error another module learnt of this gamepad's
            bool known_learnt = false;
            if (pad_id != id && SDL_GetNumberProperty(p, "home.gyro_bias_of", 0) == Sint64(id))
                known = {SDL_GetFloatProperty(p, "home.gyro_bias_x", 0), SDL_GetFloatProperty(p, "home.gyro_bias_y", 0), SDL_GetFloatProperty(p, "home.gyro_bias_z", 0)},
                known_learnt = SDL_GetBooleanProperty(p, "home.gyro_bias_learnt", false);
            bool lies;
            {
                std::lock_guard lk(turned_lock);
                if (pad_id != id) pad_id = id, turned = {}, last_sensor = 0, counted = 0, bias = known, learnt = known_learnt, lying = false;
                pending.x += turned.x, pending.y += turned.y, pending.z += turned.z;
                turned = {};
                lies = lying;
            }
            // SDL gives the support's push (lying still: +g up); the console, gravity (lying face up: -1 on z)
            const Vec rate{hand_out(pending.x), hand_out(pending.y), hand_out(pending.z)};
            if (with_mouse) {
                if (rate.length() < 40) return false; // it lies there while the mouse is used
                with_mouse = false;
            }
            held({-a[0] / GRAVITY, a[2] / GRAVITY, -a[1] / GRAVITY}, rate, lies, turn, accel, gyro);
            say("from the gamepad's sensors");
            return true;
        }
        return false;
    }

    // the phone that is the touchscreen (phone_screen.h), when no gamepad has sensors: Android's axes are
    // the console's (x right and y up its screen, z out of it), but it gives the support's push
    bool from_phone(float accel[3], float gyro[3], float turn) {
        const auto *m = static_cast<const phone::Motion *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.phone_motion", nullptr));
        if (!m || !m->at_ms || SDL_GetTicks() - m->at_ms > 500) return false;
        const Vec rate{m->value[3] * DEGREES, m->value[4] * DEGREES, m->value[5] * DEGREES};
        if (with_mouse) {
            if (rate.length() < 40) return false;
            with_mouse = false;
        }
        held({-m->value[0] / GRAVITY, -m->value[1] / GRAVITY, -m->value[2] / GRAVITY}, rate, false, turn, accel, gyro);
        say("from the phone");
        return true;
    }

    // upright to begin with; the mouse turns it by `yaw` around the room (about the world's vertical) and
    // tilts it by `pitch` (about the console's x; positive: looking down)
    void mouse_moved(float turn) {
        const auto *m = static_cast<const std::atomic<float> *>(SDL_GetPointerProperty(SDL_GetGlobalProperties(), "home.mouse_turn", nullptr));
        if (!m) return;
        const float x = m[0], y = m[1], dx = x - mouse_x, dy = y - mouse_y;
        mouse_x = x, mouse_y = y;
        if (!last_ns || !dx && !dy) return;
        with_mouse = true;
        // to the right: turning right, clockwise seen from above; down: looking down
        yaw_to -= dx * MOUSE_DEGREES_PER_PIXEL * turn;
        pitch_to = std::clamp(pitch_to + dy * MOUSE_DEGREES_PER_PIXEL * turn, -MOUSE_PITCH_LIMIT, MOUSE_PITCH_LIMIT);
        say("from the mouse (right button held)");
    }
    void from_mouse(float accel[3], float gyro[3]) {
        float pitch_left = pitch_to - pitch, yaw_left = yaw_to - yaw;
        const float pitch_rate = hand_out(pitch_left), yaw_rate = hand_out(yaw_left);
        pitch = pitch_to - pitch_left, yaw = yaw_to - yaw_left;
        const float p = pitch / DEGREES;
        // the world's up in the console's axes, tilted by the pitch: (0, cos p, -sin p); gravity, its opposite
        gyro[0] = pitch_rate, gyro[1] = yaw_rate * std::cos(p), gyro[2] = -yaw_rate * std::sin(p);
        accel[0] = 0, accel[1] = -std::cos(p), accel[2] = std::sin(p);
    }

    void sample(float accel[3], float gyro[3]) {
        std::lock_guard lk(lock);
        accel[0] = 0, accel[1] = -1, accel[2] = 0; // at rest: upright
        gyro[0] = gyro[1] = gyro[2] = 0;
        if (test) {
            const uint64_t t = SDL_GetTicksNS();
            if (test_turn) { // gravity goes along, as with a console in the hands
                if (!test_start) test_start = t, last_ns = t, slow = {0, -1, 0};
                const float at = float(t - test_start) / 1e9f, dt = float(t - last_ns) / 1e9f;
                last_ns = t;
                if (at > test_off && at < test_off + test_on) {
                    const float part = 1 - std::cos((at - test_off) / test_on * 2 * 3.14159265f); // eased: a constant one is drift
                    for (int i = 0; i < 3; i++) gyro[i] = test_values[3 + i] * part;
                    const Vec w{gyro[0] / DEGREES * dt, gyro[1] / DEGREES * dt, gyro[2] / DEGREES * dt};
                    slow = {slow.x - (w.y * slow.z - w.z * slow.y), slow.y - (w.z * slow.x - w.x * slow.z), slow.z - (w.x * slow.y - w.y * slow.x)};
                    const float n = slow.length();
                    slow = {slow.x / n, slow.y / n, slow.z / n};
                }
                if (test_pad) { // from SDL's axes, as from_gamepad does it; `slow` is held()'s too
                    const Vec down = slow;
                    slow = test_slow;
                    held({down.x, -down.z, down.y}, {gyro[0], -gyro[2], gyro[1]}, false, 1, accel, gyro);
                    test_slow = slow, slow = down;
                    return;
                }
                accel[0] = slow.x, accel[1] = slow.y, accel[2] = slow.z;
                return;
            }
            std::memcpy(accel, test_values, 3 * sizeof(float));
            if (!test_start) test_start = t;
            const float since = float(t - test_start) / 1e9f;
            if (test_on <= 0 || std::fmod(since, test_on + test_off) < test_on)
                std::memcpy(gyro, test_values + 3, 3 * sizeof(float));
            return;
        }
        const uint64_t now = SDL_GetTicksNS();
        if (last_ns && now - last_ns > 300000000ull) { // the program stood still: what moved meanwhile doesn't count
            std::lock_guard moved(turned_lock);
            turned = pending = {}, last_ns = 0;
        }
        const SDL_PropertiesID g = SDL_GetGlobalProperties();
        if (const char *chosen = SDL_GetStringProperty(g, "home.motion", ""); asked != chosen) // settings_port.cpp
            asked = chosen, source = parse_source(asked);
        const float turn = float(SDL_GetNumberProperty(g, "home.gyro_sensitivity", 100)) / 100; // settings_port.cpp
        if (const Sint64 c = SDL_GetNumberProperty(g, "home.motion_center", 0); c != centered) {
            centered = c, provisional = false, pitch_to = 0;
            posture();
        }
        if (source == Source::Auto || source == Source::Mouse) mouse_moved(turn);
        else with_mouse = false;
        last_ns = now;
        if (source == Source::Off) return;
        bool done = false;
        if (source == Source::Auto || source == Source::Gamepad) {
            scan(now);
            done = from_gamepad(accel, gyro, turn);
        }
        if (!done && (source == Source::Auto || source == Source::Phone)) done = from_phone(accel, gyro, turn);
        if (!done && source != Source::Gamepad) from_mouse(accel, gyro);
        for (int i = 0; i < 3; i++) gyro[i] *= invert[i];
    }
};

Motion &motion() {
    static Motion m;
    return m;
}

} // namespace

namespace hle {

void register_motion() {
    Motion &m = motion();
    m.source = parse_source(setting("motion", "HOME_MOTION")); // and home.motion, while it runs (settings_port.cpp)
    const std::string invert = setting("motion_invert", "HOME_MOTION_INVERT");
    for (int i = 0; i < 3; i++)
        if (invert.find(char('x' + i)) != std::string::npos) m.invert[i] = -1;
    if (const char *t = std::getenv("HOME_MOTION_TEST"); t && *t) {
        m.test_pad = !std::strncmp(t, "pad ", 4);
        m.test_turn = std::sscanf(t, m.test_pad ? "pad %f %f %f %f %f" : "turn %f %f %f %f %f", &m.test_values[3], &m.test_values[4], &m.test_values[5],
                                  &m.test_on, &m.test_off) == 5;
        m.test = m.test_turn || std::sscanf(t, "%f %f %f %f %f %f %f %f", &m.test_values[0], &m.test_values[1], &m.test_values[2],
                             &m.test_values[3], &m.test_values[4], &m.test_values[5], &m.test_on, &m.test_off) >= 6;
        if (m.test) LOG("motion: fixed values for a test: %s", t);
    }
    SDL_InitSubSystem(SDL_INIT_GAMEPAD | SDL_INIT_SENSOR);
    SDL_AddEventWatch(Motion::watch, &m);
    motion_sample = [](float accel[3], float gyro[3]) { motion().sample(accel, gyro); };
}

// the module stops: the sensors off (the gamepads it opened are closed with the module's SDL objects)
void motion_stop() {
    Motion &m = motion();
    SDL_RemoveEventWatch(Motion::watch, &m);
    std::lock_guard lk(m.lock);
    for (SDL_Gamepad *g : m.pads) SDL_CloseGamepad(g); // the sensors stay as they are: another module may read them
    m.pads.clear();
    motion_sample = nullptr;
}

} // namespace hle
