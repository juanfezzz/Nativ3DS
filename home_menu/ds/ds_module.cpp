// titles/DSGame.dll: a Nintendo DS game (.nds) in the HOME Menu's window, as a module like every other
// program (src/module_api.h). melonDS runs it with its free BIOS replacements and a firmware made from
// the 3DS's own settings (name, language, birthday), so nothing dumped from a DS is needed. The picture is
// a 3DS's in DS mode: 256x192 enlarged to 320x240 on both screens (Start or Select held while it opens:
// each DS pixel as one pixel, smaller). The save data goes to saves/<name>.sav next to the game, the
// format every DS flash card uses. SPDX-License-Identifier: GPL-3.0-or-later (it contains melonDS).
#include "ds_module.h"
#include "dsi_mode.h"
#include "home_dialog.h"
#include "window.h"
#include "../console_clock.h"

#include "module_api.h"
#include "split_view.h"

#include "Args.h"
#include "GBACart.h"
#include "NDS.h"
#include "NDSCart.h"

#include <SDL3/SDL.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <optional>
#include <mutex>
#include <string>
#include <vector>

namespace ds {
namespace {
constexpr int W = 256, H = 192;
constexpr double FRAMES_PER_SECOND = 33513982.0 / 560190.0; // 59.8261
constexpr int RATE = 48000;
constexpr int DRAWN = 4; // the screens are drawn at 1600x960 and 1280x960: every DS pixel is 5x5

std::filesystem::path game, save_file;
int window = 0; // this window's place among those that play DS games (ds_local.cpp)
melonDS::NDS *console = nullptr;
melonDS::DSi *dsi_console = nullptr; // the same one, when it is a DSi
bool order_kept = false;             // dsi::keep_order is done
bool dsi_card = false;               // it runs a game's card, not a program of its NAND
bool dsi_started = false;            // its launcher has opened the program: when it restarts, the program has ended
std::atomic<bool> connections_due{false};
SDL_Thread *thread = nullptr;
SDL_AudioStream *audio = nullptr;
SDL_AudioStream *dialog_audio = nullptr; // the HOME question's sounds: the DS is stopped and its own is silent
std::atomic<bool> ending{false}, paused{false}, switched_off{false}, close_asked{false};
std::atomic<bool> asking{false}, leaving{false}; // HOME: the DS stands still under the question; OK was the answer
std::atomic<uint32_t> keys{0xFFF};
std::atomic<uint32_t> stylus{0}; // bit 16: down; x, y << 8
bool pixel_perfect = false;

std::mutex picture_lock;
std::vector<uint32_t> picture[2];
std::atomic<uint32_t> pictures{0};
uint32_t shown = 0;

std::vector<uint8_t> save_data; // the emulation thread's
uint64_t save_due = 0;

SDL_Texture *raw[2], *screen[2];
home::SplitView view;
home::Backdrop *backdrop = nullptr;
home::Picture *in_window = nullptr;
bool redraw = true;
HomeDialog dialog;
bool home_pressed = false;
uint32_t let_go = 0;       // held when the question was answered: not for the game until they are let go
bool stylus_let_go = true;
int64_t asked_frames = 0; // the pictures shown while the DS stood still, for the automatic control
int language = 5;

const std::vector<uint8_t> &whole_header() { // of the program that runs
    static std::vector<uint8_t> head;
    if (head.empty())
        if (std::ifstream f(game, std::ios::binary); f) head.resize(0x1000), f.read(reinterpret_cast<char *>(head.data()), 0x1000);
    return head;
}

// ---- the save data ----

void write_save() {
    save_due = 0;
    std::error_code ec;
    std::filesystem::create_directories(save_file.parent_path(), ec);
    std::filesystem::path made = save_file;
    made += ".new";
    bool ok;
    {
        std::ofstream f(made, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char *>(save_data.data()), std::streamsize(save_data.size()));
        f.flush();
        ok = bool(f);
    }
    if (ok) std::filesystem::rename(made, save_file, ec);
    log(ok && !ec ? "ds: saved (%zu bytes)" : "ds: the save data (%zu bytes) COULD NOT be written", save_data.size());
}

// ---- the DS's own settings, from the 3DS's (cfg blocks) ----

std::map<uint32_t, std::vector<uint8_t>> cfg_blocks() {
    std::map<uint32_t, std::vector<uint8_t>> blocks;
    std::ifstream f(data_directory() / "cfg_blocks.bin", std::ios::binary);
    uint32_t head[2];
    while (f.read(reinterpret_cast<char *>(head), sizeof head) && head[1] <= 0x10000) {
        std::vector<uint8_t> data(head[1]);
        if (!f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()))) break;
        blocks[head[0]] = std::move(data);
    }
    return blocks;
}

