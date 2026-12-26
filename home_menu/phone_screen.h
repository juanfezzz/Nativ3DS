#pragma once
// An Android phone as the console's touchscreen (the app in phone/): the window keeps the upper screen
// and the phone shows the lower one, touches it and, if it is the only sensor around, moves the console.
//
// One TCP connection (PORT). Over USB the phone reaches it through `adb reverse`, which this file keeps
// set up while it is on; over WiFi the app finds the PC with a UDP broadcast on the same port. A phone
// over WiFi must type the six-digit code the window shows once; afterwards it proves it holds the key it
// was given then (HMAC-SHA256 of a random number). What comes from this very PC (the USB cable) needs none.
//
// Phone -> PC: "3DSP" version(1) id[16] n name[n], then messages: type u8, length u32 (little endian), data
//   C code[6] | R hmac[32] | A sequence u32 (frame shown) | T down u8, x u16, y u16 (0..65535 over the screen)
//   M six floats (acceleration m/s2, rotation rad/s; x right, y up the phone's screen, z out) | B button u8
//   (1: HOME) | P anything (returned)
//   G buttons u32, x s16, y s16: the buttons drawn on the phone (the console's bits: A 0, B 1, Select 2,
//   Start 3, right 4, left 5, up 6, down 7, R 8, L 9, X 10, Y 11, ZL 14, ZR 15; y up). A gamepad for SDL
// PC -> phone, same shape:
//   H status u8 (0 in, 1 code wanted, 2 proof wanted) pc[16] nonce[32] name | K key[32] or nothing (in)
//   E reason u8 (1 wrong code) | F sequence u32, width u16, height u16, JPEG | P the same back
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>

struct SDL_GPUDevice;
struct SDL_Texture;

namespace phone {

constexpr uint16_t PORT = 24873;
constexpr const char *PACKAGE = "local.homemenu.phone";

struct Motion { // read by the modules (motion.cpp) through the property home.phone_motion
    std::atomic<uint64_t> at_ms{0}; // of the last sample, SDL_GetTicks
    std::atomic<float> value[6]{};
};

enum class Usb { None, Unauthorized, NoApp, Installing, InstallFailed, Ready };

struct Status {
    bool on = false, connected = false, usb = false;
    std::string name;   // the phone's
    std::string asking; // a phone that waits for its code
    std::string code;   // what to type on it
    std::string address;
    Usb cable = Usb::None; // the phone on the USB cable
    bool has_adb = false, has_apk = false;
    int fps = 0, round_trip_ms = 0;
};

bool start(const std::filesystem::path &data, const std::filesystem::path &program, void (*log)(const char *line));
void stop();
Status status();
void install_app(); // on the phone on the cable

// main loop, every turn: touches and motion for the modules, the button HOME (true once per press)
bool update();
// after a module has drawn: its lower screen, if the phone is ready for another picture
void capture(SDL_GPUDevice *device, SDL_Texture *screen);
bool wants_pixels(); // the same without a GPU device: 320x240 RGBA
void submit(const uint8_t *rgba, int width, int height);

} // namespace phone