// The internet connections of DS games, as "DS INTERNET" or a game's own settings leave them in the firmware:
// one file for every game. The first one is melonDS's own access point, which goes out through the PC
constexpr size_t CONNECTIONS = 0x300, CONNECTIONS_DSI = 0x600;
std::filesystem::path connections_file() { return data_directory() / "ds" / "connections.bin"; }

void read_connections(melonDS::Firmware &f, bool dsi) {
    const auto kept = whole(connections_file());
    if (kept.size() != CONNECTIONS + CONNECTIONS_DSI) return;
    std::memcpy(f.GetWifiAccessPointPosition(), kept.data(), CONNECTIONS);
    if (dsi) std::memcpy(f.GetExtendedAccessPointPosition(), kept.data() + CONNECTIONS, CONNECTIONS_DSI);
}

void write_connections() {
    connections_due = false;
    const melonDS::Firmware &f = console->SPI.GetFirmware();
    auto kept = whole(connections_file()); // a DS game doesn't touch the three that only a DSi has
    if (kept.size() != CONNECTIONS + CONNECTIONS_DSI) kept.assign(CONNECTIONS + CONNECTIONS_DSI, 0xFF);
    const auto before = kept;
    std::memcpy(kept.data(), f.GetWifiAccessPointPosition(), CONNECTIONS);
    if (dsi_console) std::memcpy(kept.data() + CONNECTIONS, f.GetExtendedAccessPointPosition(), CONNECTIONS_DSI);
    if (kept == before) return;
    std::error_code ec;
    std::filesystem::create_directories(connections_file().parent_path(), ec);
    std::ofstream(connections_file(), std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char *>(kept.data()), std::streamsize(kept.size()));
    log("ds: the internet connections were saved");
}

uint8_t country() { // the same numbers on a DSi
    const auto blocks = cfg_blocks();
    const auto it = blocks.find(0x000B0000);
    return it != blocks.end() && it->second.size() >= 4 && it->second[3] ? it->second[3] : 49; // the United States
}

melonDS::Firmware firmware(bool dsi) {
    melonDS::Firmware f(dsi ? 1 : 0);
    read_connections(f, dsi);
    f.GetHeader().MacAddr[5] = uint8_t(f.GetHeader().MacAddr[5] + window); // two DSs with one address don't hear each other
    f.GetHeader().UpdateChecksum();
    const auto blocks = cfg_blocks();
    auto block = [&](uint32_t id, size_t size) -> const uint8_t * {
        const auto it = blocks.find(id);
        return it != blocks.end() && it->second.size() >= size ? it->second.data() : nullptr;
    };
    std::u16string name;
    if (const uint8_t *b = block(0x000A0000, 20)) name.assign(reinterpret_cast<const char16_t *>(b), 10);
    name.resize(std::min(name.find(u'\0'), name.size()));
    if (name.empty() || name == u"Player") { // not set on the console: the person's own Mii, as everywhere here
        const auto miis = whole(data_directory() / "extdata" / "shared" / "f000000b" / "CFL_DB.dat");
        if (miis.size() > 8 + 0x5C) {
            name.assign(reinterpret_cast<const char16_t *>(miis.data() + 8 + 0x1A), 10);
            name.resize(std::min(name.find(u'\0'), name.size()));
        }
    }
    if (name.empty()) name = u"3DS";
    language = 5;
    if (const uint8_t *b = block(0x000A0002, 1)) language = *b;
    if (language > 5) language = 1; // a DS has the first six
    // the DS profile of System Settings (cfg_nor.h), once it has been saved there: the newest of its two copies
    // that is whole
    const auto flash = whole(data_directory() / "ds" / "nvram.bin");
    std::optional<melonDS::Firmware::UserData> profile;
    if (flash.size() == 0x20000)
        for (int i = 0; i < 2; i++) {
            melonDS::Firmware::UserData u = f.GetUserData()[0];
            std::memcpy(u.Bytes, flash.data() + 0x1FE00 + sizeof u * i, sizeof u);
            if (u.Checksum == melonDS::CRC16(u.Bytes, 0x70, 0xFFFF) && u.NameLength <= 10 && u.MessageLength <= 26 &&
                (!profile || ((u.UpdateCounter - profile->UpdateCounter) & 0x7F) == 1))
                profile = u;
        }
    if (profile && profile->NameLength) name.assign(profile->Nickname, profile->NameLength);
    for (auto &u : f.GetUserData()) {
        std::memset(u.Nickname, 0, sizeof u.Nickname);
        std::copy(name.begin(), name.end(), u.Nickname);
        u.NameLength = uint16_t(name.size());
        if (profile) {
            u.FavoriteColor = profile->FavoriteColor;
            std::memcpy(u.Message, profile->Message, sizeof u.Message);
            u.MessageLength = profile->MessageLength;
        }
        if (const uint8_t *b = block(0x000A0001, 2)) u.BirthdayMonth = b[0], u.BirthdayDay = b[1];
        u.Settings = uint16_t((u.Settings & ~7) | language);
        u.UpdateChecksum();
    }
    return f;
}

// The free BIOS's division never ends when the divisor is zero (it lines both numbers up by doubling the
// divisor) or the dividend is 0x80000000. A DS's own does: maxmod, the sound library of most homebrew,
// divides by zero now and then, and TWiLight Menu++'s sound processor hung there until its interrupts filled
// its stack. The loop is replaced by one that ends, in the unused space behind the code
template <size_t N> void mend_division(std::array<melonDS::u8, N> &bios) {
    auto put = [&](size_t at, uint32_t v) { std::memcpy(bios.data() + at, &v, 4); };
    auto branch = [](uint32_t code, size_t from, size_t to) { return code | (uint32_t((int64_t(to) - int64_t(from) - 8) >> 2) & 0xFFFFFF); };
    constexpr uint32_t loop[] = {0xE1510000, 0x91A01081, 0x91A03083, 0x9AFFFFFB}; // cmp r1, r0; movls r1, r1, lsl #1; movls r3, r3, lsl #1; bls
    size_t at = 0, end = N;
    while (at + 16 <= N && std::memcmp(bios.data() + at, loop, sizeof loop)) at += 4;
    while (end && !bios[end - 1]) end--;
    const size_t code = (end + 31) & ~size_t(15);
    if (at + 0x40 > N || code + 64 > N) return log("ds: the BIOS's division is not the one known");
    const size_t divide = at + 0x10, done = at + 0x3C; // done: its jump to the end of the call
    const uint32_t mended[] = {
        0xE3510000,                               // 00 cmp r1, #0
        branch(0x0A000000, code + 0x04, code + 0x24), // 04 beq zero
        0xE1510000,                               // 08 cmp r1, r0
        branch(0x8A000000, code + 0x0C, divide),  // 0c bhi divide
        0xE3110102,                               // 10 tst r1, #0x80000000
        branch(0x1A000000, code + 0x14, divide),  // 14 bne divide
        0xE1A01081,                               // 18 mov r1, r1, lsl #1
        0xE1A03083,                               // 1c mov r3, r3, lsl #1
        branch(0xEA000000, code + 0x20, code + 0x08), // 20 b 08
        0xE1A01000,                               // 24 zero: mov r1, r0 (the remainder: the dividend)
        0xE3A00001,                               // 28 mov r0, #1
        0xE31C0102,                               // 2c tst r12, #0x80000000 (the sign)
        0x42600000,                               // 30 rsbmi r0, r0, #0
        0x42611000,                               // 34 rsbmi r1, r1, #0
        branch(0xEA000000, code + 0x38, done),    // 38 b done
    };
    for (size_t i = 0; i < std::size(mended); i++) put(code + i * 4, mended[i]);
    put(at, branch(0xEA000000, at, code));
}

// ---- the DS ----

void reset_console() {
    melonDS::RendererSettings settings{};
    settings.ScaleFactor = 1;
    settings.Threaded = true; // the 3D picture on a thread of its own
    console->GPU.GetRenderer().SetRenderSettings(settings);
    console->Reset();
}

void set_clock() {
    if (std::time_t now = console_clock::seconds(); std::tm *t = std::localtime(&now))
        console->RTC.SetDateTime(t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec);
}

// a program only for the DSi: dsi_mode.h
bool make_dsi(const std::vector<uint8_t> &program, std::string &why) {
    const dsi::Dumps dumps = dsi::find();
    if (!dumps.dsi() || !dumps.ds()) return why = "it is only for a DSi: the DS's and the DSi's BIOSes and the DSi's NAND are needed (a folder \"bios\" next to the program)", false;
    melonDS::DSiArgs args;
    args.Firmware = firmware(true);
    args.OutputSampleRate = RATE;
    args.JIT = std::nullopt;
    if (!dsi::read_into(dumps.arm9, *args.ARM9BIOS) || !dsi::read_into(dumps.arm7, *args.ARM7BIOS) || !dsi::read_into(dumps.arm9i, *args.ARM9iBIOS) ||
        !dsi::read_into(dumps.arm7i, *args.ARM7iBIOS))
        return why = "the BIOSes can't be read", false;
    args.DSPHLE = true;
    // from the BIOS's own start this NAND's boot sector is refused (0000FEFE, with a sound sector); with a BIOS
    // it takes for an incomplete one, melonDS does that step itself and starts the NAND's second stage
    (*args.ARM9iBIOS)[0xFFFF] ^= 1;
    const auto &header = *reinterpret_cast<const melonDS::NDSHeader *>(program.data());
    const bool card = header.DSiTitleIDHigh == 0x00030000; // a DSi game's card, not a program of the NAND
    if (!(args.NANDImage = dsi::nand(dumps, *args.ARM7iBIOS, card ? std::vector<uint8_t>() : program, args.Firmware, country(), window, why))) return false;
    console = dsi_console = new melonDS::DSi(std::move(args), nullptr);
    dsi_card = card;
    dsi_started = card;
    order_kept = card;
    reset_console();
    set_clock();
    if (card) {
        melonDS::NDSCart::NDSCartArgs cart_args;
        if (const auto save = whole(save_file); !save.empty()) {
            cart_args.SRAM = std::make_unique<melonDS::u8[]>(save.size());
            std::copy(save.begin(), save.end(), cart_args.SRAM.get());
            cart_args.SRAMLength = melonDS::u32(save.size());
        }
        auto rom = std::make_unique<melonDS::u8[]>(program.size());
        std::copy(program.begin(), program.end(), rom.get());
        auto cart = melonDS::NDSCart::ParseROM(std::move(rom), melonDS::u32(program.size()), nullptr, std::move(cart_args));
        if (!cart) return why = "it isn't a DSi game", false;
        console->SetNDSCart(std::move(cart));
        console->SetupDirectBoot(text_of(game.filename()));
    } else dsi::start_title(*dsi_console, header.DSiTitleIDHigh, header.DSiTitleIDLow);
    console->Start();
    log("ds: on a DSi: %.12s [%.4s]", header.GameTitle, header.GameCode);
    return true;
}

bool make_console(std::string &why) {
    std::ifstream f(game, std::ios::binary | std::ios::ate);
    if (!f) return why = "it can't be read", false;
    uint64_t size = uint64_t(f.tellg());
    if (size < 0x200 || size > 512ull << 20) return why = "it isn't a DS game", false;
    auto rom = std::make_unique<melonDS::u8[]>(size);
    f.seekg(0);
    if (!f.read(reinterpret_cast<char *>(rom.get()), std::streamsize(size))) return why = "it can't be read", false;
    // where homebrew believes it started from: its place on the card
    std::error_code outside;
    auto place = std::filesystem::relative(game, sd_root(), outside);
    if (outside || place.empty() || *place.begin() == "..") place = game.filename();
    std::string started(reinterpret_cast<const char *>(place.generic_u8string().c_str()));
    // TWiLight Menu++'s 3DS edition: its BOOT.NDS only looks for the SD card inside a DSi. All it does is start
    // the menu on that card, the same file in the edition for a DS's flash cards
    if (std::memcmp(rom.get(), "TWLMENUPP", 9) == 0 && std::memcmp(rom.get() + 0x0C, "SRLA", 4) == 0) {
        const auto menu = whole(sd_root() / "_nds" / "TWiLightMenu" / "main.srldr");
        if (menu.size() < 0x200) return why = "TWiLight Menu++'s folder _nds isn't on the SD card", false;
        size = menu.size();
        started = "_nds/TWiLightMenu/main.srldr";
        rom = std::make_unique<melonDS::u8[]>(size);
        std::copy(menu.begin(), menu.end(), rom.get());
    }

    const auto &header = *reinterpret_cast<const melonDS::NDSHeader *>(rom.get());
    if (size >= 0x1000 && (header.UnitCode & 2) && header.ARM9ROMOffset >= 0x4000 && std::memcmp(header.GameCode, "####", 4) && header.GameCode[0]) {
        // a 3DS runs the games for both consoles (2) as a DSi does; without a DSi's files they are DS games
        if (make_dsi(std::vector<uint8_t>(rom.get(), rom.get() + size), why)) return true;
        if (header.UnitCode == 3) return false;
        log("ds: as on a DS: %s", why.c_str());
    }

    melonDS::NDSCart::NDSCartArgs cart_args;
    std::vector<uint8_t> save = whole(save_file);
    if (!save.empty()) {
        cart_args.SRAM = std::make_unique<melonDS::u8[]>(save.size());
        std::copy(save.begin(), save.end(), cart_args.SRAM.get());
        cart_args.SRAMLength = melonDS::u32(save.size());
    }
    // homebrew sees a flash card's SD: the console's own (fat_storage.cmake: without what only a 3DS uses).
    // Nintendo's programs start at 0x4000 of the card, where their secure area is, and have a code. TWiLight
    // Menu++'s 3DS edition looks like one of them, but for its maker (01) and its name
    uint32_t arm9 = 0;
    std::memcpy(&arm9, rom.get() + 0x20, 4);
    const bool homebrew = arm9 < 0x4000 || std::memcmp(rom.get() + 0x0C, "####", 4) == 0 || rom[0x0C] == 0 ||
                          std::memcmp(rom.get(), "TWLMENUPP", 9) == 0;
    if (homebrew) {
        std::error_code ec;
        std::memcpy(rom.get() + 0x0C, "####", 4); // what melonDS knows homebrew by: no save memory, an SD card
        const auto card = sd_root();
        std::filesystem::create_directories(data_directory() / "ds", ec);
        cart_args.SDCard = melonDS::FATStorageArgs{reinterpret_cast<const char *>((data_directory() / "ds" / "homebrew-sd.img").u8string().c_str()), 0, false,
                                                   std::string(reinterpret_cast<const char *>(card.u8string().c_str()))};
    }
    auto cart = melonDS::NDSCart::ParseROM(std::move(rom), melonDS::u32(size), nullptr, std::move(cart_args));
    if (!cart) return why = "it isn't a DS game", false;

    melonDS::NDSArgs args;
    bool own_bios = false;
    args.Firmware = firmware(false);
    // the DS's own BIOSes, if the user has them (dsi_mode.h); else the free ones
    const dsi::Dumps dumps = dsi::find();
    if (dumps.ds()) {
        auto nine = std::make_unique<melonDS::ARM9BIOSImage>();
        auto seven = std::make_unique<melonDS::ARM7BIOSImage>();
        if (dsi::read_into(dumps.arm9, *nine) && dsi::read_into(dumps.arm7, *seven)) args.ARM9BIOS = std::move(nine), args.ARM7BIOS = std::move(seven), own_bios = true;
    }
    log(own_bios ? "ds: with the DS's own BIOSes" : "ds: with the free BIOSes");
    if (!own_bios) mend_division(*args.ARM9BIOS), mend_division(*args.ARM7BIOS);
    args.OutputSampleRate = RATE;
    // the interpreter: with melonDS's recompiler, whatever its options, WordleDS draws nothing
    args.JIT = std::nullopt;
    if (const char *e = std::getenv("HOME_DS_JIT")) { // <block size>,<literals>,<branches>,<fast memory>
        int v[4] = {8, 0, 0, 0};
        std::sscanf(e, "%d,%d,%d,%d", &v[0], &v[1], &v[2], &v[3]);
        args.JIT = melonDS::JITArgs{unsigned(v[0]), v[1] != 0, v[2] != 0, v[3] != 0};
    }
    console = new melonDS::NDS(std::move(args), nullptr);
    reset_console();
    console->SetNDSCart(std::move(cart));
    if (SDL_GetBooleanProperty(shared(), "home.vibration", false)) // the DS Rumble Pak in the other slot
        console->SetGBACart(melonDS::GBACart::LoadAddon(melonDS::GBAAddon_RumblePak, nullptr));
    set_clock();
    console->SetupDirectBoot(started);
    console->Start();
    return true;
}

constexpr uint32_t OF_A_PROGRAM = 0x400; // SCFG_BIOS: the launcher closes the BIOSes' keys as it opens a program,
                                         // and a restart opens them again

// the launcher has handed the DSi over: the program's own header is in memory
bool dsi_program_runs() {
    static const std::vector<uint8_t> head = whole_header();
    const uint8_t *header = dsi_console->MainRAM + (0x02FFE000 & dsi_console->MainRAMMask);
    return head.size() >= 0x238 && std::memcmp(header + 0x230, head.data() + 0x230, 8) == 0 && (dsi_console->SCFG_BIOS & OF_A_PROGRAM);
}

// What the program left in memory for the console's restart: the program to open next ("TLNC", 0x02000300) and what
// it tells it (0x02000000, 0x300 bytes). «DS INTERNET» goes back to the Settings, to the page it was opened from:
// on a 3DS, the DSi's Settings (00030015 HNB<region>) are the console's own.
void open_next() {
    const uint8_t *ram = dsi_console->MainRAM, *order = ram + 0x300;
    uint32_t next[2], own[2];
    std::memcpy(next, order + 0x10, 8), std::memcpy(own, ram + 0x02FFE230 - 0x02000000, 8);
    if (std::memcmp(order, "TLNC", 4) != 0 || !(order[0x18] & 1) || next[1] != 0x00030015 || next[0] >> 8 != 0x484E42) return;
    uint32_t region = 0; // the digit in the titles' numbers
    switch (char(next[0])) {
    case 'E': region = 1; break;
    case 'P': case 'V': case 'U': region = 2; break;
    case 'C': region = 6; break;
    case 'K': region = 7; break;
    }
    // as an application's APT SendDeliverArg keeps it (prepare_runtime.py): who, sizes, the bytes
    std::vector<uint8_t> argument(16 + 0x300);
    const uint32_t from[4] = {own[0], 0x00048000 | (own[1] & 0x7FFF), 0x300, 0};
    std::memcpy(argument.data(), from, 16), std::memcpy(argument.data() + 16, ram, 0x300);
    std::string hex;
    for (uint8_t b : argument) hex += "0123456789abcdef"[b >> 4], hex += "0123456789abcdef"[b & 15];
    SDL_SetStringProperty(shared(), "home.deliver_arg", hex.c_str());
    log("ds: it goes back to the Settings");
    host.launch(0x0004001000020000ull | region << 12, "jump:");
    SDL_Delay(50); // the host hears of it before the end
}

int run(void *) {
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    const uint64_t step = uint64_t(1e9 / FRAMES_PER_SECOND);
    uint64_t due = SDL_GetTicksNS(), second = due, count = 0, seen = 0, busy = 0;
    std::vector<int16_t> sound(4096 * 2);
    bool muted = true; // the first sound, and what follows a pause, comes in softly
    while (!ending) {
        if (leaving) {
            if (save_due) write_save();
            log("ds: closed from its HOME button");
            host.exited(0);
            break;
        }
        if (paused || asking) {
            if (save_due) write_save();
            if (!muted) SDL_ClearAudioStream(audio), muted = true;
            console->SPU.DrainOutput();
            SDL_Delay(5);
            due = SDL_GetTicksNS(), second = due, count = seen = busy = 0;
            continue;
        }
        console->SetKeyMask(keys);
        if (const uint32_t t = stylus; t >> 16) console->TouchScreen(uint16_t(t & 0xFF), uint16_t(t >> 8 & 0xFF));
        else console->ReleaseScreen();
        const uint64_t began = SDL_GetTicksNS();
        if (dsi_console && !dsi_started && !order_kept) order_kept = dsi::keep_order(*dsi_console);
        console->RunFrame();
        busy += SDL_GetTicksNS() - began;
        void *front[2] = {};
        if (console->GPU.GetFramebuffers(&front[0], &front[1]) && front[0] && front[1]) {
            std::lock_guard lk(picture_lock);
            bool fresh = false;
            for (int i = 0; i < 2; i++) {
                fresh |= std::memcmp(picture[i].data(), front[i], W * H * 4) != 0;
                std::memcpy(picture[i].data(), front[i], W * H * 4);
            }
            if (fresh) seen++;
            pictures++;
        }
        const int n = console->SPU.ReadOutput(sound.data(), int(sound.size() / 2));
        if (n > 0 && audio) {
            if (muted) {
                for (int i = 0; i < n * 2; i++) sound[size_t(i)] = int16_t(int(sound[size_t(i)]) * (i / 2) / n);
                const std::vector<int16_t> silence(size_t(RATE) / 25 * 2, 0); // 40 ms ahead
                SDL_PutAudioStreamData(audio, silence.data(), int(silence.size() * 2));
                muted = false;
            }
            SDL_PutAudioStreamData(audio, sound.data(), n * 4);
            // the DS's clock and the sound card's aren't the same: the pitch follows by less than can be heard
            const float queued = float(SDL_GetAudioStreamQueued(audio)) / float(RATE * 4);
            SDL_SetAudioStreamFrequencyRatio(audio, std::clamp(1.0f + (queued - 0.045f) * 0.1f, 0.995f, 1.005f));
            if (queued > 0.25f) SDL_ClearAudioStream(audio);
        }
        const uint64_t now = SDL_GetTicksNS();
        if (save_due && now >= save_due) write_save();
        if (connections_due) write_connections();
        // a DSi's program ends by restarting the console (its launcher would come up): here, the HOME Menu
        if (dsi_console && !dsi_started) dsi_started = dsi_program_runs();
        else if (dsi_console && !dsi_card && !(dsi_console->SCFG_BIOS & OF_A_PROGRAM)) log("ds: the program restarted the DSi: it has ended"), open_next(), switched_off = true;
        count++;
        if (now - second >= 1000000000) {
            SDL_SetNumberProperty(shared(), "home.game_fps", Sint64((seen * 1000000000 + (now - second) / 2) / (now - second)));
            if (std::getenv("HOME_FPS")) log("fps: %llu frames, %llu new pictures, %.1f ms each, %.0f ms of sound", (unsigned long long)count, (unsigned long long)seen, double(busy) / 1e6 / double(count),
                                             audio ? SDL_GetAudioStreamQueued(audio) * 1000.0 / (RATE * 4) : 0.0);
            second = now, count = seen = busy = 0;
        }
        due += step;
        if (now < due) SDL_DelayPrecise(due - now);
        else if (now - due > 100000000) due = now; // far behind: no rush to make up for it
        if (switched_off) { // the game turned the DS off
            if (save_due) write_save();
            host.exited(0);
            break;
        }
    }
    if (save_due) write_save();
    if (close_asked && !ending) host.exited(0);
    return 0;
}

bool start(const ModuleHost *given) {
    host = *given;
    game = std::filesystem::u8path(host.image);
    save_file = game.parent_path() / "saves" / game.stem();
    save_file += ".sav";
    ending = paused = switched_off = close_asked = asking = leaving = false;
    home_pressed = false, let_go = 0, stylus_let_go = true, asked_frames = 0;
    read_settings();
    script.begin();
    window = local_start();
    if (window) { // the first one has the game's save: another DS, another save, a copy of it at first
        std::error_code ec;
        const auto first = save_file;
        save_file.replace_extension();
        save_file += " (" + std::to_string(window + 1) + ").sav";
        if (!std::filesystem::exists(save_file, ec)) std::filesystem::copy_file(first, save_file, ec);
        log("ds: window %d, with its own save: %s", window + 1, text_of(save_file.filename()).c_str());
    }
    for (auto &p : picture) p.assign(W * H, 0xFF000000);
    std::string why;
    if (!make_console(why)) return log("ds: %s: %s", reinterpret_cast<const char *>(game.filename().u8string().c_str()), why.c_str()), false;
    if (const auto *cart = console->NDSCartSlot.GetCart()) log("ds: %.12s [%.4s]", cart->GetHeader().GameTitle, cart->GetHeader().GameCode);
    net_start();

    open_pads();
    pixel_perfect = !script && (pressed_now() & (1u << 2 | 1u << 3));
    for (int i = 0; i < 2; i++) {
        raw[i] = make_texture(W, H, false);
        screen[i] = make_texture((i ? 320 : 400) * DRAWN, 240 * DRAWN, true);
        if (!raw[i] || !screen[i]) return log("ds: no textures: %s", SDL_GetError()), false;
    }
    backdrop = new home::Backdrop, in_window = new home::Picture;
    if (!(audio = open_sound(RATE))) log("ds: no sound: %s", SDL_GetError());
    dialog_audio = open_sound(48000);

    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_SetPointerProperty(p, SDL_PROP_THREAD_CREATE_ENTRY_FUNCTION_POINTER, reinterpret_cast<void *>(run));
    SDL_SetStringProperty(p, SDL_PROP_THREAD_CREATE_NAME_STRING, "nintendo ds");
    SDL_SetNumberProperty(p, SDL_PROP_THREAD_CREATE_STACKSIZE_NUMBER, 16 << 20);
    thread = SDL_CreateThreadWithProperties(p);
    SDL_DestroyProperties(p);
    redraw = true;
    return thread != nullptr;
}

void event(const SDL_Event *e) {
    redraw = true;
    window_event(e, {audio, dialog_audio});
}

bool frame() {
    SDL_Renderer *r = host.renderer;
    int ow = 0, oh = 0;
    SDL_GetCurrentRenderOutputSize(r, &ow, &oh);
    view.update(ow, oh, split, SDL_GetBooleanProperty(shared(), "home.phone_screen", false));

    uint32_t held = script ? script.held : pressed_now(), touch = 0;
    const uint32_t really_held = held;
    bool touching = script && script.touch;
    float px = float(script.touch & 0xFFFF), py = float(script.touch >> 16 & 0x7FFF); // on the 320x240 screen
    if (touching) touch = 1u << 16 | uint32_t(px) * W / 320 | (uint32_t(py) * H / 240) << 8;
    if (!script) {
        float mx, my, lx, ly, tx = -1, ty = -1;
        if (SDL_GetMouseState(&mx, &my) & SDL_BUTTON_LMASK) {
            SDL_RenderCoordinatesFromWindow(r, mx, my, &lx, &ly);
            if (!view.touch_at(lx, ly, tx, ty)) tx = -1;
        }
        if (const auto t = uint64_t(SDL_GetNumberProperty(shared(), "home.phone_touch", 0)); t >> 32)
            tx = float(uint16_t(t)), ty = float(uint16_t(t >> 16));
        if (tx >= 0) {
            touching = true, px = tx, py = ty;
            const float x = pixel_perfect ? tx - 32 : tx * W / 320, y = pixel_perfect ? ty - 24 : ty * H / 240;
            if (x >= 0 && y >= 0 && x < W && y < H) touch = 1u << 16 | uint32_t(x) | uint32_t(y) << 8;
        }
    }
    if (std::exchange(home_pressed, false)) {
        if (dialog.open()) dialog.cancel();
        else asking = true, dialog.show(r, language, dialog_audio);
    }
    if (dialog.open()) {
        const HomeDialog::Answer answer = dialog.update(held & 3, touching, px, py);
        if (answer == HomeDialog::Close) leaving = true;
        if (answer == HomeDialog::Cancel) asking = false, redraw = true, let_go = held, stylus_let_go = !touching;
        if (dialog.fresh() || answer != HomeDialog::None) redraw = true;
        static uint64_t last = 0;
        if (const uint64_t now = SDL_GetTicks() * 60 / 1000; script && now != last) last = now, asked_frames++, redraw = true;
        held = touch = 0;
    }
    let_go &= really_held;
    if (!touching) stylus_let_go = true;
    keys = ~(held & ~let_go) & 0xFFF;
    stylus = stylus_let_go ? touch : 0;

    update_shaking();
    const bool asked = SDL_GetBooleanProperty(shared(), "home.redraw", false);
    if (pictures == shown && !redraw && !asked) return false;
    redraw = false;
    {
        std::lock_guard lk(picture_lock);
        shown = pictures;
        for (int i = 0; i < 2; i++) SDL_UpdateTexture(raw[i], nullptr, picture[i].data(), W * 4);
    }
    SDL_Texture *const target = SDL_GetRenderTarget(r);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    for (int i = 0; i < 2; i++) {
        SDL_SetRenderTarget(r, screen[i]);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        if (dialog.open()) { // the upper screen is black
            if (i) dialog.draw(float(DRAWN));
            continue;
        }
        const float w = float((pixel_perfect ? W : 320) * DRAWN), h = float((pixel_perfect ? H : 240) * DRAWN);
        const SDL_FRect at{((i ? 320 : 400) * DRAWN - w) / 2, (240 * DRAWN - h) / 2, w, h};
        SDL_RenderTexture(r, raw[i], nullptr, &at);
    }
    SDL_SetRenderTarget(r, target);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    backdrop->draw(r, view, screen[0], screen[1]);
    backdrop->screens(view, [&](int i) { in_window->draw(r, screen[i], i, view.rect[i]); });
    char rects[160];
    std::snprintf(rects, sizeof rects, "%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f", view.rect[0].x, view.rect[0].y, view.rect[0].w,
                  view.rect[0].h, view.rect[1].x, view.rect[1].y, view.rect[1].w, view.rect[1].h);
    SDL_SetStringProperty(shared(), "home.screen_rects", rects);
    SDL_SetPointerProperty(shared(), "home.top_screen", screen[0]);
    SDL_SetPointerProperty(shared(), "home.bottom_screen", screen[1]);
    if (script) script.tick(int64_t(shown) + asked_frames, r);
    return true;
}

void pause(bool on) {
    paused = on;
    redraw = true;
}

void notify(ModuleNotice what) {
    if (what == ModuleNotice::HomeButton) home_pressed = true, redraw = true;
    else if (what == ModuleNotice::ApplicationResumed) redraw = true;
    else if (what == ModuleNotice::OrderToClose) { // a DS has nothing to ask: its save data is written, and it ends
        close_asked = true;
        ending = true;
        if (thread) SDL_WaitThread(thread, nullptr), thread = nullptr;
        host.exited(0);
    }
}

void dump() { log("ds: ARM9 at %08x, ARM7 at %08x, frame %u", console ? console->ARM9.R[15] : 0, console ? console->ARM7.R[15] : 0, unsigned(pictures)); }

void fault(const void *) { dump(); }

void stop() {
    ending = true;
    if (thread) SDL_WaitThread(thread, nullptr), thread = nullptr;
    SDL_SetPointerProperty(shared(), "home.top_screen", nullptr);
    SDL_SetPointerProperty(shared(), "home.bottom_screen", nullptr);
    if (console) console->Stop(), connections_due ? write_connections() : void();
    net_stop();
    local_stop();
    melonDS::Platform::Mic_Stop(nullptr);
    delete console, console = nullptr, dsi_console = nullptr;
    if (audio) SDL_DestroyAudioStream(audio), audio = nullptr;
    if (dialog_audio) SDL_DestroyAudioStream(dialog_audio), dialog_audio = nullptr;
    delete backdrop, backdrop = nullptr;
    delete in_window, in_window = nullptr;
    dialog.forget();
    for (int i = 0; i < 2; i++) {
        if (raw[i]) SDL_DestroyTexture(raw[i]);
        if (screen[i]) SDL_DestroyTexture(screen[i]);
        raw[i] = screen[i] = nullptr;
    }
    close_pads();
}

void capture(const uint8_t *, const uint8_t *) {}
void library_result(const LibraryApplet *) {}
void library_message(const LibraryApplet *) {}

const ModuleApi api{MODULE_VERSION, start, event, frame, pause, notify, dump, fault, stop, capture, library_result, library_message};
} // namespace

void shake(uint32_t ms) { shake_for(ms + 24); } // until its next pulse
void stopped(bool off) {
    if (!ending) switched_off = true;
    if (!off) log("ds: the DS stopped by itself");
}

void connections_changed() { connections_due = true; }

void save_changed(const uint8_t *data, uint32_t size) {
    save_data.assign(data, data + size);
    save_due = SDL_GetTicksNS() + 300000000; // once the game has written it all
}

} // namespace ds

MODULE_EXPORT const ModuleApi *module_api() { return &ds::api; }
