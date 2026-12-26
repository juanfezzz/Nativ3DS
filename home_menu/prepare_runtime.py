"""Build the HOME Menu's runtime from the pinned Clockwork runtime."""

import argparse
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))  # the portable Python has no script folder in it
from guest_sync import picture_rate, dsp_sleep, gpu_keeps_priority, gsp_command_queue, monitor_header, steady_sound
from more_services import console_clock, more_services
from pica_effects import pica_effects
from fast_shaders import fast_shaders
from tall_screen import tall_screen
from vertex_batches import phone_processor, vertex_batches
from module_runtime import stoppable, exits, fatal_log, frontend as session, frontend_event_type, frontend_header


def between(source, start, end):
    left = source.index(start)
    return source[left:source.index(end, left)]


class Editor:
    """Replaces text in runtime files; each text must occur exactly once."""

    def __init__(self, src):
        self.src = src

    def read(self, name):
        return (self.src / name).read_text(encoding="utf-8")

    def __call__(self, name, *changes):
        source = self.read(name)
        for old, new in changes:
            if source.count(old) != 1:
                raise SystemExit(f"{name}: expected exactly one match, found {source.count(old)}: {old[:80]!r}")
            source = source.replace(old, new)
        (self.src / name).write_text(source, encoding="utf-8")


def frontend(edit):
    source = edit.read("frontend/sdl.cpp")
    edit("frontend/sdl.cpp",
         ('#include "handoff.h"\n', ''), ('#include "launcher.h"\n', '#include "games.h"\n'),
         (between(source, "// a dump this executable can't play: hand", "void run(void (*start)"), ""),
         ("const char *cli_dump, bool force_launcher, bool play) {", "const char *cli_dump, bool, bool) {"),
         (between(source, "    // the launcher, unless", "    game_path = s.game_path;"), ""),
         # the window, its device and SDL are the host's (src/module_api.h)
         (between(source, "    // SDL's internal checks", "    Settings &s = settings();"), ""),
         (between(source, '    if (std::getenv("YW2_HEADLESS")) {', "    s.load();\n    if (cli_dump)"), ""),
         (between(source, "    SDL_Window *window = SDL_CreateWindow(", "    // the launcher, unless"),
          "    SDL_Window *window = host::config().window;\n    SDL_Renderer *renderer = host::config().renderer;\n"
          "    SDL_GPUDevice *device = host::config().device;\n\n"),
         (between(source, "    std::string game_id; // for its layouts", "    if (device && !pica::gpu::init"), ""),
         (between(source, "SDL_Window *fatal_window = nullptr;", "} // namespace\n\nInput input() {"), ""),
         ("            case SDL_EVENT_QUIT: std::_Exit(0);\n", ""),
         ("        SDL_RenderPresent(renderer); // paced by vsync\n", "        drawn = true; // the host presents it\n"),
         ("ai && pica::gpu::active(), s.ai_upscale_factor", "false, s.ai_upscale_factor"), # its worker can't be stopped
         ("    bool ai = s.ai_upscale;\n", ""),
         ('    if (const char *e = std::getenv("YW2_AI_UPSCALE")) ai = std::atoi(e) != 0; // test override\n', ""),
         ('#include "dump.h"\n', '#include "dump.h"\n#include "host.h"\n'))


def split_view(edit):
    # both screens in one window (split_view.h). The one-screen layouts of upstream (smart, swapped,
    # picture-in-picture) are for other games: their keys and their layout go
    source = edit.read("frontend/sdl.cpp")
    edit("frontend/settings.h", ("    bool single_screen", "    bool split_view = true; // both screens side by side\n    bool single_screen"))
    edit("frontend/settings.cpp",
         ('        else if (k == "single_screen")', '        else if (k == "split_view") split_view = b;\n        else if (k == "single_screen")'),
         ('      << "single_screen="', '      << "split_view=" << split_view << "\\n"\n      << "single_screen="'))
    edit("frontend/sdl.cpp",
         ('#include "games.h"\n', '#include "games.h"\n#include "launch.h"\n#include "split_view.h"\n'),
         # automatic control: a key, as the window would give it (the host sees it first: HOME)
         ('            } else if (w == "log") {\n',
          '            } else if (w == "key" && std::sscanf(line.c_str(), "%*s %63s", arg) == 1) {\n'
          '                SDL_Event event{};\n'
          '                event.type = SDL_EVENT_KEY_DOWN;\n'
          '                const char *name = arg; // ctrl+<key>, shift+<key>\n'
          '                for (bool more = true; more;) {\n'
          '                    more = false;\n'
          '                    if (!SDL_strncasecmp(name, "ctrl+", 5)) event.key.mod |= SDL_KMOD_LCTRL, name += 5, more = true;\n'
          '                    if (!SDL_strncasecmp(name, "shift+", 6)) event.key.mod |= SDL_KMOD_LSHIFT, name += 6, more = true;\n'
          '                }\n'
          '                event.key.scancode = SDL_GetScancodeFromName(name);\n'
          '                event.key.down = true;\n'
          '                LOG("control: key %s (%d)", arg, int(event.key.scancode));\n'
          '                if (event.key.scancode != SDL_SCANCODE_UNKNOWN) SDL_PushEvent(&event);\n'
          '            } else if ((w == "keyup" || w == "keyrepeat") && std::sscanf(line.c_str(), "%*s %63s", arg) == 1) {\n'
          '                SDL_Event event{}; // a key let go, or held (what the system repeats)\n'
          '                event.type = w == "keyup" ? SDL_EVENT_KEY_UP : SDL_EVENT_KEY_DOWN;\n'
          '                event.key.scancode = SDL_GetScancodeFromName(arg);\n'
          '                event.key.down = w != "keyup", event.key.repeat = w == "keyrepeat";\n'
          '                LOG("control: %s %s", w.c_str(), arg);\n'
          '                if (event.key.scancode != SDL_SCANCODE_UNKNOWN) SDL_PushEvent(&event);\n'
          '            } else if (w == "log") {\n'),
         (between(source, "    Layout layout;\n", "    SDL_Window *window = "),
          """    home::SplitView view;
    home::Backdrop backdrop;
    SDL_Rect desktop;
    // the resolution that covers the split view on the whole desktop, for good: the surfaces kept by
    // the renderer are of one scale, and mixing two of them shows stale ones
    if (const int chosen = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.scale", 0))) pica::set_resolution_scale(chosen); // Settings, the port's page
    else if (SDL_GetDisplayBounds(SDL_GetPrimaryDisplay(), &desktop))
        pica::set_resolution_scale(home::SplitView::scale_for(desktop.w, desktop.h));
"""),
         ("    pica::set_hud_scale(float(s.hud_size) / 100.0f);\n    pica::set_camera_zoom(float(s.camera_zoom) / 100.0f);\n",
          "    // the menu's screens are shown as they are: no smaller HUD, no pulled-back camera\n"
          "    pica::set_hud_scale(1);\n    pica::set_camera_zoom(1);\n"),
         ("    pica::set_widescreen(s.widescreen);\n    pica::set_resolution_scale(s.resolution);\n",
          "    pica::set_widescreen(false);\n"),
         (between(source, "    layout.game = game_id;", "    // a line of text over the game"),
          '    LOG("window: %s renderer", SDL_GetRendererName(renderer));\n'),
         (between(source, "    // applies a layout change,", "    SDL_Texture *textures[2];"),
          """    auto relayout = [&] {
        int ow = 0, oh = 0;
        SDL_GetCurrentRenderOutputSize(renderer, &ow, &oh);
        view.update(ow, oh, s.split_view);
    };
    relayout();

"""),
         ("if (e.key.scancode == SDL_SCANCODE_F9) s.single_screen = !s.single_screen, relayout();",
          "{} // F9 is the window's"),
         (between(source, "                if (e.key.scancode == SDL_SCANCODE_TAB)", "                if (e.key.scancode == SDL_SCANCODE_F12 &&"), ""),
         (between(source, "                if (e.key.scancode == SDL_SCANCODE_F7) {", "                break;\n            case SDL_EVENT_GAMEPAD_BUTTON_DOWN"), ""),
         (between(source, "            case SDL_EVENT_GAMEPAD_BUTTON_DOWN:", "            default: break;\n            }\n        }\n\n        // smart"), ""),
         (between(source, "        // smart layout: follow", "        Input in;\n        in.buttons = keyboard"), "        relayout();\n"),
         ("layout.touch_at(", "view.touch_at("),
         # nothing to show yet: the host shows what was there before
         ("        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);\n        SDL_RenderClear(renderer);\n",
          "        if (top_frames == 0) continue;\n"
          "        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);\n        SDL_RenderClear(renderer);\n"),
         # automatic control goes on where the menu before this one left it
         ('        if (const char *env = std::getenv("YW2_CONTROL")) dir = env;\n',
          '        if (const char *env = std::getenv("YW2_CONTROL")) dir = env;\n'
          '        next = size_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.control", 0));\n'),
         # (a wait, hold or tap the menu ended in starts again in the next one)
         # a module that stood still (the menu while a game ran) goes on from where the other left it
         ("        bool changed = false;\n        while (true) {\n            if (until >= 0 && frame < until) break;\n",
          "        bool changed = false;\n"
          '        if (size_t shared = size_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.control", 0)); shared > next) {\n'
          "            std::lock_guard lk(lock);\n"
          "            next = shared, held = {}, until = -1, changed = true;\n"
          "        }\n"
          "        while (true) {\n            if (until >= 0 && frame < until) break;\n"),
         ("            std::string line = lines[next++];\n",
          "            std::string line = lines[next++];\n"
          '            SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.control",\n'
          '                                  Sint64(line.rfind("wait", 0) && line.rfind("hold", 0) && line.rfind("tap", 0) ? next : next - 1));\n'),
         ("                held = {}, until = -1, changed = true;\n",
          "                held = {}, until = -1, changed = true;\n"
          '                SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.control", Sint64(next));\n'),
         ("            current_input = in;\n", "            current_input = control ? Input{} : in; // automatic control: only its own input\n"),
         (between(source, "                    float logical = float(frame_width[i])", "                    shown_gpu[i] = gpu_texture("), ""),
         (between(source, "                    // the layout is in native", "                }\n                SDL_UpdateTexture("), ""),
         (between(source, "        for (int i : {layout.first", "        if (!message.empty()"),
          """        SDL_Texture *shown[2];
        for (int i = 0; i < 2; i++) {
            shown[i] = shown_gpu[i] ? shown_gpu[i] : textures[i];
            SDL_SetTextureScaleMode(shown[i], SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(shown[i], SDL_BLENDMODE_NONE);
        }
        if (view.layout != view.STACKED) backdrop.draw(renderer, view, shown[0], shown[1]);
        for (int i = 0; i < 2; i++) SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);
"""),
         ("        if (!message.empty()", "        int out_w = 0, out_h = 0;\n        SDL_GetCurrentRenderOutputSize(renderer, &out_w, &out_h);\n        if (!message.empty()"),
         ("(layout.w - tw) / 2), y = layout.h - th", "(float(out_w) - tw) / 2), y = float(out_h) - th"),
         (" // in logical units, over the bottom edge", " // over the bottom edge"),
         (between(source, "    uint64_t last_scene = 0;", "    std::vector<SDL_Gamepad *> pads;"), ""))
    # the unused layouts themselves
    source = edit.read("frontend/sdl.cpp")
    edit("frontend/sdl.cpp",
         (between(source, "// How one screen is arranged", "int SDLCALL game_thread"), ""))


def gpu(edit):
    # The lower screen is drawn into the last 320 of the 400 rows of the buffer both screens share
    # and transferred from there: an address inside the surface. Without this such transfers go
    # through guest memory, at the console's resolution and with a readback every frame.
    edit("video/gpu/gpu.cpp",
         ("        if (!s->depth && s->addr == p && s->width == in_w && s->height == in_h) src = s.get();\n"
          "    // the LCDs",
          """        if (!s->depth && s->addr == p && s->width == in_w && s->height == in_h) src = s.get();
    uint32_t first_row = 0, rows = 0; // of a surface that starts earlier; 0 rows: all of it
    if (!src)
        for (auto &s : surfaces) {
            const uint32_t row = s->width * s->bpp();
            if (s->depth || s->margin || s->width != in_w || p <= s->addr || p >= s->addr + s->bytes() ||
                (p - s->addr) % (row * 8) || (flags >> 24 & 3))
                continue;
            first_row = (p - s->addr) / row;
            if (first_row + out_h > s->height) continue;
            if (!src || s->last_used >= src->last_used) src = s.get(), rows = out_h;
        }
    // the LCDs"""),
         ("    int w = int(src->th >> vs), h", "    int w = int((rows ? rows * uint32_t(src->scale) : src->th) >> vs), h"),
         ("    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);\n    auto blit = [&](SDL_GPUTexture *from, SDL_GPUTexture *target) {",
          """    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    static SDL_GPUTexture *part_texture = nullptr; // reused: one a frame would pile up
    static uint32_t part_tw = 0, part_th = 0;
    SDL_GPUTexture *part = nullptr; // the transferred rows
    const uint32_t part_h = rows * uint32_t(src->scale);
    if (rows) {
        if (!part_texture || part_tw != src->tw || part_th != part_h) {
            if (part_texture) SDL_ReleaseGPUTexture(dev, part_texture);
            part_tw = src->tw, part_th = part_h;
            part_texture = make_texture(part_tw, part_th, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
        }
        part = part_texture;
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
        SDL_GPUTextureLocation from{}, to{};
        from.texture = src->tex, from.y = first_row * uint32_t(src->scale), to.texture = part;
        SDL_CopyGPUTextureToTexture(copy, &from, &to, src->tw, part_h, 1, false);
        SDL_EndGPUCopyPass(copy);
    }
    auto blit = [&](SDL_GPUTexture *from, SDL_GPUTexture *target) {"""),
         ("float(src->tw), float(src->th)}, {int32_t(flags & 1)", "float(src->tw), float(part ? part_h : src->th)}, {int32_t(flags & 1)"),
         ("    blit(src->tex, f.tex[slot]);\n", "    blit(part ? part : src->tex, f.tex[slot]);\n"),
         # The PICA's color buffer format (register 0x117) numbers RGB5A1 2 and RGB565 3, the
         # reverse of the LCD/transfer formats (FbFormat): the HOME transition draws its snapshot of
         # the menu as RGB565 (3) and samples it as an RGB565 texture
         ("    uint32_t cfmt = (regs[COLOR_FORMAT] >> 16) & 7, dfmt = regs[DEPTH_FORMAT] & 3;\n",
          "    uint32_t cfmt = pica_color_format((regs[COLOR_FORMAT] >> 16) & 7), dfmt = regs[DEPTH_FORMAT] & 3;\n"),
         # RGB8 and RGB565 buffers keep no alpha: the surface (RGBA) must stay opaque, or what is
         # drawn there with blending leaves holes when the buffer is sampled as a texture (the
         # menu's own snapshot in the HOME transition showed the game through a rectangle)
         ("    k.color_mask = regs[COLOR_WRITE_ALLOW] ? uint8_t((dm >> 8) & 0xF) : 0;\n",
          "    k.color_mask = regs[COLOR_WRITE_ALLOW] ? uint8_t((dm >> 8) & 0xF) : 0;\n"
          "    if (cfmt == FB_RGB8 || cfmt == FB_RGB565) k.color_mask &= 0x7;\n"),
         # a buffer drawn with alpha (RGBA8, RGB5A1, RGBA4) sampled as a texture without it (RGB8,
         # RGB565, ETC1) is opaque on the console, which reads the same bits: the GPU copy keeps the
         # alpha, so it is decoded from memory instead
         ("    if (s && s->width == t.width && s->height == t.height && !s->reload && !overwritten(s)) {\n",
          "    const bool loses_alpha = (t.format == 1 || t.format == 3 || t.format == 12) && s &&\n"
          "                             (s->format == FB_RGBA8 || s->format == FB_RGB5A1 || s->format == FB_RGBA4);\n"
          "    if (s && !loses_alpha && s->width == t.width && s->height == t.height && !s->reload && !overwritten(s)) {\n"))
    edit("video/color.h",
         ("inline uint32_t fb_bpp(", "// the PICA's color buffer register numbers RGB5A1 2 and RGB565 3\n"
          "inline uint32_t pica_color_format(uint32_t f) { return f == 2 ? FB_RGB5A1 : f == 3 ? FB_RGB565 : f; }\n\n"
          "inline uint32_t fb_bpp("))
    edit("video/raster.cpp",
         ("    cur.color_format = (regs[COLOR_FORMAT] >> 16) & 7;\n",
          "    cur.color_format = pica_color_format((regs[COLOR_FORMAT] >> 16) & 7);\n"))


def services(edit):
    # Not every command the HOME Menu sends is known here: log each one (once per service and
    # command), answer success with zeros and go on. HOME_STRICT stops at the first one instead.
    edit("hle/service.h",
         ("[[noreturn]] void unimplemented(", "void unimplemented("),
         ("stops with a message naming the service and command; for commands not implemented yet",
          "logs the service and command, and answers success with zeros (HOME_STRICT: stops)"))
    source = edit.read("hle/service.cpp")
    edit("hle/service.cpp",
         (between(source, '    fatal("service %s: command', "std::shared_ptr<Service> find_port"),
          '''    if (std::getenv("HOME_STRICT"))
        fatal("service %s: command %#06x (header %08x) not implemented; args:%s (lr=%08x)", s.name.c_str(), req.id(),
              req.header(), args.c_str(), req.ctx->r[14]);
    static std::map<std::pair<std::string, uint32_t>, int> seen;
    if (seen[{s.name, req.header()}]++ == 0)
        LOG("[missing] %s command %#06x (header %08x) args:%s (lr=%08x)", s.name.c_str(), req.id(), req.header(),
            args.c_str(), req.ctx->r[14]);
    // a buffer only the service writes (mapped, write only) reads as zeros too, not as what the program
    // had left there
    for (uint32_t i = 1 + req.normal_count(), end = i + (req.header() & 0x3F); i + 1 < std::min<uint32_t>(end, 64);) {
        const uint32_t d = req.in[i];
        if ((d & 0xF) == 0xC && req.in[i + 1]) std::memset(mem::ptr(req.in[i + 1]), 0, d >> 4);
        i += (d & 0xE) == 0 ? 2 + ((d & 0x20) ? 0 : (d >> 26)) : 2;
    }
    // every word of the reply after the header reads as zero
    for (uint32_t i = 1; i < 0x40; i++) req.cmd[i] = 0;
    req.cmd[0] = uint32_t(req.id()) << 16 | 1 << 6;
}

'''),
         ("void register_offline();",
          "void register_offline();\nvoid register_microphone();\nvoid register_program_services();"),
         ("    register_offline();\n", "    register_offline();\n    register_microphone();\n    register_program_services();\n"),
         ("} // namespace\n\nvoid unimplemented(",
          '''
// each command a service receives, the first time: what the HOME Menu asks for
void record_request(const Service &s, const Request &req) {
    static std::map<std::pair<std::string, uint32_t>, int> seen;
    if (seen[{s.name, req.header()}]++ == 0) LOG("[first] %s %08x", s.name.c_str(), req.header());
    // HOME_IPC_LOG=<part of a service's name>: every request to it, with its first words (what a
    // program and a service say to each other, as Face Raiders and APT at the HOME button)
    static const char *every = std::getenv("HOME_IPC_LOG");
    if (every && *every && s.name.find(every) != std::string::npos) {
        std::string args;
        for (uint32_t i = 0; i < std::min<uint32_t>(req.normal_count(), 5); i++) {
            char buf[16];
            std::snprintf(buf, sizeof buf, " %08x", req.arg(int(i)));
            args += buf;
        }
        LOG("[ipc] %s %08x%s (thread %u)", s.name.c_str(), req.header(), args.c_str(),
            kernel::k().current ? kernel::k().current->id : 0u);
    }
}
} // namespace

void unimplemented('''),
         ("    service.handle(req);", "    record_request(service, req);\n    service.handle(req);"))
    edit("hle/stubs.cpp", ("        if (it == outputs.end()) unimplemented(*this, req);",
                           "        if (it == outputs.end()) return unimplemented(*this, req);"))
    edit("hle/err.cpp",
         ("        if (req.id() != 0x0001) unimplemented(*this, req);",
          "        if (req.id() != 0x0001) return unimplemented(*this, req);"),
         # the result follows the error type/revision word directly
         ("name, w[2], w[3], w[6], w[5]", "name, w[1], w[2], w[6], w[5]"))
    # the system applet's APT is in home_menu/apt.cpp
    edit("hle/apt.cpp",
         ('void register_apt() { register_service({"APT:A", "APT:U", "APT:S"}, std::make_shared<Apt>()); }',
          "void register_apt() {}\n"
          "// an installed title's module (title_program.cpp): the APT an application has\n"
          'void register_application_apt() { register_service({"APT:A", "APT:U", "APT:S"}, std::make_shared<Apt>()); }'),
         # the system's shared font, as the menu's APT gives it (src/shared_font.cpp): the built-in
         # applications draw their text with it (Mii Maker read address 0 without it)
         ("namespace hle {\nnamespace {\n",
          "#include \"apt_wrap.h\"\nnamespace hle {\nvoid reply_shared_font(Request &req); // src/shared_font.cpp\nnamespace {\n"),
         ("        case 0x004F: // SetAppCpuTimeLimit(fixed, percent)\n",
          "        case 0x0044: reply_shared_font(req); break; // GetSharedFont\n"
          "        case 0x004F: // SetAppCpuTimeLimit(fixed, percent)\n"),
         # library applets (the error/EULA applet, the keyboard...), which aren't here: the program
         # prepares one, waits for it to register, sends it the capture info (it answers with its
         # capture memory) and starts it with its parameter, which is logged; it ends at once and
         # gives the parameter back
         ("    bool has_parameter = false;\n    Parameter parameter;\n",
          """    bool has_parameter = false;
    Parameter parameter;
    uint32_t library_applet = 0;
    std::shared_ptr<kernel::Object> parameter_object;
    std::vector<uint8_t> parameter_data;
    static std::string hex(const uint8_t *p, uint32_t n) {
        std::string s;
        char b[4];
        for (uint32_t i = 0; i < n; i++) std::snprintf(b, sizeof b, "%02x", p[i]), s += b;
        return s;
    }
    // The software keyboard (home_menu/keyboard.cpp): its configuration (libctru's SwkbdState) comes
    // as the parameter, and its text goes to the start of the shared memory the program passes
    void keyboard(Request &req, std::vector<uint8_t> &config, uint32_t handle) {
        if (config.size() < 0x14C) return;
        auto field = [&](uint32_t at, auto value) { std::memcpy(config.data() + at, &value, sizeof value); };
        auto u32_at = [&](uint32_t at) { uint32_t v; std::memcpy(&v, config.data() + at, 4); return v; };
        uint16_t max_length;
        std::memcpy(&max_length, config.data() + 0x20, 2);
        std::u16string hint;
        for (uint32_t at = 0x90; at + 1 < 0x112; at += 2) {
            char16_t c;
            std::memcpy(&c, config.data() + at, 2);
            if (!c) break;
            hint += c;
        }
        auto block = kernel::get<kernel::SharedMemory>(handle);
        std::u16string initial;
        const int32_t initial_at = int32_t(u32_at(0x120));
        if (block && block->address && initial_at >= 0 && uint32_t(initial_at) < block->size)
            for (uint32_t at = uint32_t(initial_at); at + 1 < block->size; at += 2) {
                char16_t c;
                std::memcpy(&c, mem::ptr(block->address + at), 2);
                if (!c) break;
                initial += c;
            }
        const uint32_t buttons = u32_at(0x04); // 0: one, 1: two, 2: three
        std::u16string text;
        req.lock->unlock(); // a program waits for its keyboard; the others go on
        const bool ok = keyboard_text(hint, initial, max_length, text);
        req.lock->lock();
        // the right button (confirm) or the left one (cancel)
        const int32_t result = buttons == 0 ? 0 : buttons == 1 ? (ok ? 2 : 1) : (ok ? 5 : 3);
        if (ok && block && block->address) {
            const uint32_t room = block->size / 2 - 1;
            if (text.size() > room) text.resize(room);
            text.push_back(0);
            std::memcpy(mem::ptr(block->address), text.data(), 2 * text.size());
            text.pop_back();
        }
        field(0x138, result);
        field(0x144, uint32_t(0));
        field(0x148, uint16_t(ok ? text.size() : 0));
        LOG("apt: software keyboard -> %s, %zu characters (result %d)", ok ? "text" : "cancelled", text.size(), result);
    }
    // The Mii selector: answers with the console's own Mii (home_menu/mii.cpp), as Citra's MiiResult
    // (0x84 bytes: return code, guest flag and index, the Mii with its CRC, guest name); with no Mii,
    // "cancelled"
    void mii_selector(std::vector<uint8_t> &data) {
        std::vector<uint8_t> result(0x84, 0);
        const bool found = own_mii(result.data() + 0xC);
        const uint32_t code = found ? 0 : 0xFFFFFFFF;
        std::memcpy(result.data(), &code, 4);
        LOG("apt: Mii selector -> %s", found ? "the console's own Mii" : "no Mii (cancelled)");
        data = std::move(result);
    }
"""),
         ("    void send_parameter(Parameter p) {\n        parameter = p;\n",
          "    void send_parameter(Parameter p) {\n        parameter = p;\n"
          "        parameter_object.reset();\n        parameter_data.clear();\n"),
         ("            bool registered = app == APPID_HOMEMENU || app == APPID_APPLICATION || app == 0;\n",
          "            bool registered = app == APPID_HOMEMENU || app == APPID_APPLICATION || app == 0 ||\n"
          "                              (library_applet && app == library_applet);\n"),
         ("""            r.push(0); // parameter data size
            r.push_handles({parameter.handle}, true);
            req.push_static_buffer(r, 0, nullptr, 0);""",
          """            const uint32_t n = std::min<uint32_t>(uint32_t(parameter_data.size()), req.arg(1));
            r.push(n); // parameter data size
            r.push_handles({parameter_object ? kernel::add_handle(parameter_object) : parameter.handle}, true);
            req.push_static_buffer(r, 0, parameter_data.data(), n);"""),
         ("        case 0x003B: // CancelLibraryApplet(exiting): none running\n",
          """        case 0x0016: // PreloadLibraryApplet(app id)
        case 0x0018: // PrepareToStartLibraryApplet(app id)
            library_applet = req.arg(0);
            LOG("apt: Prepare library applet %#x", library_applet);
            req.reply(1, 0);
            break;
        case 0x000C: { // SendParameter(from, to, signal, size, handle, buffer)
            const uint32_t size = req.in[7] ? std::min<uint32_t>(req.arg(3), 0x1000) : 0;
            std::vector<uint8_t> data(size);
            if (size) std::memcpy(data.data(), mem::ptr(req.in[8]), size);
            LOG("apt: SendParameter(%#x -> %#x, signal %u, %s)", req.arg(0), req.arg(1), req.arg(2),
                hex(data.data(), std::min<uint32_t>(size, 0x40)).c_str());
            req.reply(1, 0);
            if (req.arg(2) == 2) { // Request: the applet answers with its capture memory
                send_parameter({req.arg(1), 3, 0});
                auto block = std::make_shared<kernel::SharedMemory>();
                uint32_t bytes = 0;
                if (size >= 4) std::memcpy(&bytes, data.data(), 4);
                block->size = std::clamp<uint32_t>(bytes, 0x1000, 0x400000);
                block->name = "library applet capture";
                parameter_object = block;
                parameter_data = std::move(data);
            }
            break;
        }
        case 0x0046:   // Wrap(output size, input size, nonce offset, nonce size, input, output)
        case 0x0047: { // Unwrap: AES-CCM with keyslot 0x31 (home_menu/apt_wrap.cpp), as on a console:
                       // Mario Kart 7 seals its players' data for the other consoles with it
            const uint32_t out_size = req.arg(0), in_size = req.arg(1);
            std::vector<uint8_t> in(in_size), out(out_size, 0);
            std::memcpy(in.data(), mem::ptr(req.in[6]), in_size);
            const bool ok = req.id() == 0x0046 ? apt_wrap::wrap(in, req.arg(2), req.arg(3), out)
                                               : apt_wrap::unwrap(in, req.arg(2), req.arg(3), out);
            std::memcpy(mem::ptr(req.in[8]), out.data(), out_size);
            // a MAC that doesn't match: an error of module PS, wrong argument
            auto r = req.reply(1, 4, ok ? kernel::RESULT_OK : 0xC8E10401u);
            r.push(req.in[5]);
            r.push(req.in[6]);
            r.push(req.in[7]);
            r.push(req.in[8]);
            break;
        }
        case 0x001E: { // StartLibraryApplet(app id, size, handle, parameter): ends at once
            const uint32_t size = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x1000) : 0;
            std::vector<uint8_t> data(size);
            if (size) std::memcpy(data.data(), mem::ptr(req.in[6]), size);
            LOG("apt: StartLibraryApplet(%#x, %#x bytes: %s): not available", req.arg(0), size,
                hex(data.data(), std::min<uint32_t>(size, 0x80)).c_str());
            if (req.arg(0) == 0x401) keyboard(req, data, req.in[4]); // the software keyboard
            if (req.arg(0) == 0x402) mii_selector(data); // the Mii selector
            req.reply(1, 0);
            send_parameter({req.arg(0), 10, 0}); // WakeupByExit, with the parameter as it was
            parameter_data = std::move(data);
            library_applet = 0;
            break;
        }
        case 0x003B: // CancelLibraryApplet(exiting): none running\n"""),
         ('#include "log.h"\n\n#include <algorithm>\n',
          '#include "log.h"\n#include "memory.h"\n\n#include <algorithm>\n#include <cstdio>\n#include <cstring>\n#include <string>\n#include <vector>\n\n'
          'namespace hle {\nbool keyboard_text(const std::u16string &hint, const std::u16string &initial, unsigned max_length, std::u16string &text);\nbool own_mii(uint8_t *checksummed);\n}\n'))


def own_mii(edit):
    """frd: the console's own Mii (home_menu/mii.cpp), for the Friend List and the like."""
    edit("hle/frd.cpp",
         ("""        case 0x0009: { // GetMyScreenName -> 11 UTF-16 units
            auto r = req.reply(7, 0);
            const char *name = "Player";
            uint16_t units[12] = {};
            for (size_t i = 0; name[i] && i < 10; i++) units[i] = uint16_t(name[i]);
""", """        case 0x0007:   // GetMyPreference -> public mode, show game, show history
        case 0x000C:   // GetMyPlayingGame -> game key (title id, version, padding)
        case 0x000D:   // GetMyFavoriteGame -> game key
        case 0x000F: { // GetMyComment -> 17 UTF-16 units
            // empty, of the size the program reads (a bare result left whatever was there: "?"比?")
            const uint32_t words = req.id() == 0x0007 ? 3 : req.id() == 0x000F ? 9 : 4;
            auto r = req.reply(1 + words, 0);
            for (uint32_t i = 0; i < words; i++) r.push(0);
            break;
        }
        case 0x000A: { // GetMyMii -> the Mii with its checksum (0x60 bytes); zeros: none yet
            uint32_t words[24] = {};
            own_mii(reinterpret_cast<uint8_t *>(words));
            auto r = req.reply(25, 0);
            for (uint32_t w : words) r.push(w);
            break;
        }
        case 0x0009: { // GetMyScreenName -> 11 UTF-16 units: the Mii's nickname
            auto r = req.reply(7, 0);
            char16_t name[11] = {};
            uint16_t units[12] = {};
            if (own_mii_name(name)) std::copy(name, name + 10, units);
            else for (size_t i = 0; i < 6; i++) units[i] = uint16_t("Player"[i]);
"""),
         ("namespace hle {\nnamespace {",
          "namespace hle {\nbool own_mii(uint8_t *checksummed);\nbool own_mii_name(char16_t name[11]);\n\nnamespace {"))


def network(edit):
    # home_menu/net.cpp: ac:u from this PC's connection and soc:U over Winsock2, in place of the
    # offline stand-ins (registered after them); and csnd:SND (home_menu/csnd.cpp), the sound
    # channels the system applets play their sounds on
    edit("hle/service.cpp",
         ("void register_program_services();",
          "void register_program_services();\nvoid register_network();\nvoid register_csnd();"),
         ("    register_program_services();\n",
          "    register_program_services();\n    register_network();\n    register_csnd();\n"))


def config(edit):
    # cfg:s reads the blocks with command 0x0401; first-time setup must read as done, or the menu
    # goes to System Settings
    edit("hle/cfg.cpp",
         ("            auto it = blocks.find(id);\n", "            refresh_blocks();\n            auto it = blocks.find(id);\n"),
         ("        case 0x0001: { // GetConfigInfoBlk2", "        case 0x0401: // GetConfigInfoBlk8\n"
          "        case 0x0801: // cfg:i's GetConfigInfoBlk8 (System Settings): or it starts first-time setup\n"
          "        case 0x0001: { // GetConfigInfoBlk2"),
         # SetConfigInfoBlk4(block id, size, buffer) and UpdateConfigNANDSavegame, of cfg:s and cfg:i:
         # written to userdata/home-menu/cfg_blocks.bin, which every program reads when it starts
         ("        case 0x0002: { // SecureInfoGetRegion",
          """        case 0x0402:
        case 0x0802: {
            const uint32_t id = req.arg(0), size = std::min<uint32_t>(req.arg(1), 0x1000), desc = req.arg(2),
                           src = req.arg(3);
            const uint8_t *data = static_cast<const uint8_t *>(mem::ptr(src));
            blocks[id].assign(data, data + size);
            written[id] = blocks[id];
            if (id == 0x00050001) publish_backlight(blocks[id]); // the HOME Menu's brightness settings
            if (id == 0x000A0000) set_username(blocks[id]);
            LOG("cfg: block %08x set (%u bytes)", id, size);
            auto r = req.reply(1, 2);
            r.push(desc);
            r.push(src);
            break;
        }
        case 0x0403: // UpdateConfigNANDSavegame: the settings are written
        case 0x0803:
            save_blocks();
            req.reply(1, 0);
            break;
        case 0x0002: { // SecureInfoGetRegion"""),
         ("        blocks[0x00090002] = bytes_of<uint32_t>({uint32_t(id >> 48)});\n    }\n",
          """        blocks[0x00090002] = bytes_of<uint32_t>({uint32_t(id >> 48)});
        const bool fresh = first_use();
        load_blocks();
        // the HOME Menu opens System Settings' first-time setup while the low halfword is 0. Kept at
        // once: closed halfway, it comes back the next time, as on a console
        if (!has_settings()) { // not built here: the menu would wait for it for ever
            blocks[0x00110000] = {1, 0, 1, 0};
        } else if (setup_asked() || fresh) {
            written[0x00110000] = blocks[0x00110000] = {0, 0, 1, 0};
            save_blocks();
            LOG("cfg: the first-time setup is to be done");
        }
        // for the host: the menu opens System Settings by itself, without its logo (host_main.cpp)
        SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.first_setup",
                               blocks[0x00110000].size() >= 2 && !(blocks[0x00110000][0] | blocks[0x00110000][1]));
        publish_backlight(blocks[0x00050001]);
        own_username();
    }

    // The console's name (block 0x000A0000, what games show and send to others): the one System
    // Settings saved; without one, the console's Mii's nickname, else the Windows user's name
    // (not "Player")
    void own_username() {
        std::vector<uint8_t> &b = blocks[0x000A0000];
        b.resize(0x1C);
        if (std::memcmp(b.data(), utf16("Player", 0x14).data(), 0x14) == 0 || !(b[0] | b[1])) { // the name only (a flag follows it)
            char16_t name[11] = {};
            if (!own_mii_name(name) || !name[0]) {
                const wchar_t *user = _wgetenv(L"USERNAME");
                for (size_t i = 0; user && user[i] && i < 10; i++) name[i] = char16_t(user[i]);
            }
            if (name[0]) {
                std::fill(b.begin(), b.end(), 0);
                for (size_t i = 0; i < 10 && name[i]; i++) b[i * 2] = uint8_t(name[i]), b[i * 2 + 1] = uint8_t(name[i] >> 8);
            }
        }
        set_username(b);
    }

    // block 0x00050001 (power saving, brightness level 1-5): the window is darkened with it
    // (host_main.cpp: dim_window, SDL global properties home.brightness and home.power_saving)
    static void publish_backlight(const std::vector<uint8_t> &b) {
        if (b.size() < 2) return;
        static const float levels[6] = {1.0f, 0.65f, 0.8f, 0.88f, 0.95f, 1.0f};
        const SDL_PropertiesID props = SDL_GetGlobalProperties();
        SDL_SetFloatProperty(props, "home.brightness", levels[std::min<uint8_t>(b[1], 5)]);
        SDL_SetBooleanProperty(props, "home.power_saving", b[0] != 0);
    }

    // What System Settings changed, kept over the defaults: block id, size, bytes (the console's
    // own identity, its unique id, is never taken from here)
    static std::filesystem::path blocks_path() { return platform::state_dir() / "cfg_blocks.bin"; }
    // Another module (an applet over this program: the user agreement's) may have saved some meanwhile
    std::filesystem::file_time_type blocks_time{};
    static std::filesystem::file_time_type saved_time() {
        std::error_code ec;
        const auto t = std::filesystem::last_write_time(blocks_path(), ec);
        return ec ? std::filesystem::file_time_type{} : t;
    }
    void refresh_blocks() {
        if (saved_time() == blocks_time) return;
        load_blocks();
        for (const auto &[id, data] : written) blocks[id] = data;
    }
    void load_blocks() {
        blocks_time = saved_time();
        std::ifstream f(blocks_path(), std::ios::binary);
        uint32_t head[2];
        while (f.read(reinterpret_cast<char *>(head), sizeof head)) {
            if (head[1] > 0x10000) break;
            std::vector<uint8_t> data(head[1]);
            if (!f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()))) break;
            if ((head[0] >> 16) != 0x0009) blocks[head[0]] = std::move(data);
        }
    }
    std::map<uint32_t, std::vector<uint8_t>> written;
    void save_blocks() {
        if (written.empty()) return;
        std::map<uint32_t, std::vector<uint8_t>> all;
        {
            std::ifstream f(blocks_path(), std::ios::binary);
            uint32_t head[2];
            while (f.read(reinterpret_cast<char *>(head), sizeof head) && head[1] <= 0x10000) {
                std::vector<uint8_t> data(head[1]);
                if (!f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size()))) break;
                all[head[0]] = std::move(data);
            }
        }
        for (const auto &[id, data] : written) all[id] = data;
        const std::filesystem::path path = blocks_path(), next = path.string() + ".tmp";
        {
            std::ofstream f(next, std::ios::binary | std::ios::trunc);
            for (const auto &[id, data] : all) {
                const uint32_t head[2] = {id, uint32_t(data.size())};
                f.write(reinterpret_cast<const char *>(head), sizeof head);
                f.write(reinterpret_cast<const char *>(data.data()), std::streamsize(data.size()));
            }
        }
        std::error_code ec;
        std::filesystem::rename(next, path, ec);
        blocks_time = saved_time();
        LOG("cfg: %zu changed blocks written to %s", written.size(), path.string().c_str());
        // settings.ini's language follows the console's (English, French, Spanish)
        if (const auto l = written.find(0x000A0002); l != written.end() && !l->second.empty() &&
            (l->second[0] == 1 || l->second[0] == 2 || l->second[0] == 5))
            set_port_language(l->second[0]);
        if (const auto done = written.find(0x00110000); done != written.end() && done->second.size() >= 2 &&
            (done->second[0] || done->second[1]))
        {
            SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.first_setup", false);
            LOG("cfg: the first-time setup is done");
        }
        written.clear();
    }
    // Nothing was ever kept in this data folder (a new PC), or first_setup=1 in userdata/settings.ini asks
    // for the setup again
    static std::filesystem::path port_settings() {
        const char *base = SDL_GetBasePath();
        return std::filesystem::u8path(base ? base : ".") / "userdata" / "settings.ini";
    }
    static bool has_settings() { // System Settings, as a native program
        const char *base = SDL_GetBasePath();
        std::error_code ec;
        return std::filesystem::exists(std::filesystem::u8path(base ? base : ".") / "titles" / "0004001000021000.dll", ec);
    }
    static bool setup_asked() { // and takes the line away: the block says it from then on
        if (std::getenv("HOME_DATA_DIR")) return false;
        std::ifstream in(port_settings());
        std::string text;
        bool asked = false;
        for (std::string line; std::getline(in, line);)
            if (line.rfind("first_setup=", 0) == 0) asked = asked || line.rfind("first_setup=1", 0) == 0;
            else text += line + "\\n";
        in.close();
        if (asked) std::ofstream(port_settings(), std::ios::trunc) << text;
        return asked;
    }
    static std::vector<uint8_t> factory_settings(uint32_t command) {
        if (command == 0x0820) return bytes_of<float>({4.5f, 0.0f, 0.0f, 0.0f, 70.6f, 301.0f});
        if (command == 0x081B) {
            std::vector<uint8_t> d = bytes_of<uint16_t>({0, 0x3F80, 0, 0x3F80, 0x800, 0x800, 0xD99, 0x267, 0xD99, 0x267, 0, 0, 0, 0});
            return d;
        }
        std::vector<uint8_t> d(0x96, 0); // the codec: full gain, no filters
        d[6] = 0x80, d[7] = 0x3F, d[12] = 0x01, d[13] = 0x77, d[14] = 0xAC, d[15] = 0xC2;
        return d;
    }
    static bool first_use() {
        std::error_code ec;
        return !std::filesystem::exists(blocks_path(), ec) &&
               !std::filesystem::exists(blocks_path().parent_path() / "sysdata", ec);
    }
    static void set_port_language(uint8_t language) {
        if (std::getenv("HOME_DATA_DIR")) return; // a test's copy: the player's settings stay as they are
        const char *base = SDL_GetBasePath();
        const auto path = std::filesystem::u8path(base ? base : ".") / "userdata" / "settings.ini";
        std::ifstream in(path);
        std::string text, line;
        bool found = false;
        while (std::getline(in, line)) {
            if (line.rfind("language=", 0) == 0) line = "language=" + std::to_string(language), found = true;
            text += line + "\\n";
        }
        in.close();
        if (!found) text += "language=" + std::to_string(language) + "\\n";
        std::ofstream(path, std::ios::trunc) << text;
    }
"""),
         ("        blocks[0x000F0004]",
          # the settings panel uses the level as an index (1 to 5)
          "        blocks[0x00050001] = {0, 4};                                  // backlight: no power saving, level 4\n"
          "        blocks[0x00110000] = {1, 0, 1, 0};                            // system setup done\n"
          "        blocks[0x000F0004]"),
         # the EULA version accepted is two bytes (minor, major) and padding: as two halfwords it read
         # as 0.127, and the menu asked for the EULA before StreetPass Mii Plaza
         ("        blocks[0x000D0000] = bytes_of<uint16_t>({0x7F, 0x7F});        // EULA version accepted\n",
          "        blocks[0x000D0000] = {0x7F, 0x7F, 0, 0};                      // EULA version accepted\n"))


    # the language in settings.ini (English, French or Spanish on an American
    # console), Spanish without one
    edit("hle/cfg.cpp",
         ("        default: return ConsoleIdentity{REGION_USA, COUNTRY_USA, LANGUAGE_ENGLISH};",
          "        default: return ConsoleIdentity{REGION_USA, COUNTRY_USA, port_language()};"),
         ("// a European console's country",
          """} // namespace

bool own_mii_name(char16_t name[11]);
std::mutex &username_lock() {
    static std::mutex m;
    return m;
}
char16_t *username_units() {
    static char16_t u[11] = {};
    return u;
}
void set_username(const std::vector<uint8_t> &b) {
    std::lock_guard g(username_lock());
    char16_t *u = username_units();
    std::fill(u, u + 11, char16_t(0));
    for (size_t i = 0; i < 10 && i * 2 + 1 < b.size(); i++) u[i] = char16_t(b[i * 2] | b[i * 2 + 1] << 8);
}
// the console's name, as cfg gives it (download play's node, the room)
bool console_username(char16_t name[11]) {
    std::lock_guard g(username_lock());
    std::copy(username_units(), username_units() + 11, name);
    return name[0] != 0;
}

namespace {

uint8_t port_language() {
    const char *base = SDL_GetBasePath();
    std::ifstream f(std::filesystem::u8path(base ? base : ".") / "userdata" / "settings.ini");
    for (std::string line; std::getline(f, line);)
        if (line.rfind("language=", 0) == 0) {
            int l = std::atoi(line.c_str() + 9);
            if (l == 1 || l == 2 || l == 5 || l == 9) return uint8_t(l);
        }
    return 5;
}

// a European console's country"""),
         ("#include <cstring>\n", "#include <SDL3/SDL.h>\n\n#include <cstdlib>\n#include <cstring>\n"
                                  "#include <filesystem>\n#include <fstream>\n#include <mutex>\n"))


def other_core(edit):
    """A thread created on another core (the system core, 1) runs beside its creator on a 3DS: it
    doesn't take the CPU when svcCreateThread returns, only at the creator's next SVC. FBI's tasks
    (priority 0x19 on core 1, under its main thread's 0x30) ran and ended first: a detached libctru
    thread frees its Thread on exit, and the creator then wrote the handle into freed memory."""
    edit("kernel/svc.cpp",
         ("""        c->r[1] = add_handle(t);
        return RESULT_OK;
    }
    case 0x09: exit_current_thread(lk);""",
          """        c->r[1] = add_handle(t);
        if (int32_t(c->r[4]) >= 1) other_core_created = true;
        return RESULT_OK;
    }
    case 0x09: exit_current_thread(lk);"""),
         ("uint32_t dispatch(Lock &lk, Ctx *c, uint32_t svc, uint32_t addr) {",
          "thread_local bool other_core_created = false;\n\n"
          "uint32_t dispatch(Lock &lk, Ctx *c, uint32_t svc, uint32_t addr) {"),
         ("""    LOG_SVC("svc %02x at %08x -> %08x", imm, addr, r);
    kernel::maybe_preempt(lk);""",
          """    LOG_SVC("svc %02x at %08x -> %08x", imm, addr, r);
    if (kernel::other_core_created) kernel::other_core_created = false;
    else kernel::maybe_preempt(lk);"""))


def file_paths(edit):
    """The host file behind a guest's fs file session: am:net (home_menu/cia_install.cpp) reads the
    .cia that FBI opened and hands over as a handle."""
    edit("hle/fs.cpp",
         ("""void register_fs() { register_service({"fs:USER"}, std::make_shared<FsUser>()); }""",
          """void register_fs() { register_service({"fs:USER"}, std::make_shared<FsUser>()); }

std::filesystem::path file_path(kernel::Handle h) {
    auto s = kernel::get<kernel::Session>(h);
    auto f = s ? std::dynamic_pointer_cast<File>(s->service) : nullptr;
    return f && !f->romfs && !f->in_memory ? f->host_path : fs::path();
}"""))


def no_romfs(edit):
    """A program without a RomFS (homebrew such as 3DS Link): it runs, and opening its RomFS fails as on
    a console (libctru's romfsInit then reports it; before, loading the title stopped everything)."""
    edit("dump.cpp",
         # a built-in application's (00040010...) too: StreetPass Mii Plaza
         ("    if (update_of(u.program_id) != program_id_)\n",
          "    if (update_of(u.program_id) != (program_id_ & ~(uint64_t(0x10) << 32)))\n"),
         ('    if (!game.romfs_size) fatal("dump has no RomFS");',
          '    if (!game.romfs_size) LOG("dump: no RomFS");'))
    edit("hle/fs.cpp",
         ("""            f->romfs = true, f->update = type == 5;
            if (f->update) LOG("fs: the game opened its update's RomFS");""",
          """            if (type == 0 && !dump().romfs_size()) {
                LOG("fs: the program has no RomFS");
                return ERR_FILE_NOT_FOUND;
            }
            f->romfs = true, f->update = type == 5;
            if (f->update) LOG("fs: the game opened its update's RomFS");"""))


def procedural_textures(edit):
    """PICA's procedural texture (unit 3, TEV source 6; home_menu/runtime_files/proctex.h): it read as zero,
    and citro2d (3DS Link) mixes every draw through it, so its system font text was invisible. Its tables
    come through registers 0xAF/0xB0-0xB7; the GPU renderer gets them in rows 25-31 of the LUT texture and
    its registers in two more uniform vectors (pica.frag, compiled again by compile_shaders)."""
    (edit.src / "video" / "proctex.h").write_text(
        (Path(__file__).parent / "runtime_files" / "proctex.h").read_text(encoding="utf-8"), encoding="utf-8")
    edit("video/internal.h",
         ("extern uint32_t fog_lut[128];",
          "extern uint32_t fog_lut[128];\n"
          "extern uint32_t proctex_lut[6][256]; // video/proctex.h: noise, -, RGB map, alpha map, color, color difference\n"
          "extern uint32_t proctex_lut_version;"))
    edit("video/pica.cpp",
         ("uint32_t fog_lut[128];", "uint32_t fog_lut[128];\nuint32_t proctex_lut[6][256];\nuint32_t proctex_lut_version = 0;"),
         ("        } else if (id >= FOG_LUT_DATA && id < FOG_LUT_DATA + 8) {",
          """        } else if (id >= 0xB0 && id < 0xB8) { // procedural texture tables: index 0-7, table 8-11
            uint32_t &at = regs[0xAF];
            uint32_t table = (at >> 8) & 0xF;
            if (table < 6) proctex_lut[table][at & 0xFF] = value, proctex_lut_version++;
            at = (at & ~0xFFu) | ((at + 1) & 0xFF);
        } else if (id >= FOG_LUT_DATA && id < FOG_LUT_DATA + 8) {"""))
    # the software rasterizer
    edit("video/raster.cpp",
         ('#include "internal.h"\n', '#include "internal.h"\n#include "proctex.h"\n'),
         ("    uint32_t fog_lut[128];",
          "    uint32_t fog_lut[128];\n"
          "    std::shared_ptr<const proctex::State> proc; // the procedural texture, when it is on\n"
          "    int proc_coord = 0;"),
         ("const Rgba tex[3]) {", "const Rgba tex[4]) {"),
         ("src[0x3] = tex[0], src[0x4] = tex[1], src[0x5] = tex[2];",
          "src[0x3] = tex[0], src[0x4] = tex[1], src[0x5] = tex[2], src[0x6] = tex[3];"),
         ("    Rgba tex[3] = {};", "    Rgba tex[4] = {};"),
         ("        Rgba all_tex[4] = {tex[0], tex[1], tex[2], {}};",
          "        Rgba all_tex[4] = {tex[0], tex[1], tex[2], tex[3]};"),
         ("    Rgba frag_primary{}, frag_secondary{};\n    if (st.lighting) {",
          """    if (st.proc) {
        const int k = st.proc_coord;
        float u = k == 1 ? attr(6) : k == 2 ? attr(8) : attr(4), v = k == 1 ? attr(7) : k == 2 ? attr(9) : attr(5);
        uint8_t c[4];
        proctex::sample(*st.proc, u, v, c);
        tex[3] = {c[0], c[1], c[2], c[3]};
    }
    Rgba frag_primary{}, frag_secondary{};
    if (st.lighting) {"""),
         ("    if (cur.fog) std::memcpy(cur.fog_lut, fog_lut, sizeof cur.fog_lut);",
          """    if (cur.fog) std::memcpy(cur.fog_lut, fog_lut, sizeof cur.fog_lut);
    cur.proc = nullptr;
    if ((regs[TEX_CONFIG] >> 10) & 1) {
        static std::shared_ptr<const proctex::State> last;
        static uint32_t last_version = ~0u, last_regs[6];
        if (!last || last_version != proctex_lut_version || std::memcmp(last_regs, &regs[proctex::REG0], sizeof last_regs)) {
            auto s = std::make_shared<proctex::State>();
            std::memcpy(s->reg, &regs[proctex::REG0], sizeof s->reg);
            std::memcpy(s->lut, proctex_lut, sizeof s->lut);
            last = s, last_version = proctex_lut_version;
            std::memcpy(last_regs, &regs[proctex::REG0], sizeof last_regs);
        }
        cur.proc = last;
        cur.proc_coord = int((regs[TEX_CONFIG] >> 8) & 3);
    }"""))
    # the GPU renderer: tables in the LUT texture (rows 25-27 the 128-entry maps and noise, 28-29 colors
    # RG/BA, 30-31 their differences), registers as uniforms
    edit("video/gpu/gpu.cpp",
         ("    float light[56][4];\n};\nstatic_assert(sizeof(FragUniforms) == 1600,",
          "    float light[56][4];\n"
          "    int32_t proctex[4];       // 0xA8, 0xAC, 0xAD, (on | coordinates << 1)\n"
          "    int32_t proctex_noise[4]; // 0xA9, 0xAA, 0xAB\n"
          "};\nstatic_assert(sizeof(FragUniforms) == 1632,"),
         ("std::vector<float> lut_pixels(256 * 25 * 2);", "std::vector<float> lut_pixels(256 * 32 * 2);"),
         ("uint32_t lut_version_done = ~0u, fog_done[128];",
          "uint32_t lut_version_done = ~0u, fog_done[128], proctex_done = ~0u;"),
         ("void update_luts(bool lighting, bool fog) {\n"
          "    bool lights_changed = lighting && lut_version_done != lighting_lut_version;\n"
          "    bool fog_changed = fog && std::memcmp(fog_done, fog_lut, sizeof fog_done) != 0;\n"
          "    if (!lights_changed && !fog_changed) return;",
          "void update_luts(bool lighting, bool fog, bool proc) {\n"
          "    bool lights_changed = lighting && lut_version_done != lighting_lut_version;\n"
          "    bool fog_changed = fog && std::memcmp(fog_done, fog_lut, sizeof fog_done) != 0;\n"
          "    bool proc_changed = proc && proctex_done != proctex_lut_version;\n"
          "    if (!lights_changed && !fog_changed && !proc_changed) return;"),
         ("    lut_version_done = lighting_lut_version;\n    std::memcpy(fog_done, fog_lut, sizeof fog_done);",
          """    for (int t = 0; t < 3; t++) // RGB map, alpha map, noise
        for (int i = 0; i < 128; i++) {
            uint32_t e = proctex_lut[t == 0 ? 2 : t == 1 ? 3 : 0][i];
            lut_pixels[((25 + t) * 256 + i) * 2] = float(e & 0xFFF) / 4095.0f;
            lut_pixels[((25 + t) * 256 + i) * 2 + 1] = float(int32_t(e << 8) >> 20) / 4095.0f;
        }
    for (int i = 0; i < 256; i++)
        for (int k = 0; k < 4; k++) {
            uint32_t c = proctex_lut[4][i], dd = proctex_lut[5][i];
            lut_pixels[((28 + k / 2) * 256 + i) * 2 + k % 2] = float((c >> (8 * k)) & 0xFF);
            lut_pixels[((30 + k / 2) * 256 + i) * 2 + k % 2] = float(int8_t(dd >> (8 * k)));
        }
    lut_version_done = lighting_lut_version;
    proctex_done = proctex_lut_version;
    std::memcpy(fog_done, fog_lut, sizeof fog_done);"""),
         ("SDL_GPUTextureTransferInfo src{tb, uint32_t(lut_at), 256, 25};",
          "SDL_GPUTextureTransferInfo src{tb, uint32_t(lut_at), 256, 32};"),
         ("dst.texture = lut_tex, dst.w = 256, dst.h = 25, dst.d = 1;",
          "dst.texture = lut_tex, dst.w = 256, dst.h = 32, dst.d = 1;"),
         ("lut_tex = make_texture(256, 25, SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT,",
          "lut_tex = make_texture(256, 32, SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT,"),
         ("    if (lighting) fill_lighting(u);\n    update_luts(lighting, fog);",
          """    if (lighting) fill_lighting(u);
    bool proc = ((regs[TEX_CONFIG] >> 10) & 1) && (used[6] || lighting_reads_tex);
    if (proc) {
        u.proctex[0] = int32_t(regs[0xA8]), u.proctex[1] = int32_t(regs[0xAC]), u.proctex[2] = int32_t(regs[0xAD]);
        u.proctex[3] = 1 | int32_t((regs[TEX_CONFIG] >> 8) & 3) << 1;
        u.proctex_noise[0] = int32_t(regs[0xA9]), u.proctex_noise[1] = int32_t(regs[0xAA]);
        u.proctex_noise[2] = int32_t(regs[0xAB]);
    }
    update_luts(lighting, fog, proc);"""))
    edit("video/gpu/shaders/pica.frag",
         ("layout(set = 2, binding = 3) uniform sampler2D luts; // 256 x 25, RG = value, difference to next;\n"
          "                                                     // rows 0-23 lighting, row 24 fog",
          "layout(set = 2, binding = 3) uniform sampler2D luts; // 256 x 32, RG = value, difference to next;\n"
          "                                                     // rows 0-23 lighting, row 24 fog, 25-27 procedural\n"
          "                                                     // texture RGB map, alpha map, noise; 28-29 its\n"
          "                                                     // colors (RG, BA, 0-255), 30-31 their differences"),
         ("                        // position (w: directional), spot direction (w: two-sided), (bias, scale, number, geometric factor bits)\n};",
          "                        // position (w: directional), spot direction (w: two-sided), (bias, scale, number, geometric factor bits)\n"
          "    ivec4 proctex;       // procedural texture: registers 0xA8, 0xAC, 0xAD; w: bit 0 on, bits 1-2 coordinates\n"
          "    ivec4 proctex_noise; // 0xA9, 0xAA, 0xAB\n};"),
         ("// ---- TEV ----\n",
          r"""// ---- procedural texture (as video/proctex.h) ----

float pt_lookup(int row, float coord) {
    int i = clamp(int(coord * 128.0), 0, 127);
    vec2 e = texelFetch(luts, ivec2(i, row), 0).rg;
    return e.x + (coord * 128.0 - float(i)) * e.y;
}

float pt_f16(int v) {
    v &= 0xFFFF;
    if ((v & 0x7FFF) == 0) return 0.0;
    float f = (1.0 + float(v & 0x3FF) / 1024.0) * exp2(float(((v >> 10) & 0x1F) - 15));
    return (v & 0x8000) != 0 ? -f : f;
}

uint pt_rand1(uint v) {
    const uint t[16] = uint[16](0u, 4u, 10u, 8u, 4u, 9u, 7u, 12u, 5u, 15u, 13u, 14u, 11u, 15u, 2u, 11u);
    return (((v % 9u) + 2u) * 3u & 15u) ^ t[(v / 9u) & 15u];
}

float pt_rand2(uint x, uint y) {
    const uint t[16] = uint[16](10u, 2u, 15u, 8u, 0u, 7u, 4u, 5u, 5u, 13u, 2u, 6u, 13u, 9u, 3u, 14u);
    uint u2 = pt_rand1(x), v2 = pt_rand1(y);
    v2 += (u2 & 3u) == 1u ? 4u : 0u;
    v2 ^= (u2 & 1u) * 6u;
    v2 += 10u + u2;
    v2 &= 15u;
    v2 ^= t[u2];
    return -1.0 + float(v2) * 2.0 / 15.0;
}

float pt_noise(float u, float v) {
    float fu = pt_f16(proctex_noise.z), fv = pt_f16(proctex_noise.z >> 16);
    float pu = float((proctex_noise.x >> 16) & 0xFFFF) / 4096.0, pv = float((proctex_noise.y >> 16) & 0xFFFF) / 4096.0;
    float x = 9.0 * fu * abs(u + pu), y = 9.0 * fv * abs(v + pv);
    uint xi = uint(x), yi = uint(y);
    float xf = fract(x), yf = fract(y);
    float g0 = pt_rand2(xi, yi) * (xf + yf), g1 = pt_rand2(xi + 1u, yi) * (xf + yf - 1.0);
    float g2 = pt_rand2(xi, yi + 1u) * (xf + yf - 1.0), g3 = pt_rand2(xi + 1u, yi + 1u) * (xf + yf - 2.0);
    float xn = pt_lookup(27, xf), yn = pt_lookup(27, yf);
    return mix(mix(g0, g1, xn), mix(g2, g3, xn), yn);
}

float pt_shift(float v, int mode, int clamp_mode) {
    float offset = clamp_mode == 3 ? 1.0 : 0.5;
    if (mode == 1) return offset * float((int(v) / 2) % 2);
    if (mode == 2) return offset * float(((int(v) + 1) / 2) % 2);
    return 0.0;
}

float pt_clamp(float c, int mode) {
    if (mode == 0) return c > 1.0 ? 0.0 : c;
    if (mode == 1) return min(c, 1.0);
    if (mode == 2) return mod(c, 1.0);
    if (mode == 3) { int i = int(c); float f = c - float(i); return i % 2 == 0 ? f : 1.0 - f; }
    if (mode == 4) return c <= 0.5 ? 0.0 : 1.0;
    return c;
}

float pt_combine(float u, float v, int f, int row) {
    float x = u;
    if (f == 1) x = u * u;
    else if (f == 2) x = v;
    else if (f == 3) x = v * v;
    else if (f == 4) x = (u + v) * 0.5;
    else if (f == 5) x = (u * u + v * v) * 0.5;
    else if (f == 6) x = min(sqrt(u * u + v * v), 1.0);
    else if (f == 7) x = min(u, v);
    else if (f == 8) x = max(u, v);
    else if (f == 9) x = min(((u + v) * 0.5 + sqrt(u * u + v * v)) * 0.5, 1.0);
    return pt_lookup(row, x);
}

ivec4 proctex_sample(vec2 uv) {
    int r0 = proctex.x;
    int uc = r0 & 7, vc = (r0 >> 3) & 7;
    float u = abs(uv.x), v = abs(uv.y);
    float us = pt_shift(v, (r0 >> 16) & 3, uc), vs = pt_shift(u, (r0 >> 18) & 3, vc);
    if (((r0 >> 15) & 1) != 0) {
        float n = pt_noise(u, v);
        u = abs(u + n * float((proctex_noise.x << 16) >> 16) / 4095.0);
        v = abs(v + n * float((proctex_noise.y << 16) >> 16) / 4095.0);
    }
    u = pt_clamp(u + us, uc);
    v = pt_clamp(v + vs, vc);
    float coord = clamp(pt_combine(u, v, (r0 >> 6) & 15, 25), 0.0, 1.0);
    int pt_filter = proctex.y & 7, width = (proctex.y >> 11) & 255, offset = proctex.z & 255;
    float index = float(offset) + coord * float(max(width - 1, 0));
    bool linear = pt_filter == 1 || pt_filter == 3 || pt_filter == 5;
    int i = clamp(linear ? int(index) : int(round(index)), 0, 255);
    float frac = linear ? index - floor(index) : 0.0;
    vec4 c = vec4(texelFetch(luts, ivec2(i, 28), 0).rg, texelFetch(luts, ivec2(i, 29), 0).rg);
    vec4 d = vec4(texelFetch(luts, ivec2(i, 30), 0).rg, texelFetch(luts, ivec2(i, 31), 0).rg);
    ivec4 o = ivec4(clamp(c + frac * d, 0.0, 255.0) + 0.5);
    if (((r0 >> 14) & 1) != 0) o.a = int(clamp(pt_combine(u, v, (r0 >> 10) & 15, 26), 0.0, 1.0) * 255.0 + 0.5);
    return o;
}

// ---- TEV ----
"""),
         ("    tex[3] = ivec4(0);",
          """    tex[3] = ivec4(0);
    if ((proctex.w & 1) != 0) {
        int k = (proctex.w >> 1) & 3;
        tex[3] = proctex_sample(k == 1 ? v_tc01.zw : k == 2 ? v_tc2w.xy : v_tc01.xy);
    }"""),
         ("""            ivec4 cv = cs == 0 ? primary : cs == 1 ? frag_primary : cs == 2 ? frag_secondary : cs == 3 ? tex[0]
                     : cs == 4 ? tex[1] : cs == 5 ? tex[2] : cs == 13 ? buf""",
          """            ivec4 cv = cs == 0 ? primary : cs == 1 ? frag_primary : cs == 2 ? frag_secondary : cs == 3 ? tex[0]
                     : cs == 4 ? tex[1] : cs == 5 ? tex[2] : cs == 6 ? tex[3] : cs == 13 ? buf"""),
         ("""            ivec4 av = as == 0 ? primary : as == 1 ? frag_primary : as == 2 ? frag_secondary : as == 3 ? tex[0]
                     : as == 4 ? tex[1] : as == 5 ? tex[2] : as == 13 ? buf""",
          """            ivec4 av = as == 0 ? primary : as == 1 ? frag_primary : as == 2 ? frag_secondary : as == 3 ? tex[0]
                     : as == 4 ? tex[1] : as == 5 ? tex[2] : as == 6 ? tex[3] : as == 13 ? buf"""))


def voice_reset(edit):
    """Resetting a DSP voice stops it and empties its queue; its volumes, rate, interpolation, filters and ADPCM
    coefficients stay. nn::snd stops a voice with a reset and later starts it again sending only the buffer:
    the Virtual Console does so with the state it saved on closing, and the game was left at volume 0."""
    edit("audio/dsp_hle.cpp",
         ("        if (dirty & D_RESET) *this = Voice{};\n",
          """        if (dirty & D_RESET) {
            Voice stopped;
            stopped.sync_count = sync_count, stopped.rate = rate, stopped.interp = interp;
            stopped.gain = stopped.ramp_start = gain;
            stopped.filters = filters;
            stopped.filters.s_y1 = stopped.filters.b_x1 = stopped.filters.b_x2 = stopped.filters.b_y1 = stopped.filters.b_y2 = {};
            std::copy(std::begin(coeffs), std::end(coeffs), stopped.coeffs);
            stopped.format = format, stopped.stereo = stereo;
            *this = std::move(stopped);
        }
"""))


def surround_sound(edit):
    """The output format 2 of the DSP (surround): its firmware mixes the four channels through filters, which
    SurroundFilter.exe (home_menu/ds/surround_filter.cpp) measured with the user's own firmware into
    dsp-surround.bin. They depend on three settings (DspConfiguration +26 headphones, +28 depth, signed 1.15,
    +30 speaker position, 0 or 1), and the left and the right are the same mirrored. Without the file, stereo."""
    edit("audio/dsp_hle.cpp",
         ("#include <algorithm>\n", "#include <SDL3/SDL_filesystem.h>\n#include <algorithm>\n"),
         ("#include <cstring>\n", "#include <cstring>\n#include <fstream>\n#include <string>\n"),
         ("        if (dirty & (1u << 26)) output_format = r.u16(DSP_CONFIG + 22);\n",
          """        if (dirty & (1u << 26)) output_format = r.u16(DSP_CONFIG + 22);
        if (dirty & (1u << 28)) headphones = r.u16(DSP_CONFIG + 26) != 0;
        if (dirty & (1u << 29)) surround_depth = float(int16_t(r.u16(DSP_CONFIG + 28))) / 32768.0f;
        if (dirty & (1u << 30)) surround_position = r.u16(DSP_CONFIG + 30) == 1;
"""),
         ("    uint16_t output_format = 1;\n",
          """    uint16_t output_format = 1;
    bool headphones = false, surround_position = false;
    float surround_depth = 0;
"""),
         ("Voice voices[SOURCES];\n",
          """// surround sound (home_menu/prepare_runtime.py, surround_sound)
struct Surround {
    enum { TAPS = 256, SETS = 6 };
    std::vector<float> filters; // [set][front, rear][same side, other side][taps]
    std::vector<float> mixed;   // for the settings in use, each filter backwards
    std::array<std::array<float, TAPS + SAMPLES_PER_FRAME>, 4> past{};
    float depth = -2;
    int set = -1;
    bool looked = false;

    bool ready() {
        if (looked) return !filters.empty();
        looked = true;
        const char *base = SDL_GetBasePath();
        std::ifstream f(std::string(base ? base : "") + "dsp-surround.bin", std::ios::binary);
        char magic[4] = {};
        uint32_t taps = 0;
        f.read(magic, 4).read(reinterpret_cast<char *>(&taps), 4);
        std::vector<float> all(SETS * 4 * TAPS);
        if (f && !std::memcmp(magic, "SUR1", 4) && taps == TAPS && f.read(reinterpret_cast<char *>(all.data()), std::streamsize(all.size() * sizeof(float))))
            filters = std::move(all);
        LOG("dsp: surround sound%s", filters.empty() ? ": no dsp-surround.bin, played as stereo" : "");
        return !filters.empty();
    }
    void silence() { for (auto &channel : past) channel.fill(0); }

    void choose(bool headphones, bool position, float wanted) {
        const int now = headphones ? 4 + position : position * 2;
        if (headphones) wanted = 0;
        if (now == set && wanted == depth) return;
        set = now, depth = wanted;
        mixed.resize(4 * TAPS);
        for (int f = 0; f < 4; f++)
            for (int t = 0; t < TAPS; t++) {
                const size_t at = size_t(f * TAPS + t), whole = size_t(4 * TAPS);
                mixed[size_t(f * TAPS + TAPS - 1 - t)] = filters[size_t(set) * whole + at] + (headphones ? 0 : depth * filters[size_t(set + 1) * whole + at]);
            }
    }

    // four channels in (front left and right, rear left and right), two out
    void play(const std::array<std::array<float, SAMPLES_PER_FRAME>, 4> &in, std::array<std::array<float, SAMPLES_PER_FRAME>, 2> &out) {
        for (int c = 0; c < 4; c++) {
            std::copy(past[c].end() - TAPS, past[c].end(), past[c].begin());
            std::copy(in[c].begin(), in[c].end(), past[c].begin() + TAPS);
        }
        for (int side = 0; side < 2; side++)
            for (int s = 0; s < SAMPLES_PER_FRAME; s++) {
                float sum = 0;
                for (int c = 0; c < 4; c++) {
                    const float *filter = &mixed[size_t(((c >> 1) * 2 + ((c & 1) != side)) * TAPS)], *x = &past[c][size_t(s + 1)];
                    float lanes[8] = {};
                    for (int t = 0; t < TAPS; t += 8)
                        for (int k = 0; k < 8; k++) lanes[k] += filter[t + k] * x[t + k];
                    for (float lane : lanes) sum += lane;
                }
                out[side][s] = sum;
            }
    }
};

Voice voices[SOURCES];
Surround surround;
"""),
         ("    mixer = Mixer{};\n", "    mixer = Mixer{};\n    surround.silence();\n"),
         ("    int16_t out[SAMPLES_PER_FRAME * 2] = {};\n    for (int m = 0; m < 3; m++) {\n",
          """    int16_t out[SAMPLES_PER_FRAME * 2] = {};
    const bool in_surround = mixer.output_format == 2 && surround.ready();
    if (in_surround) {
        std::array<std::array<float, SAMPLES_PER_FRAME>, 4> in{};
        std::array<std::array<float, SAMPLES_PER_FRAME>, 2> heard;
        for (int m = 0; m < 3; m++)
            for (int s = 0; s < SAMPLES_PER_FRAME; s++)
                for (int c = 0; c < 4; c++) in[c][s] += mixer.volume[m] * float(mixer.buffers[m][s][c]);
        surround.choose(mixer.headphones, mixer.surround_position, mixer.surround_depth);
        surround.play(in, heard);
        for (int s = 0; s < SAMPLES_PER_FRAME; s++)
            for (int side = 0; side < 2; side++) out[s * 2 + side] = int16_t(std::clamp(heard[side][s], -32768.0f, 32767.0f));
    } else if (surround.set >= 0) {
        surround.silence(), surround.set = -1;
    }
    for (int m = 0; m < 3 && !in_surround; m++) {
"""))


def compile_shaders(src):
    """pica.frag to SPIR-V again (and its -DWDEPTH variant) in video/gpu/shaders.inc: procedural_textures
    changes it. Only the fragment shaders: the vertex shaders glslang compiles draw nothing (the menu stayed
    black), so upstream's are kept. glslang from build/p/glslang (the Khronos release, downloaded once)."""
    import re, subprocess, tempfile, urllib.request, zipfile
    root = Path(__file__).resolve().parent.parent
    tool = root / "build" / "p" / "glslang" / "bin" / "glslang.exe"
    if not tool.exists():
        url = "https://github.com/KhronosGroup/glslang/releases/download/16.7.0/glslang-16.7.0-windows-x86_64-release.zip"
        archive = root / "build" / "p" / "downloads" / "glslang-16.7.0-windows-x86_64-release.zip"
        archive.parent.mkdir(parents=True, exist_ok=True)
        urllib.request.urlretrieve(url, archive)
        zipfile.ZipFile(archive).extractall(root / "build" / "p" / "glslang")
    shaders = src / "video" / "gpu" / "shaders"
    inc = src / "video" / "gpu" / "shaders.inc"
    text = inc.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        ours = {"shadow_seed_frag": "shadow_seed.frag", "gas_pack_frag": "gas_halves.frag", "gas_unpack_frag": "gas_halves.frag"}
        text += "".join(f"\nstatic const unsigned char SPIRV_{name}[] = {{}};\n" for name in ours) # pica_effects.py, pica_gas.py
        for name, defines in (("pica_frag", []), ("pica_wdepth_frag", ["-DWDEPTH"]), ("shadow_seed_frag", []),
                              ("gas_pack_frag", ["-DPACK"]), ("gas_unpack_frag", [])):
            spv = Path(tmp) / (name + ".spv")
            subprocess.run([str(tool), "-V", "--target-env", "vulkan1.0", *defines, "-o", str(spv), 
                            str(shaders / ours.get(name, "pica.frag"))],
                           check=True, stdout=subprocess.DEVNULL)
            data = spv.read_bytes()
            body = "\n".join("    " + "".join(f"0x{b:02x}," for b in data[k:k + 16]) for k in range(0, len(data), 16))
            pattern = re.compile(r"(static const unsigned char SPIRV_" + name + r"\[\] = \{).*?(\};)", re.S)
            assert len(pattern.findall(text)) == 1, name
            text = pattern.sub(lambda m: m.group(1) + "\n" + body + "\n" + m.group(2), text)
    inc.write_text(text, encoding="utf-8")


def parallel_vertices(edit):
    """Vertex shading spread over the CPU's cores for draws of 32 vertices or more (upstream: 512).
    NSMB2 makes ~80 small draws a frame (~75 vertices, ~100 shader instructions each): one thread
    shaded them all. The pool's threads (at most 4) now spin for a moment (0.15 ms) after each job before going to
    sleep, so the next draw of the burst finds them awake, and take chunks of 8 vertices from a shared
    counter instead of a fixed slice."""
    edit("video/pica.cpp",
         ("""    void run(size_t count, const std::function<void(size_t, size_t)> &fn) {
        if (lanes == 1 || count < 64) return fn(0, count);
        {
            std::lock_guard lk(lock);
            job = &fn, job_count = count, pending = lanes - 1, generation++;
        }
        wake.notify_all();
        slice(0, fn, count);
        std::unique_lock lk(lock);
        done.wait(lk, [&] { return pending == 0; });
    }""",
          """    void run(size_t count, const std::function<void(size_t, size_t)> &fn) {
        if (lanes == 1 || count < 16) return fn(0, count);
        job = &fn, job_count = count;
        next.store(0, std::memory_order_relaxed);
        pending.store(lanes - 1, std::memory_order_relaxed);
        generation.fetch_add(1, std::memory_order_release);
        if (sleepers.load(std::memory_order_acquire)) {
            std::lock_guard lk(lock);
            wake.notify_all();
        }
        chunks(fn, count);
        for (int spin = 0; pending.load(std::memory_order_acquire); spin++)
            if (spin > 4096) std::this_thread::yield();
    }"""),
         ("""            std::lock_guard lk(lock);
            stopping = true;
        }
        wake.notify_all();""",
          """            std::lock_guard lk(lock);
            stopping = true;
            generation.fetch_add(1, std::memory_order_release);
        }
        wake.notify_all();"""),
         ("""    std::vector<std::thread> threads;
    bool stopping = false;
    int lanes = 1, pending = 0;
    uint64_t generation = 0;
    size_t job_count = 0;""",
          """    std::vector<std::thread> threads;
    std::atomic<bool> stopping{false};
    int lanes = 1;
    std::atomic<int> pending{0}, sleepers{0};
    std::atomic<uint64_t> generation{0};
    std::atomic<size_t> next{0};
    size_t job_count = 0;"""),
         ("""    void slice(int lane, const std::function<void(size_t, size_t)> &fn, size_t count) {
        size_t per = (count + size_t(lanes) - 1) / size_t(lanes);
        size_t begin = std::min(count, per * size_t(lane)), end = std::min(count, begin + per);
        if (begin < end) fn(begin, end);
    }
    void loop(int lane) {
        uint64_t seen = 0;
        for (;;) {
            const std::function<void(size_t, size_t)> *fn;
            size_t count;
            {
                std::unique_lock lk(lock);
                wake.wait(lk, [&] { return stopping || generation != seen; });
                if (stopping) return;
                seen = generation, fn = job, count = job_count;
            }
            slice(lane, *fn, count);
            std::lock_guard lk(lock);
            if (--pending == 0) done.notify_one();
        }
    }""",
          """    void chunks(const std::function<void(size_t, size_t)> &fn, size_t count) {
        for (;;) {
            size_t begin = next.fetch_add(8, std::memory_order_relaxed);
            if (begin >= count) return;
            fn(begin, std::min(count, begin + 8));
        }
    }
    void loop(int) {
        uint64_t seen = 0;
        for (;;) {
            // spin for a while: the draws of a frame come in a burst
            static const int spin_us = std::getenv("HOME_VERTEX_SPIN_US") ? std::atoi(std::getenv("HOME_VERTEX_SPIN_US")) : 150;
            auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(spin_us);
            int spin = 0;
            while (generation.load(std::memory_order_acquire) == seen) {
                if (++spin % 256 == 0 && std::chrono::steady_clock::now() > until) {
                    std::unique_lock lk(lock);
                    sleepers.fetch_add(1, std::memory_order_acq_rel);
                    wake.wait(lk, [&] { return generation.load(std::memory_order_acquire) != seen; });
                    sleepers.fetch_sub(1, std::memory_order_acq_rel);
                    break;
                }
                _mm_pause();
            }
            if (stopping.load(std::memory_order_acquire)) return;
            seen = generation.load(std::memory_order_acquire);
            chunks(*job, job_count);
            pending.fetch_sub(1, std::memory_order_acq_rel);
        }
    }"""),
         ("    if (n >= 512) {\n", "    if (n >= 32) {\n"),
         ("        lanes = int(std::clamp(hw ? hw : 1u, 1u, 8u));", "        lanes = int(std::clamp(hw ? hw : 1u, 1u, 4u));"),
         ("#include <cstring>\n", "#include <cstring>\n#include <atomic>\n#include <chrono>\n#include <immintrin.h>\n"))


def exclusive_monitor(edit):
    """The other half of exclusive_monitor in prepare_recomp.py: ldrex and strex for the recompiled
    code (a per-thread monitor: the address and the value read), and GSP's interrupt queue written
    with an atomic compare-and-swap on its header word, so a guest strex in between fails instead of
    dropping the interrupt (the HOME Menu sometimes stopped drawing after the first touch, every guest
    thread waiting and none ready: a lost P3D or PDC). Code recompiled before (no recomp_ldrex calls)
    keeps working as it did."""
    monitor_header(edit)
    edit("hle/gsp.cpp",
         ("""            uint8_t *q = shm(t * 0x40);
            uint8_t index = q[0], count = q[1];
            if (count >= 0x34) {
                q[2] = 1; // missed: the thread still hears of it below
                static bool told = false;
                if (!told) told = true, LOG("gsp: thread %u's interrupt queue is full", t);
            } else {
                q[0xC + (index + count) % 0x34] = irq;
                q[1] = uint8_t(count + 1);
            }""",
          """            uint8_t *q = shm(t * 0x40);
            // the header (index, count, missed) in one atomic step: the guest takes entries off with
            // ldrex/strex on the same word (exclusive_monitor)
            uint32_t *header = reinterpret_cast<uint32_t *>(q);
            uint32_t old = __atomic_load_n(header, __ATOMIC_SEQ_CST), now;
            do {
                const uint8_t index = uint8_t(old), count = uint8_t(old >> 8);
                if (count >= 0x34) {
                    now = old | 0x10000u; // missed: the thread still hears of it below
                } else {
                    q[0xC + (index + count) % 0x34] = irq;
                    now = (old & ~0xFF00u) | uint32_t(count + 1) << 8;
                }
            } while (!__atomic_compare_exchange_n(header, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
            if (uint8_t(old >> 8) >= 0x34) {
                static bool told = false;
                if (!told) told = true, LOG("gsp: thread %u's interrupt queue is full", t);
            }"""))


def lcd_readback_hook(edit):
    """GSP tells home_menu/lcd_readback.cpp which buffer each LCD shows: in the HOME Menu its pages are
    filled with the shown picture when the CPU reads them (Save/Load layout's "current layout")."""
    edit("hle/gsp.cpp",
         ("        lcd[screen] = {info[1], info[3], info[4]};\n",
          "        lcd[screen] = {info[1], info[3], info[4]};\n"
          "        lcd_readback::shown(screen, info[1], info[3], info[4]);\n"),
         ("namespace hle {\n",
          "namespace lcd_readback {\n"
          "void shown(uint32_t screen, uint32_t addr, uint32_t stride, uint32_t format); // home_menu/lcd_readback.cpp\n"
          "}\n\nnamespace hle {\n"))


def cropped_columns(edit):
    """A picture drawn wider than what goes to the LCD (Majora's Mask 3D: 512 columns at twice the width, of which
    the transfer takes 480): all of it was shown, squeezed, with a black band of 16 lines along the top."""
    edit("video/gpu/gpu.cpp", ("    // the LCDs take linear RGB output; other transfers (into textures) go through guest memory\n",
         """    if (src && !rows && !cols && !src->margin && !src->tall && (flags >> 24 & 3) && out_w < in_w && src->width == in_w)
        cols = out_w, rows = src->height;
    // the LCDs take linear RGB output; other transfers (into textures) go through guest memory
"""))


def lcd_copies(edit):
    """A program that copies the picture on an LCD to its other buffer and then shows that one (the
    Camera applet as it closes: the last thing on the screens while the HOME Menu starts). The
    pictures of the LCDs are on the GPU and that memory is zeros, so the copy was black: whenever
    the copy was the one left on the screen, the way back to the menu went through a black window."""
    edit("video/gpu/gpu.h",
         ("uint64_t lcd_picture(uint32_t addr);\n",
          "uint64_t lcd_picture(uint32_t addr);\n"
          "// `size` bytes copied from an LCD buffer to another, after invalidate(out): its picture goes along\n"
          "void copy_lcd(uint32_t in, uint32_t out, uint32_t size);\n"))
    edit("video/gpu/gpu.cpp",
         ("uint64_t lcd_picture(uint32_t addr) {\n", """void copy_lcd(uint32_t in, uint32_t out, uint32_t size) {
    if (!ok || in == out) return;
    SDL_LockMutex(lcd_lock);
    const auto from = lcd.find(in);
    // the whole screen, in the smallest format (16 bits): 400 or 320 columns
    if (from != lcd.end() && from->second.latest >= 0 &&
        size >= (from->second.w * 2 > from->second.h * 3 ? 400u : 320u) * 240 * 2) {
        const LcdFrames &a = from->second;
        LcdFrames &b = lcd[out];
        if (b.w != a.w || b.h != a.h) {
            for (auto *t : b.tex)
                if (t) SDL_ReleaseGPUTexture(dev, t);
            for (auto *&t : b.tex)
                t = make_texture(uint32_t(a.w), uint32_t(a.h), SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                 SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
            b.w = a.w, b.h = a.h, b.next = 0, b.latest = -1;
        }
        SDL_GPUCommandBuffer *cmd = b.tex[b.next] ? SDL_AcquireGPUCommandBuffer(dev) : nullptr;
        if (cmd) {
            SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
            SDL_GPUTextureLocation source{}, target{};
            source.texture = a.tex[a.latest], target.texture = b.tex[b.next];
            SDL_CopyGPUTextureToTexture(copy, &source, &target, uint32_t(a.w), uint32_t(a.h), 1, false);
            SDL_EndGPUCopyPass(copy);
            SDL_SubmitGPUCommandBuffer(cmd);
            b.latest = b.next, b.next = (b.next + 1) % 3;
            b.line = a.line, b.lines = a.lines, b.first = a.first;
            b.picture = a.picture; // the same one: not a new picture
        }
    }
    SDL_UnlockMutex(lcd_lock);
}

uint64_t lcd_picture(uint32_t addr) {
"""))
    edit("video/transfer.cpp",
         ("    uint32_t ipos = 0, opos = 0;\n    while (size) {\n",
          "    if (!in_gap && !out_gap) gpu::copy_lcd(in, out, size);\n"
          "    uint32_t ipos = 0, opos = 0;\n    while (size) {\n"))
    edit("hle/gsp.cpp",
         ("            pica::gpu::invalidate(c[2], c[3]);\n",
          "            pica::gpu::invalidate(c[2], c[3]);\n            pica::gpu::copy_lcd(c[1], c[2], c[3]);\n"))


def black_screens(edit):
    """The frontend's screen textures start opaque black. They were made without contents, so until a
    program showed its first frame on a screen the window showed whatever the GPU memory held: Mario
    Kart 7 shows only its top screen during its logo (~2.5 s), and its touch screen showed garbage
    left by the HOME Menu's textures."""
    edit("frontend/sdl.cpp",
         ("""        if (!textures[i]) fatal("cannot create screen texture: %s", SDL_GetError());
        SDL_SetTextureScaleMode(textures[i], scale_mode());
    }
""",
          """        if (!textures[i]) fatal("cannot create screen texture: %s", SDL_GetError());
        SDL_SetTextureScaleMode(textures[i], scale_mode());
        std::vector<uint32_t> black(size_t(WIDTHS[i]) * SCREEN_HEIGHT, 0xFF000000u);
        SDL_UpdateTexture(textures[i], nullptr, black.data(), WIDTHS[i] * 4);
    }
"""))


def one_eye(edit):
    """Only the left eye of the top screen is shown (the window has no 3D), but programs that put the
    top LCD in 3D mode (framebuffer format bit 0x20) draw both: the HOME Menu does it whatever the
    slider says, so half of its GPU work was a picture nobody saw. Both eyes are drawn into the same
    buffer, one after the other: draw, display transfer to the left LCD, clear, draw, display transfer
    to the right LCD. GSP tells PICA where each eye's LCD is (lcd_shown); when a frame copied buffer S
    to the left LCD and then S to the right one, from the next frame on the draws into S after its copy
    to the left LCD are skipped until the next copy from S (the right LCD then gets the left picture).
    Learned from the order of the copies, so a program that draws its eyes otherwise is not touched.
    HOME_BOTH_EYES=1 draws both, as before."""
    edit("video/pica.h",
         ("void display_transfer(uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags);\n",
          "void display_transfer(uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags);\n"
          "// the top LCD's eyes, from GSP; true: a draw into this colour buffer is the right eye, not shown\n"
          "void lcd_shown(uint32_t screen, uint32_t left, uint32_t right, uint32_t format);\n"
          "bool skip_right_eye_draw(uint32_t color_addr);\n"))
    edit("video/transfer.cpp",
         ("void display_transfer(uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags) {\n"
          "    LOG_GPU(\"display transfer %08x %ux%u -> %08x %ux%u flags %08x\", in, in_dims & 0xFFFF, in_dims >> 16, out,\n"
          "            out_dims & 0xFFFF, out_dims >> 16, flags);\n",
          "namespace {\n"
          "// one_eye in prepare_runtime.py. Program addresses (VRAM at 0x1F000000; GSP and the colour\n"
          "// buffer register give 0x18000000)\n"
          "uint32_t eye_address(uint32_t a) { return a >= 0x18000000 && a < 0x18600000 ? a + 0x07000000 : a; }\n"
          "// the top LCD's eye pairs seen (double-buffered: the copies go to the pair not shown yet)\n"
          "std::mutex eye_lock;\n"
          "uint32_t eye_lefts[4] = {}, eye_rights[4] = {};\n"
          "bool eyes_3d = false;          // the top LCD is in 3D mode\n"
          "uint32_t last_left_from = 0, last_left = 0; // the last copy to a left LCD: from, to\n"
          "uint32_t eyes_from = 0;       // both eyes come from this buffer (learned), 0 = not seen\n"
          "std::atomic<uint32_t> skipping{0}; // its right eye is being drawn: draws into it are skipped\n"
          "const bool both_eyes = std::getenv(\"HOME_BOTH_EYES\") != nullptr;\n"
          "\n"
          "// the LCD's framebuffer inside a transfer's output: MK7 and NSMB2 send 256x416 and the LCD\n"
          "// starts 16 lines in (output + 0x2000)\n"
          "bool lands_on(uint32_t to, uint32_t lcd) { return lcd && lcd - to < 0x8000; }\n"
          "\n"
          "void eye_transfer(uint32_t in, uint32_t out) {\n"
          "    const uint32_t from = eye_address(in), to = eye_address(out);\n"
          "    if (skipping && from == skipping) skipping = 0; // its next copy: drawing again\n"
          "    if (both_eyes) return;\n"
          "    if (SDL_GetNumberProperty(SDL_GetGlobalProperties(), \"home.stereo\", 0)) { // stereo_mode: both are shown\n"
          "        skipping = 0, eyes_from = 0;\n"
          "        return;\n"
          "    }\n"
          "    std::lock_guard lk(eye_lock);\n"
          "    if (!eyes_3d) return;\n"
          "    for (int i = 0; i < 4; i++) {\n"
          "        if (lands_on(to, eye_lefts[i])) {\n"
          "            last_left_from = from, last_left = to;\n"
          "            if (from == eyes_from) skipping = from;\n"
          "            return;\n"
          "        }\n"
          "        if (lands_on(to, eye_rights[i])) {\n"
          "            const uint32_t learned = from == last_left_from && lands_on(last_left, eye_lefts[i]) ? from : 0;\n"
          "            if (learned && learned != eyes_from)\n"
          "            {\n"
          "                static std::set<uint32_t> told; // Nintendo 3DS Sound and Camera learn and unlearn it all the time\n"
          "                if (told.insert(learned).second)\n"
          "                    LOG(\"pica: both eyes are drawn into %08x; the right one is skipped (HOME_BOTH_EYES=1 draws it)\", learned);\n"
          "            }\n"
          "            eyes_from = learned;\n"
          "            return;\n"
          "        }\n"
          "    }\n"
          "    if (from == last_left_from) last_left_from = 0, eyes_from = 0; // something else is copied from it\n"
          "}\n"
          "} // namespace\n"
          "\n"
          "void lcd_shown(uint32_t screen, uint32_t left, uint32_t right, uint32_t format) {\n"
          "    if (screen) return;\n"
          "    left = eye_address(left), right = eye_address(right);\n"
          "    std::lock_guard lk(eye_lock);\n"
          "    eyes_3d = (format & 0x20) && right && right != left;\n"
          "    if (!eyes_3d) {\n"
          "        skipping = 0, eyes_from = 0;\n"
          "        return;\n"
          "    }\n"
          "    for (int i = 0; i < 4; i++)\n"
          "        if (eye_lefts[i] == left && eye_rights[i] == right) return;\n"
          "    static int next = 0;\n"
          "    eye_lefts[next] = left, eye_rights[next] = right, next = (next + 1) % 4;\n"
          "}\n"
          "\n"
          "bool skip_right_eye_draw(uint32_t color_addr) {\n"
          "    const uint32_t s = skipping.load(std::memory_order_relaxed);\n"
          "    return s && eye_address(color_addr) == s;\n"
          "}\n"
          "\n"
          "void display_transfer(uint32_t in, uint32_t out, uint32_t in_dims, uint32_t out_dims, uint32_t flags) {\n"
          "    LOG_GPU(\"display transfer %08x %ux%u -> %08x %ux%u flags %08x\", in, in_dims & 0xFFFF, in_dims >> 16, out,\n"
          "            out_dims & 0xFFFF, out_dims >> 16, flags);\n"
          "    eye_transfer(in, out);\n"),
         ("void texture_copy(uint32_t in, uint32_t out, uint32_t size, uint32_t in_line, uint32_t out_line, uint32_t) {\n",
          "void texture_copy(uint32_t in, uint32_t out, uint32_t size, uint32_t in_line, uint32_t out_line, uint32_t) {\n"
          "    if (const uint32_t s = skipping.load(); s && eye_address(in) - s < 0x100000) skipping = 0; // read back: draw it\n"),
         ("#include <algorithm>\n", "#include <SDL3/SDL.h>\n\n#include <algorithm>\n#include <atomic>\n#include <cstdlib>\n#include <mutex>\n#include <set>\n"))
    edit("video/pica.cpp",
         ("void draw(bool indexed) {\n    auto t_setup = std::chrono::steady_clock::now();\n",
          "void draw(bool indexed) {\n"
          "    if (skip_right_eye_draw(regs[COLOR_ADDR] << 3)) return; // one_eye: the right eye isn't shown\n"
          "    auto t_setup = std::chrono::steady_clock::now();\n"))
    edit("hle/gsp.cpp",
         ("        lcd_readback::shown(screen, info[1], info[3], info[4]);\n",
          "        lcd_readback::shown(screen, info[1], info[3], info[4]);\n"
          "        pica::lcd_shown(screen, info[1], info[2], info[4]);\n"))


def stereo_mode(edit):
    """The 3D picture of the top screen, in the window: stereo_mode in settings.ini (0 off, 1 red/cyan
    anaglyph, 2 side by side, each eye in half the width), F3 in the host cycles it (SDL property
    home.stereo, shared by every module). With it on, the right eye is drawn (one_eye stops skipping
    it), the 3D slider of the shared page (0x1FF81080) is at the top so programs that read it put the
    eyes apart, and GSP hands the right eye's LCD frame to the window, which combines both: anaglyph
    with colour modulation and additive blending (left red, right green+blue), side by side in two
    halves of the top screen's place. Off, nothing changes (the left eye only)."""
    edit("frontend/settings.h",
         ("    bool split_view = true; // both screens side by side\n",
          "    bool split_view = true; // both screens side by side\n"
          "    int stereo_mode = 0; // 3D picture: 0 off, 1 anaglyph, 2 side by side (stereo_mode in prepare_runtime.py)\n"))
    edit("frontend/settings.cpp",
         ('        else if (k == "split_view") split_view = b;\n',
          '        else if (k == "split_view") split_view = b;\n'
          '        else if (k == "stereo_mode") stereo_mode = std::atoi(v.c_str()) % 3;\n'),
         ('      << "split_view=" << split_view << "\\n"\n',
          '      << "split_view=" << split_view << "\\n"\n'
          '      << "stereo_mode=" << SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.stereo", stereo_mode) << "\\n"\n'))
    edit("frontend/frontend.h",
         ("void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height);\n",
          "void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height);\n"
          "// the top screen's right eye, for the 3D picture (nullptr: none)\n"
          "void present_right_eye(SDL_GPUTexture *texture, int width, int height);\n"))
    edit("frontend/sdl.cpp",
         ("SDL_GPUTexture *gpu_frame[2] = {nullptr, nullptr};\n",
          "SDL_GPUTexture *gpu_frame[2] = {nullptr, nullptr};\n"
          "SDL_GPUTexture *right_eye = nullptr; // stereo_mode: the top screen's right eye\n"
          "int right_width = 0, right_height = 0;\n"),
         ("void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height) {\n",
          "void present_right_eye(SDL_GPUTexture *texture, int width, int height) {\n"
          "    std::lock_guard lk(frame_lock);\n"
          "    right_eye = texture, right_width = width, right_height = height;\n"
          "}\n"
          "\n"
          "void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height) {\n"),
         ("    game_path = s.game_path;\n",
          "    game_path = s.game_path;\n"
          "    if (!SDL_HasProperty(SDL_GetGlobalProperties(), \"home.stereo\")) // the first module: from settings.ini\n"
          "        SDL_SetNumberProperty(SDL_GetGlobalProperties(), \"home.stereo\", s.stereo_mode);\n"
          "    int stereo_shown = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), \"home.stereo\", 0));\n"
          "    SDL_Texture *shown_right = nullptr;\n"),
         ("        if (top_frames == 0) continue;\n",
          "        {\n"
          "            std::lock_guard lk(frame_lock);\n"
          "            shown_right = right_eye ? gpu_texture(right_eye, right_width, right_height) : nullptr;\n"
          "        }\n"
          "        if (const int now = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), \"home.stereo\", 0)); now != stereo_shown) {\n"
          "            static const char *const names[] = {\"3D: off\", \"3D: red/cyan anaglyph\", \"3D: side by side\"};\n"
          "            stereo_shown = now, fresh = true;\n"
          "            show_message(names[std::clamp(now, 0, 2)]);\n"
          "        }\n"
          "        if (top_frames == 0) continue;\n"),
         ("        for (int i = 0; i < 2; i++) SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);\n",
          "        for (const int i : {view.first, 1 - view.first}) {\n"
          "            if (i == 0 && stereo_shown && shown_right && shown[0]) { // stereo_mode in prepare_runtime.py\n"
          "                const SDL_FRect r = view.rect[0];\n"
          "                SDL_SetTextureScaleMode(shown_right, SDL_SCALEMODE_LINEAR);\n"
          "                if (stereo_shown == 1) { // left in red, right adds green and blue\n"
          "                    SDL_SetTextureColorMod(shown[0], 255, 0, 0);\n"
          "                    SDL_RenderTexture(renderer, shown[0], nullptr, &r);\n"
          "                    SDL_SetTextureColorMod(shown[0], 255, 255, 255);\n"
          "                    SDL_SetTextureColorMod(shown_right, 0, 255, 255);\n"
          "                    SDL_SetTextureBlendMode(shown_right, SDL_BLENDMODE_ADD);\n"
          "                    SDL_RenderTexture(renderer, shown_right, nullptr, &r);\n"
          "                    SDL_SetTextureColorMod(shown_right, 255, 255, 255);\n"
          "                } else { // each eye in half the width\n"
          "                    const SDL_FRect a{r.x, r.y, r.w / 2, r.h}, b{r.x + r.w / 2, r.y, r.w / 2, r.h};\n"
          "                    SDL_SetTextureBlendMode(shown_right, SDL_BLENDMODE_NONE);\n"
          "                    SDL_RenderTexture(renderer, shown[0], nullptr, &a);\n"
          "                    SDL_RenderTexture(renderer, shown_right, nullptr, &b);\n"
          "                }\n"
          "                continue;\n"
          "            }\n"
          "            SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);\n"
          "        }\n"))
    edit("hle/gsp.cpp",
         ("        uint32_t addr = 0, stride = 0, format = 0;\n    } lcd[2];\n",
          "        uint32_t addr = 0, stride = 0, format = 0, right = 0;\n    } lcd[2];\n"),
         ("        lcd[screen] = {info[1], info[3], info[4]};\n",
          "        lcd[screen] = {info[1], info[3], info[4], (info[4] & 0x20) && info[2] != info[1] ? info[2] : 0};\n"),
         ("        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};\n",
          "        // stereo_mode (prepare_runtime.py): the slider up while the window shows 3D, and the right eye\n"
          "        const int stereo = int(SDL_GetNumberProperty(SDL_GetGlobalProperties(), \"home.stereo\", 0));\n"
          "        {\n"
          "            // up during the first-time setup too: it goes no further until the player raises it\n"
          "            static const bool setup = SDL_GetBooleanProperty(SDL_GetGlobalProperties(), \"home.first_setup\", false);\n"
          "            const float slider = stereo || setup ? 1.0f : 0.0f;\n"
          "            std::memcpy(mem::ptr(mem::SHARED_PAGE + 0x80), &slider, 4);\n"
          "            SDL_GPUTexture *right = nullptr;\n"
          "            int rw = 0, rh = 0;\n"
          "            if (stereo && lcd[0].right) right = pica::gpu::lcd_frame(lcd[0].right, &rw, &rh);\n"
          "            frontend::present_right_eye(right, rw, rh);\n"
          "        }\n"
          "        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};\n"),
         ("#include <algorithm>\n", "#include <SDL3/SDL.h>\n\n#include <algorithm>\n"))


def only_new_frames(edit):
    """The window is drawn again only when there is something new to show: a frame from either
    screen (GSP hands one over at each VBlank, 60 a second), an event (input, the window), a message
    on screen, a capture asked for. The host presented every turn of its loop, at the monitor's rate
    (100 or 144 Hz: 40-60% more than the console's 60, each one compositing both screens and the
    blurred backdrop at full window size); now a turn with nothing new returns false and the host
    waits a moment instead (host_main.cpp)."""
    edit("frontend/sdl.cpp",
         ("    bool drawn = false;\n    for (;;) {\n        co_yield std::exchange(drawn, false);\n        SDL_Event e;\n"
          "        while (next_event(&e)) {\n",
          "    bool drawn = false;\n    bool message_shown = false; // drawn with the message: once more when it goes\n"
          "    for (;;) {\n        co_yield std::exchange(drawn, false);\n        SDL_Event e;\n"
          "        bool fresh = false; // something new to show (only_new_frames)\n"
          "        while (next_event(&e)) {\n"
          "            // a finger's, a controller's and the mouse's don't change the picture by themselves: a gyroscope sends\n"
          "            // hundreds a second, and the whole window was drawn at every turn\n"
          "            fresh |= e.type < SDL_EVENT_MOUSE_MOTION || (e.type > SDL_EVENT_FINGER_CANCELED && e.type < SDL_EVENT_SENSOR_UPDATE);\n"),
         ("                if (!frame_dirty[i]) continue;\n",
          "                if (!frame_dirty[i]) continue;\n                fresh = true;\n"),
         ("        if (top_frames == 0) continue;\n",
          "        if (top_frames == 0) continue;\n"
          "        {\n"
          "            const bool message_now = !message.empty() && SDL_GetTicks() < message_until;\n"
          "            fresh |= message_now || message_shown || burst_left > 0 || capture_requested;\n"
          "            // the host keeps the last picture when the module changes (host_main.cpp: hold_picture)\n"
          "            fresh |= SDL_GetBooleanProperty(SDL_GetGlobalProperties(), \"home.redraw\", false);\n"
          "            message_shown = message_now;\n"
          "        }\n"
          "        // HOME_ALWAYS_PRESENT=1: every turn, as before (to compare)\n"
          "        static const bool always_present = std::getenv(\"HOME_ALWAYS_PRESENT\") != nullptr;\n"
          "        if (!fresh && !always_present) continue;\n"))


def phone_screen(edit):
    """The lower screen on an Android phone (phone_screen.h, the host): with home.phone_screen the
    window shows the upper screen alone, as large as it fits, and the finger on the phone
    (home.phone_touch: bit 32 down, x, y << 16) is the touchscreen's. The right eye follows rect[0]."""
    edit("frontend/sdl.cpp",
         ("        view.update(ow, oh, s.split_view);\n",
          '        const bool phone = SDL_GetBooleanProperty(SDL_GetGlobalProperties(), "home.phone_screen", false);\n'
          "        view.update(ow, oh, s.split_view, phone);\n"),
         ("        {\n            std::lock_guard lk(input_lock);\n            current_input = control ? Input{} : in;",
          '        if (const auto touch = uint64_t(SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.phone_touch", 0)); touch >> 32) {\n'
          "            in.touching = true, in.touch_x = uint16_t(touch), in.touch_y = uint16_t(touch >> 16);\n"
          "        }\n"
          "        {\n            std::lock_guard lk(input_lock);\n            current_input = control ? Input{} : in;"),
         ("            SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);\n",
          "            if (view.rect[i].w > 0) SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);\n"))


def fast_shader(edit):
    """The vertex shader interpreter decoded every instruction again for every vertex (descriptor,
    swizzle selectors, operand fields): ~450 ns a vertex in NSMB2, most of a second of each second
    on its title screen. Each instruction is now decoded once into `decoded` (per program word, valid
    while shader_version is the one it was decoded with); pica.cpp bumps the version when the code
    or the swizzle table actually changes. Workers shading a big draw may decode the same word at
    once: they write the same values, and the version is published last (release/acquire)."""
    edit("video/shader.cpp",
         ("#include <cmath>\n",
          "#include <atomic>\n#include <cmath>\n"),
         ("""struct Frame {
    uint32_t final_pc, return_pc, loop_pc;
    uint8_t repeat, increment;
    bool loop;
};

} // namespace
""",
          """struct Frame {
    uint32_t final_pc, return_pc, loop_pc;
    uint8_t repeat, increment;
    bool loop;
};

// an arithmetic instruction with its descriptor applied
struct Decoded {
    std::atomic<uint32_t> version{0};
    uint8_t dest, mask, s[3], offset; // offset: which operand (1-3) is indexed by `index`, 0: none
    uint8_t index;                    // 0: none, 1-3: a0.x, a0.y, aL
    uint8_t sw[3][4];
    bool neg[3];
};
Decoded decoded[4096];

const Decoded &decode(const ShaderSetup &s, uint32_t at) {
    Decoded &d = decoded[at];
    if (d.version.load(std::memory_order_acquire) == shader_version) return d;
    uint32_t ins = s.code[at], op = ins >> 26, desc;
    if (op >= 0x30) { // MAD / MADI
        desc = s.swizzle[ins & 0x1F];
        d.index = uint8_t((ins >> 22) & 3);
        d.dest = uint8_t((ins >> 24) & 0x1F);
        d.s[0] = uint8_t((ins >> 17) & 0x1F);
        if (op >= 0x38) d.s[1] = uint8_t((ins >> 10) & 0x7F), d.s[2] = uint8_t((ins >> 5) & 0x1F), d.offset = 2;
        else d.s[1] = uint8_t((ins >> 12) & 0x1F), d.s[2] = uint8_t((ins >> 5) & 0x7F), d.offset = 3;
    } else {
        desc = s.swizzle[ins & 0x7F];
        d.index = uint8_t((ins >> 19) & 3);
        d.dest = uint8_t((ins >> 21) & 0x1F);
        d.s[2] = 0;
        if (op >= 0x18 && op <= 0x1B) d.s[0] = uint8_t((ins >> 14) & 0x1F), d.s[1] = uint8_t((ins >> 7) & 0x7F), d.offset = 2;
        else d.s[0] = uint8_t((ins >> 12) & 0x7F), d.s[1] = uint8_t((ins >> 7) & 0x1F), d.offset = 1;
    }
    if (!d.index) d.offset = 0;
    static const int shift[3] = {5, 14, 23};
    for (int k = 0; k < 3; k++) {
        uint32_t selector = (desc >> shift[k]) & 0xFF;
        d.neg[k] = (desc >> (shift[k] - 1)) & 1;
        for (int i = 0; i < 4; i++) d.sw[k][i] = uint8_t((selector >> (2 * (3 - i))) & 3);
    }
    d.mask = uint8_t(desc & 0xF);
    d.version.store(shader_version, std::memory_order_release);
    return d;
}

} // namespace

uint32_t shader_version = 1;
"""),
         ("""        if (op < 0x20 || op >= 0x2E) {
            uint32_t s1, s2, s3 = 0, dest, desc;
            int32_t off1 = 0, off2 = 0, off3 = 0;
            if (op >= 0x30) { // MAD / MADI
                desc = s.swizzle[ins & 0x1F];
                uint32_t idx = (ins >> 22) & 3;
                int32_t a = idx ? addr[idx - 1] : 0;
                dest = (ins >> 24) & 0x1F;
                s1 = (ins >> 17) & 0x1F;
                if (op >= 0x38) {
                    s2 = (ins >> 10) & 0x7F, s3 = (ins >> 5) & 0x1F, off2 = a;
                } else {
                    s2 = (ins >> 12) & 0x1F, s3 = (ins >> 5) & 0x7F, off3 = a;
                }
            } else {
                desc = s.swizzle[ins & 0x7F];
                uint32_t idx = (ins >> 19) & 3;
                int32_t a = idx ? addr[idx - 1] : 0;
                dest = (ins >> 21) & 0x1F;
                if (op >= 0x18 && op <= 0x1B) { // inverted forms: the wide operand is src2
                    s1 = (ins >> 14) & 0x1F, s2 = (ins >> 7) & 0x7F, off2 = a;
                } else {
                    s1 = (ins >> 12) & 0x7F, s2 = (ins >> 7) & 0x1F, off1 = a;
                }
            }
            Vec4 a = swizzle(source(s1, off1), (desc >> 5) & 0xFF, (desc >> 4) & 1);
            Vec4 b = swizzle(source(s2, off2), (desc >> 14) & 0xFF, (desc >> 13) & 1);
            uint32_t mask = desc & 0xF;""",
          """        if (op < 0x20 || op >= 0x2E) {
            const Decoded &dc = decode(s, pc & 4095);
            const int32_t offset = dc.index ? addr[dc.index - 1] : 0;
            const uint32_t dest = dc.dest;
            auto operand = [&](int k) {
                const Vec4 &v = source(dc.s[k], dc.offset == k + 1 ? offset : 0);
                Vec4 r;
                for (int i = 0; i < 4; i++) r[i] = dc.neg[k] ? -v[dc.sw[k][i]] : v[dc.sw[k][i]];
                return r;
            };
            Vec4 a = operand(0);
            Vec4 b = operand(1);
            uint32_t mask = dc.mask;"""),
         ("""                    Vec4 c = swizzle(source(s3, off3), (desc >> 23) & 0xFF, (desc >> 22) & 1);""",
          """                    Vec4 c = operand(2);"""),
         ("""    auto swizzle = [](const Vec4 &v, uint32_t selector, bool negate) {
        Vec4 r;
        for (int i = 0; i < 4; i++) {
            float x = v[(selector >> (2 * (3 - i))) & 3];
            r[i] = negate ? -x : x;
        }
        return r;
    };
""", ""))
    edit("video/internal.h",
         ("void run_shader(const ShaderSetup &s, uint32_t entry, const Vec4 in[16], Vec4 out[16]);",
          "void run_shader(const ShaderSetup &s, uint32_t entry, const Vec4 in[16], Vec4 out[16]);\n"
          "extern uint32_t shader_version; // bumped when the code or swizzle table changes (decoded instructions)"))
    edit("video/pica.cpp",
         ("            vs.code[at & 4095] = value;",
          "            if (vs.code[at & 4095] != value) vs.code[at & 4095] = value, shader_version++;"),
         ("            vs.swizzle[at & 127] = value;",
          "            if (vs.swizzle[at & 127] != value) vs.swizzle[at & 127] = value, shader_version++;"))


def reused_targets(edit):
    """Two images at one address: Smash Bros. blurs in a scratch buffer, 256x128 and then 128x64 over
    it, six times a frame. find_color_surface gives the larger one, whose size isn't the texture's, and
    each time the image went through guest memory (the GPU waited for, 7 ms a frame). The one with the
    texture's size is it, if nothing was drawn over it since."""
    edit("video/gpu/gpu.cpp",
         ("Surface *sampled_mips = nullptr;",
          """// when a surface was last drawn, draws still in the batch included
uint64_t draw_order(const Surface *s) {
    for (size_t i = batch.size(); i--;)
        if (batch[i].color == s) return (uint64_t(1) << 62) + i;
    return s->drawn ? uint64_t(s->drawn_at) : 0;
}

// the surface at a texture's address with its very size, if it is the newest image there; null: none
Surface *newest_of_size(const Texture &t) {
    Surface *match = nullptr;
    for (auto &s : surfaces)
        if (!s->depth && !s->reload && s->addr == t.addr && s->width == t.width && s->height == t.height) match = s.get();
    const uint64_t at = match ? draw_order(match) : 0;
    if (!at) return nullptr;
    for (auto &s : surfaces)
        if (s.get() != match && !s->depth && s->addr < match->addr + match->bytes() &&
            match->addr < s->addr + s->bytes() && draw_order(s.get()) > at)
            return nullptr;
    return match;
}

Surface *sampled_mips = nullptr;"""),
         ("    Surface *s = find_color_surface(t.addr);\n    const bool loses_alpha",
          """    Surface *s = find_color_surface(t.addr);
    if (s && (s->width != t.width || s->height != t.height))
        if (Surface *same = newest_of_size(t)) s = same;
    const bool loses_alpha"""))


def readback_log(edit):
    """HOME_READBACK_LOG=1: why an image the GPU drew comes back to guest memory (each reason once).
    A readback waits for the GPU: several a frame are what makes a light screen slow."""
    edit("video/gpu/gpu.cpp",
         ("    before_cpu_read(t.addr, t.bytes); // a texture inside a GPU-drawn buffer (not at its start)\n",
          """    static const bool why = std::getenv("HOME_READBACK_LOG") != nullptr;
    const int had = readbacks.load();
    std::string drawn_over;
    if (why)
        for (auto &o : surfaces)
            if (!o->depth && t.addr < o->addr + o->bytes() && o->addr < t.addr + t.bytes) {
                char line[96];
                std::snprintf(line, sizeof line, " [%08x %ux%u f%u%s]", o->addr, o->width, o->height, o->format, o->reload ? " reload" : o->drawn ? " drawn" : " not sent yet");
                drawn_over += line;
            }
    before_cpu_read(t.addr, t.bytes); // a texture inside a GPU-drawn buffer (not at its start)
    if (why && readbacks.load() != had) {
        static std::unordered_set<uint64_t> told;
        if (told.insert(uint64_t(t.addr) << 24 ^ uint64_t(t.width) << 12 ^ t.height ^ uint64_t(t.format) << 60).second)
            LOG("gpu: read back for the texture %08x %ux%u format %u levels %u:%s", t.addr, t.width, t.height, t.format, t.levels, drawn_over.c_str());
    }
"""))


def fcram_targets(edit):
    """Images the GPU draws into FCRAM go back to guest memory when their command list ends. Games
    draw into VRAM; a target in FCRAM is there for the CPU to read, with no cache operation (the real
    GPU writes the memory itself): CFL, the Mii library of the Friend List and Mii Plaza, draws a Mii's
    face (eyes, brows, mouth) into an RGBA4 texture in FCRAM, then scans its alpha in 8x8 tiles
    (0x148958 in the Friend List) for a 16x16 grid of the cells in use, and keeps only the triangles
    of the face mask over those cells (0x16eed8; none left: one placeholder triangle). Upstream kept
    the texture on the host GPU, the CPU read zeros, and the faces had no eyes or mouth."""
    edit("video/gpu/gpu.h",
         ("void before_cpu_read(uint32_t addr, uint32_t size);\n",
          "void before_cpu_read(uint32_t addr, uint32_t size);\n"
          "// a command list ended: images drawn into FCRAM go back to guest memory (see fcram_targets)\n"
          "void write_back_fcram();\n"
          "// GSP FlushDataCache: what the CPU wrote there is newer than any image drawn there\n"
          "void cpu_flushed(uint32_t addr, uint32_t size);\n"))
    # The CPU can write again the very bytes a buffer held before the GPU drew into it: the Mii
    # Maker draws a 64x32 RGB565 target over an eye texture and then writes the same eye there again
    # (the eye has not changed when only the hair has). Its hash matched the one from before the
    # draw, the drawn image was taken for still current, went back to memory over the eye, and the
    # eye was a white square. On the console the CPU flushes its cache over what it wrote so the GPU
    # sees it (FlushDataCache), and that is when the memory is newer than the drawn image. Images
    # already written back are not drawn any more, and stay as they are.
    edit("hle/gsp.cpp",
         ("        case 0x0008: // FlushDataCache(address, size, process)\n"
          "        case 0x0009: // InvalidateDataCache\n",
          "        case 0x0008: // FlushDataCache(address, size, process)\n"
          "            pica::gpu::cpu_flushed(req.arg(0), req.arg(1));\n"
          "            req.reply(1, 0);\n"
          "            break;\n"
          "        case 0x0009: // InvalidateDataCache\n"),
         # 0x1F is StoreDataCache(address, size, process), not SetInternalPriorities (0x1E): the
         # HOME Menu stores its cache over the icons it wrote, as with FlushDataCache
         ("        case 0x001E: // SetLedForceOff\n"
          "        case 0x001F: // SetInternalPriorities\n",
          "        case 0x001E: // SetInternalPriorities\n"),
         ("        case 0x000C: // TriggerCmdReqQueue\n",
          "        case 0x001F: // StoreDataCache(address, size, process)\n"
          "            pica::gpu::cpu_flushed(req.arg(0), req.arg(1));\n"
          "            req.reply(1, 0);\n"
          "            break;\n"
          "        case 0x000C: // TriggerCmdReqQueue\n"))
    # Only what was drawn in this list goes back, in the order it was drawn, and whether the CPU
    # replaced a surface's memory is decided for all of them before any is written (a surface
    # written back first must not make a later one overlapping it look overwritten).
    edit("video/gpu/gpu.cpp",
         ("void before_cpu_read(uint32_t addr, uint32_t size) {\n",
          """void write_back_fcram() {
    if (!ok) return;
    static const bool off = std::getenv("HOME_NO_FCRAM_WRITEBACK") != nullptr; // to compare
    std::vector<Surface *> drawn;
    drawn.swap(fcram_drawn);
    if (off || drawn.empty()) return;
    std::vector<Surface *> back;
    for (Surface *s : drawn) {
        const bool alive = std::any_of(surfaces.begin(), surfaces.end(),
                                       [&](const std::unique_ptr<Surface> &x) { return x.get() == s; });
        if (alive && s->drawn && std::find(back.begin(), back.end(), s) == back.end() && !overwritten(s))
            back.push_back(s);
    }
    for (Surface *s : back) {
        static const bool log = std::getenv("HOME_FCRAM_LOG") != nullptr;
        static std::unordered_set<uint64_t> seen;
        if (log && seen.insert(uint64_t(s->addr) << 8 | s->format).second)
            LOG("[gpu] FCRAM target %08x %ux%u format %u", s->addr, s->width, s->height, s->format);
        download_surface(s);
    }
}

void cpu_flushed(uint32_t addr, uint32_t size) {
    if (!ok || !size) return;
    const uint32_t p = to_physical(addr);
    if (p < 0x20000000) return; // FCRAM only: games draw into VRAM, and the CPU does not write there
    static const bool log = std::getenv("HOME_FCRAM_LOG") != nullptr;
    // A program that flushes its whole heap at once (the amiibo settings, 15 MB, right after drawing a
    // Mii's skin) says nothing about one image in it: only memory that has changed is newer
    const bool everything = size >= 0x100000;
    if (everything) list_hashes.clear();
    for (auto &s : surfaces)
        if (!s->depth && s->drawn && s->addr >= 0x20000000 && p < s->addr + s->bytes() && s->addr < p + size) {
            if (everything && !overwritten(s.get())) continue;
            if (log) LOG("[gpu] CPU wrote over FCRAM target %08x %ux%u format %u", s->addr, s->width, s->height, s->format);
            s->reload = true, s->drawn = false;
        }
    list_hashes.clear();
}

void before_cpu_read(uint32_t addr, uint32_t size) {
"""),
         ("std::vector<std::unique_ptr<Surface>> surfaces;\n",
          "std::vector<std::unique_ptr<Surface>> surfaces;\n"
          "std::vector<Surface *> fcram_drawn; // FCRAM targets drawn in this command list, in order\n"),
         # a target in FCRAM that nothing is drawn in: the program may have used that memory for
         # something else since. Checked before drawing (it loads what is there now); left for the end
         # of the list, the change was taken for one made after the draw, and the image was dropped
         # (the amiibo settings' portrait, the second time)
         ("    d.color = get_surface(color_addr, w, h, cfmt, false);\n",
          "    d.color = get_surface(color_addr, w, h, cfmt, false);\n"
          "    if (d.color && d.color->addr >= 0x20000000 && !d.color->drawn && !d.color->reload) overwritten(d.color);\n"),
         # only targets with alpha: what the CPU of CFL reads is the alpha of its face textures. The
         # Mii Maker also draws small RGB565 targets all over its heap, which the GPU alone samples;
         # sending them back put them over textures the CPU had written there since (black faces)
         ("        d.color->drawn = true;\n",
          "        d.color->drawn = true;\n"
          "        if (d.color->addr >= 0x20000000 && d.color->format != FB_RGB565 && d.color->format != FB_RGB8 &&\n"
          "            (fcram_drawn.empty() || fcram_drawn.back() != d.color))\n"
          "            fcram_drawn.push_back(d.color);\n"))
    edit("video/pica.cpp",
         ("    flush_draws(); // the GPU is done with this list once everything in it is drawn\n",
          "    flush_draws(); // the GPU is done with this list once everything in it is drawn\n"
          "    if (gpu::active()) gpu::write_back_fcram();\n"))


def home_jump(edit):
    """HOME reaches an installed title first, as on the console: the APT of applications queues the
    notification 1 (HOME button), the program gets ready and calls PrepareToJumpToHomeMenu (0x2B)
    and JumpToHomeMenu (0x2C); the host then stops it and wakes the menu (home_jump in title_program.cpp).
    The Mii Maker writes its extended banner (ExBanner/COMMON.bin: the HOME Menu's banner with the
    user's Miis) right there; stopped from outside, it never did. Back from the menu the program gets
    the parameter WakeupByPause (11) it waits for."""
    edit("hle/apt.cpp",
         ("#include <algorithm>\n", "#include <algorithm>\n#include <deque>\n#include <functional>\n"),
         ("    std::vector<uint8_t> parameter_data;\n",
          "    std::vector<uint8_t> parameter_data;\n"
          "    std::deque<uint32_t> notifications; // InquireNotification, oldest first\n"
          "    bool jumped_home = false; // JumpToHomeMenu: waits for WakeupByPause\n"),
         ("""        case 0x000B: { // InquireNotification(app id) -> signal (0: none)
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
""", """        case 0x000B: { // InquireNotification(app id) -> signal (0: none)
            uint32_t signal = 0;
            if (!notifications.empty()) signal = notifications.front(), notifications.pop_front();
            if (!notifications.empty()) notification->signal();
            // the program knows of HOME: if it stays, it doesn't allow it now (host_main.cpp)
            if (signal == 1) SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.home_read", true);
            auto r = req.reply(2, 0);
            r.push(signal);
            break;
        }
        case 0x0005: { // GetAppletManInfo(position) -> position, requested, HOME Menu, active (as Citra)
            auto r = req.reply(5, 0);
            r.push(req.arg(0));
            r.push(APPID_APPLICATION);
            r.push(APPID_HOMEMENU);
            r.push(APPID_APPLICATION);
            break;
        }
        case 0x002B: // PrepareToJumpToHomeMenu
            LOG("apt: the application gets ready for the HOME Menu");
            req.reply(1, 0);
            break;
        case 0x002C: // JumpToHomeMenu(parameter size, handle, parameter)
            LOG("apt: the application goes to the HOME Menu");
            jumped_home = true;
            req.reply(1, 0);
            if (apt_jump_home) apt_jump_home();
            break;
"""),
         # before JumpToHomeMenu the program sends the HOME Menu its capture information
         # (RequestForSysApplet, 16) and waits for its answer (Response, 3): the menu isn't running
         # yet, so its answer comes from here
         ("            if (req.arg(2) == 2) { // Request: the applet answers with its capture memory\n",
          "            if (req.arg(1) == APPID_HOMEMENU && req.arg(2) == 16) {\n"
          "                send_parameter({APPID_HOMEMENU, 3, 0});\n"
          "                break;\n"
          "            }\n"
          "            if (req.arg(2) == 2) { // Request: the applet answers with its capture memory\n"),
         ("void register_application_apt() { register_service({\"APT:A\", \"APT:U\", \"APT:S\"}, std::make_shared<Apt>()); }",
          """std::shared_ptr<Apt> application_apt;
void register_application_apt() {
    application_apt = std::make_shared<Apt>();
    register_service({"APT:A", "APT:U", "APT:S"}, application_apt);
}

// HOME, from the host's thread: the application reads it as the notification 1
void apt_home_button() {
    if (!application_apt) return;
    std::unique_lock lk(kernel::k().lock);
    application_apt->notifications.push_back(1);
    application_apt->notification->signal();
}

// Salir in the HOME Menu (host thread): the notification 11 marks the application as expected to
// close, and one that went to the menu by itself wakes up with WakeupByCancel (12) to see it
void apt_order_to_close() {
    if (!application_apt) return;
    std::unique_lock lk(kernel::k().lock);
    LOG("apt: the application is ordered to close");
    application_apt->notifications.push_back(11);
    application_apt->notification->signal();
    if (application_apt->jumped_home) {
        application_apt->jumped_home = false;
        application_apt->send_parameter({APPID_HOMEMENU, 12});
    }
}

// back from the HOME Menu, if the application went there by itself
bool apt_back_from_home() {
    if (!application_apt) return false;
    std::unique_lock lk(kernel::k().lock);
    if (!application_apt->jumped_home) return false;
    application_apt->jumped_home = false;
    application_apt->send_parameter({APPID_HOMEMENU, 11}); // WakeupByPause
    return true;
}"""))
    edit("hle/apt.cpp",
         ("namespace hle {\nbool keyboard_text(",
          "namespace hle {\n"
          "// JumpToHomeMenu: what the module does then (title_program.cpp)\n"
          "std::function<void()> apt_jump_home;\n"
          "bool keyboard_text("))


def application_jump(edit):
    """An application that starts another one (APT PrepareToDoApplicationJump 0x31 + DoApplicationJump
    0x32): the Download Play application jumps to the child it has just downloaded. The host closes
    it and opens the target in the same window, once its module is built (host_main.cpp: jump)."""
    edit("hle/apt.cpp",
         ("""        case 0x002B: // PrepareToJumpToHomeMenu
""", """        case 0x0031: // PrepareToDoApplicationJump(flags, title id, media)
            jump_title = uint64_t(req.arg(2)) << 32 | req.arg(1);
            // a system application named by its Japanese ID (0004001000020000: NNID Settings'
            // «Volver a la configuración de la consola») means this console's region's: the digit in
            // bits 12-15 is the region (JPN 0, USA 1, EUR 2, CHN 6, KOR 7, TWN 8)
            if ((jump_title >> 32) == 0x00040010 && (jump_title & 0xFFFF0000u) == 0x00020000 &&
                (jump_title & 0xF000) == 0) {
                static const uint8_t digit[7] = {0, 1, 2, 0, 6, 7, 8};
                const uint8_t region = console_identity().region;
                if (region < 7) jump_title |= uint64_t(digit[region]) << 12;
            }
            LOG("apt: the application gets ready to start %016llx (flags %#x, media %u)",
                (unsigned long long)jump_title, req.arg(0) & 0xFF, req.arg(3) & 0xFF);
            req.reply(1, 0);
            break;
        case 0x0032: // DoApplicationJump(parameter size, HMAC size, parameter, HMAC)
            LOG("apt: the application starts %016llx", (unsigned long long)jump_title);
            req.reply(1, 0);
            if (jump_title && apt_application_jump) apt_application_jump(jump_title);
            break;
        case 0x0045: { // GetWirelessRebootInfo(size): what the Download Play application left (wireless_reboot.cpp)
            const uint32_t size = req.arg(0);
            std::vector<uint8_t> info(size, 0);
            std::copy_n(wireless_reboot_info.begin(), std::min<size_t>(size, wireless_reboot_info.size()), info.begin());
            LOG("apt: GetWirelessRebootInfo(%u): %zu bytes given", size, wireless_reboot_info.size());
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, info.data(), size);
            break;
        }
        case 0x002B: // PrepareToJumpToHomeMenu
"""),
         ("    bool jumped_home = false; // JumpToHomeMenu: waits for WakeupByPause\n",
          "    bool jumped_home = false; // JumpToHomeMenu: waits for WakeupByPause\n"
          "    uint64_t jump_title = 0; // PrepareToDoApplicationJump\n"))
    edit("hle/apt.cpp",
         ("std::function<void()> apt_jump_home;\n",
          "std::function<void()> apt_jump_home;\n"
          "// DoApplicationJump: the host closes this application and starts that title (title_program.cpp)\n"
          "std::function<void(uint64_t)> apt_application_jump;\n"
          "extern std::vector<uint8_t> wireless_reboot_info; // home_menu/wireless_reboot.cpp\n"))


def shared_initial(edit):
    """A memory block from another module (a library applet's parameter block, which belongs to its
    caller): its bytes go in when the program maps it."""
    edit("kernel/kernel.h",
         ("    bool mapped = false;\n    std::string name;\n",
          "    bool mapped = false;\n    std::string name;\n"
          "    std::vector<uint8_t> initial; // copied in when it is mapped\n"),
         ("#include <deque>\n", "#include <deque>\n#include <vector>\n"))
    edit("kernel/svc.cpp",
         ("            mem::commit(at, bytes);\n",
          "            mem::commit(at, bytes);\n"
          "            if (!sm->initial.empty())\n"
          "                std::memcpy(mem::ptr(at), sm->initial.data(), std::min<size_t>(sm->initial.size(), sm->size));\n"))


def application_library_messages(edit):
    # Messages between an application and the library applet over it (signal 5, Message): with
    # "Confirmar" the software keyboard asks its caller to check the text (NNID Settings: the NNID and
    # the password) and waits for the answer. They go through the host, with the shared block as it is
    # now, as the applets' APT already does (manual_program.cpp); before, the keyboard waited forever.
    edit("hle/apt.cpp",
         # GetAppletInfo: System Settings asks for the keyboard's before jumping to NNID Settings, and
         # with zeros (not registered) it waited for ever. The USA applets' titles, in the NAND, loaded.
         ("        case 0x000C: { // SendParameter(from, to, signal, size, handle, buffer)\n",
          """        case 0x0006: { // GetAppletInfo(app id) -> title id, media, registered, loaded, attributes
            uint64_t title = 0;
            switch (req.arg(0)) {
            case 0x101: title = 0x0004003000008F02ULL; break; // HOME Menu
            case 0x401: title = 0x000400300000C802ULL; break; // software keyboard
            case 0x402: title = 0x000400300000C902ULL; break; // Mii selector
            case 0x406: title = 0x000400300000C502ULL; break; // error display
            case 0x404: title = 0x000400300000CB02ULL; break; // photo selector
            case 0x405: title = 0x000400300000CC02ULL; break; // sound selector
            case 0x407: title = 0x000400300000CE02ULL; break; // eShop applet
            case 0x408: title = 0x000400300000CD02ULL; break; // Circle Pad Pro calibration
            case 0x409: title = 0x000400300000F602ULL; break; // notepad
            case 0x118: title = 0x0004003000008B02ULL; break; // Miiverse posting
            case 0x119: title = 0x0004003000009E02ULL; break; // amiibo settings
            }
            LOG("apt: GetAppletInfo(%#x) -> %016llx", req.arg(0), (unsigned long long)title);
            auto r = req.reply(7, 0);
            r.push64(title);
            r.push(0); // NAND
            r.push(1);
            r.push(1);
            r.push(0);
            break;
        }
        case 0x000C: { // SendParameter(from, to, signal, size, handle, buffer)
"""),
         ("std::function<bool(const LibraryApplet &)> apt_library_applet;\n",
          "std::function<bool(const LibraryApplet &)> apt_library_applet;\n"
          "// a message to the library applet over the application (title_program.cpp: through the host)\n"
          "std::function<void(const LibraryApplet &)> apt_library_message;\n"),
         ("""            req.reply(1, 0);
            if (req.arg(1) == APPID_HOMEMENU && req.arg(2) == 16) {""",
          """            req.reply(1, 0);
            if (req.arg(2) == 5 && library_applet && req.arg(1) == library_applet && apt_library_message) {
                auto block = kernel::get<kernel::SharedMemory>(req.in[6]);
                if (!block || !block->mapped) block = library_block;
                LibraryApplet message{};
                message.app = APPID_APPLICATION, message.caller = APPID_APPLICATION;
                message.parameter = data.data(), message.parameter_size = data.size();
                if (block && block->mapped && block->address)
                    message.block = mem::ptr(block->address), message.block_size = block->size;
                apt_library_message(message);
                break;
            }
            if (req.arg(1) == APPID_HOMEMENU && req.arg(2) == 16) {"""),
         ("// back from the HOME Menu, if the application went there by itself\nbool apt_back_from_home() {",
          """// a message from the library applet over the application (host thread): signal 5 with its block
void apt_library_message_in(const LibraryApplet *message) {
    if (!application_apt) return;
    std::unique_lock lk(kernel::k().lock);
    Apt &a = *application_apt;
    if (a.library_block && a.library_block->mapped && message->block)
        std::memcpy(mem::ptr(a.library_block->address), message->block,
                    std::min<size_t>(message->block_size, a.library_block->size));
    LOG("apt: message from library applet %#x (%zu bytes)", message->app, message->parameter_size);
    a.send_parameter({message->app, 5, 0});
    a.parameter_data.assign(message->parameter, message->parameter + message->parameter_size);
    a.parameter_object = a.library_block;
}

// back from the HOME Menu, if the application went there by itself
bool apt_back_from_home() {"""))


def library_applets(edit):
    """An application's library applets run in a module of their own over it (the host's third slot):
    StartLibraryApplet passes its parameter, the bytes of the memory block it names and the capture
    request it sent before; the application stands still, and when the applet ends its block gets the
    applet's bytes back and the parameter comes as WakeupByExit (10). Without that module here (or with
    HOME_KEYBOARD_TEXT, for unattended runs of the keyboard), it ends at once as before."""
    edit("hle/apt.cpp",
         ('#include "memory.h"\n\n#include <algorithm>\n',
          '#include "memory.h"\n#include "module_api.h"\n\n#include <algorithm>\n#include <cstdlib>\n#include <functional>\n'),
         ("    std::vector<uint8_t> parameter_data;\n",
          "    std::vector<uint8_t> parameter_data;\n"
          "    std::vector<uint8_t> capture_request; // the last Request's (CaptureBufferInfo)\n"
          "    std::shared_ptr<kernel::SharedMemory> library_block; // the running library applet's\n"),
         ("        case 0x0016: // PreloadLibraryApplet(app id)\n",
          """        case 0x0040: { // SendCaptureBufferInfo(size, info): where its screens go, for the applet
            const uint32_t n = std::min<uint32_t>(req.arg(0), 0x40);
            capture_request.assign(mem::ptr(req.in[3]), mem::ptr(req.in[3]) + n);
            req.reply(1, 0);
            break;
        }
        case 0x0017: // FinishPreloadingLibraryApplet(app id)
            req.reply(1, 0);
            break;
        case 0x0016: // PreloadLibraryApplet(app id)
"""),
         ("                parameter_object = block;\n                parameter_data = std::move(data);\n",
          "                parameter_object = block;\n                capture_request = data;\n"
          "                parameter_data = std::move(data);\n"),
         ("""            LOG("apt: StartLibraryApplet(%#x, %#x bytes: %s): not available", req.arg(0), size,
                hex(data.data(), std::min<uint32_t>(size, 0x80)).c_str());
""", """            const bool unattended = req.arg(0) == 0x401 && std::getenv("HOME_KEYBOARD_TEXT");
            if (apt_library_applet && !unattended) {
                auto block = kernel::get<kernel::SharedMemory>(req.in[4]);
                LibraryApplet start{};
                start.app = req.arg(0), start.caller = APPID_APPLICATION;
                start.parameter = data.data(), start.parameter_size = data.size();
                if (block && block->mapped && block->address)
                    start.block = mem::ptr(block->address), start.block_size = block->size;
                start.capture_info = capture_request.data(), start.capture_info_size = capture_request.size();
                if (apt_library_applet(start)) {
                    LOG("apt: StartLibraryApplet(%#x, %#x bytes, block %#x bytes): it runs over the application",
                        req.arg(0), size, start.block ? block->size : 0);
                    library_block = block;
                    req.reply(1, 0);
                    break;
                }
            }
            LOG("apt: StartLibraryApplet(%#x, %#x bytes: %s): not available", req.arg(0), size,
                hex(data.data(), std::min<uint32_t>(size, 0x80)).c_str());
"""),
         ("// back from the HOME Menu, if the application went there by itself\nbool apt_back_from_home() {",
          """// the library applet over the application has ended (host thread): its block and its parameter
void apt_library_result(const LibraryApplet *result) {
    if (!application_apt) return;
    std::unique_lock lk(kernel::k().lock);
    Apt &a = *application_apt;
    if (a.library_block && a.library_block->mapped && result->block)
        std::memcpy(mem::ptr(a.library_block->address), result->block,
                    std::min<size_t>(result->block_size, a.library_block->size));
    LOG("apt: library applet %#x has ended (%zu bytes back)", a.library_applet, result->parameter_size);
    a.send_parameter({a.library_applet, 10, 0}); // WakeupByExit
    a.parameter_data.assign(result->parameter, result->parameter + result->parameter_size);
    a.parameter_object = a.library_block;
    a.library_block.reset();
    a.library_applet = 0;
}

// back from the HOME Menu, if the application went there by itself
bool apt_back_from_home() {"""))
    edit("hle/apt.cpp",
         ("std::function<void()> apt_jump_home;\n",
          "std::function<void()> apt_jump_home;\n"
          "// a library applet over the application: true if the host runs it (title_program.cpp)\n"
          "std::function<bool(const LibraryApplet &)> apt_library_applet;\n"))


def strip_columns(edit):
    # The Internet Browser draws both screens into one 480x400 buffer and sends the top screen from
    # half a strip in (0x1f381e00 of 0x1f380000): in tiled memory (8-line strips of 8x8 tiles) an
    # address inside a strip starts a column further in (here 240), not a line. Only whole strips were
    # taken, so that transfer went through guest memory: a readback of the whole buffer every frame
    # (~360 ms a second). Now the copy starts at that column.
    edit("video/gpu/gpu.cpp",
         ("    uint32_t first_row = 0, rows = 0; // of a surface that starts earlier; 0 rows: all of it\n",
          "    uint32_t first_row = 0, rows = 0; // of a surface that starts earlier; 0 rows: all of it\n"
          "    uint32_t first_col = 0; // and the column (an address inside an 8-line strip)\n"),
         ("""            if (s->depth || s->margin || s->width != in_w || p <= s->addr || p >= s->addr + s->bytes() ||
                (p - s->addr) % (row * 8) || (flags >> 24 & 3))
                continue;
            first_row = (p - s->addr) / row;
            if (first_row + out_h > s->height) continue;
            if (!src || s->last_used >= src->last_used) src = s.get(), rows = out_h;
""", """            if (s->depth || s->margin || s->width != in_w || p <= s->addr || p >= s->addr + s->bytes() ||
                (flags >> 24 & 3))
                continue;
            const uint32_t strip = row * 8, within = (p - s->addr) % strip, tile = 64 * s->bpp();
            if (within % tile) continue;
            const uint32_t col = within / tile * 8, r = (p - s->addr) / strip * 8;
            if (col && (in_w <= 240 || col + 240 > s->width)) continue;
            if (r + out_h > s->height) continue;
            if (!src || s->last_used >= src->last_used) src = s.get(), rows = out_h, first_row = r, first_col = col;
"""),
         ("        from.texture = src->tex, from.y = first_row * uint32_t(src->scale), to.texture = part;\n",
          "        from.texture = src->tex, from.y = first_row * uint32_t(src->scale), to.texture = part;\n"
          "        from.x = first_col * uint32_t(src->scale);\n"))


def lcd_crop(edit):
    """Display transfers stay on the GPU when the buffer is bigger than the LCD or the output is
    16-bit (Nintendo's Virtual Console emulators send RGB5A1: a readback a frame). NSMB2 draws 256x416 and sends it to the LCDs as RGB565 (flags 0x2200; 0x2204 crops the
    bottom to 320 lines): upstream only kept RGBA8/RGB8 transfers of exactly 400 lines on the GPU, so
    every frame went GPU -> guest memory -> CPU (about half of each second). The LCD shows the first
    240 pixels of 400 (320) lines, from where its framebuffer starts: NSMB2's top one is the
    transfer's output + 0x2000 (line 16). lcd_frame learns that line the first time it is asked for an
    address inside a transfer, and the next transfers to it are cut from there. Its bottom screen is
    drawn into the same 256x416 buffer (lines 96-415, transferred from 0x1f0c4000): upstream already
    found those lines; they get the same 240 pixels."""
    edit("video/gpu/gpu.cpp",
         ("""struct LcdFrames {
    SDL_GPUTexture *tex[3] = {};
    int w = 0, h = 0, next = 0, latest = -1;
};""",
          """struct LcdFrames {
    SDL_GPUTexture *tex[3] = {};
    int w = 0, h = 0, next = 0, latest = -1;
    uint32_t line = 0, lines = 0, first = 0; // a transfer bigger than the LCD: bytes a line, its lines, the first shown
};"""),
         ("    bool top = in_h == 400;\n",
          "    bool top = in_h == 400 || (in_h > 400 && out_h >= 400 && in_w >= 240);\n"),
         # WarioWare Gold draws both screens in the same memory: the upper one with 400 lines and, once sent, the
         # lower one over it with 320, sent as the first 320 of 400: the picture is the last one drawn there
         ("    uint32_t first_row = 0, rows = 0; // of a surface that starts earlier; 0 rows: all of it\n",
          "    if (src && out_h < in_h && !(flags >> 24 & 3))\n"
          "        for (auto &s : surfaces)\n"
          "            if (!s->depth && s->drawn && s->addr == p && s->width == in_w && s->height >= out_h && s->height < in_h &&\n"
          "                (!src->drawn || s->drawn_at > src->drawn_at))\n"
          "                src = s.get();\n"
          "    uint32_t first_row = 0, rows = 0; // of a surface that starts earlier; 0 rows: all of it\n"),
         ("""    // the LCDs take linear RGB output; other transfers (into textures) go through guest memory
    bool to_lcd = !(flags & 2) && !(flags & 0x20) && (((flags >> 12) & 7) <= 1);""",
          """    // a buffer bigger than the LCD: 240 pixels of 400 (or out_h) lines, from the line its LCD starts at
    uint32_t cols = 0, line_bytes = 0, all_lines = 0;
    if (src && rows && !src->margin && in_w > 240 && !(flags >> 24 & 3)) // lines further into a bigger buffer
        cols = 240;
    else if (src && !src->margin && !rows && src->width == in_w && !(flags >> 24 & 3) && (in_w > 240 || in_h > 400 || out_h < in_h)) {
        all_lines = std::min(std::min(in_h, out_h), src->height);
        line_bytes = out_w * fb_bpp((flags >> 12) & 7);
        SDL_LockMutex(lcd_lock);
        auto known = lcd.find(out);
        first_row = known != lcd.end() && known->second.first < all_lines ? known->second.first : 0;
        SDL_UnlockMutex(lcd_lock);
        cols = std::min(in_w, 240u);
        rows = std::min(all_lines - first_row, 400u);
    }
    // the LCDs take linear RGB output; other transfers (into textures) go through guest memory
    // (a screen has 400 or 320 lines: Nintendo 3DS Camera sends 480x240 ones to compress with the CPU)
    bool to_lcd = !(flags & 2) && !(flags & 0x20) && (((flags >> 12) & 7) <= 4) &&
                  (out_h >> ((flags >> 24 & 3) == 2 ? 1 : 0)) >= 320;"""),
         ("int w = int((rows ? rows * uint32_t(src->scale) : src->th) >> vs), h = int(src->tw >> hs);",
          "const uint32_t tex_w = cols ? cols * uint32_t(src->scale) : src->tw;\n"
          "    int w = int((rows ? rows * uint32_t(src->scale) : src->th) >> vs), h = int(tex_w >> hs);"),
         ("        f.w = w, f.h = h, f.latest = -1;\n    }\n",
          "        f.w = w, f.h = h, f.latest = -1;\n    }\n    f.line = line_bytes, f.lines = all_lines;\n"),
         ("    bool queue = top && interp_on;", "    bool queue = top && interp_on && !cols;"),
         ("        if (!part_texture || part_tw != src->tw || part_th != part_h) {",
          "        if (!part_texture || part_tw != tex_w || part_th != part_h) {"),
         ("            part_tw = src->tw, part_th = part_h;", "            part_tw = tex_w, part_th = part_h;"),
         ("        SDL_CopyGPUTextureToTexture(copy, &from, &to, src->tw, part_h, 1, false);",
          "        SDL_CopyGPUTextureToTexture(copy, &from, &to, tex_w, part_h, 1, false);"),
         ("BlitUniforms u{{float(w), float(h), float(src->tw), float(part ? part_h : src->th)}",
          "BlitUniforms u{{float(w), float(h), float(part ? tex_w : src->tw), float(part ? part_h : src->th)}"),
         ("""    auto it = lcd.find(addr);
    if (it != lcd.end() && it->second.latest >= 0) {
        t = it->second.tex[it->second.latest];
        *width = it->second.w, *height = it->second.h;
    }""",
          """    auto it = lcd.find(addr);
    if (it == lcd.end()) // inside a transfer bigger than the LCD: its frames start there from now on
        for (auto e = lcd.begin(); e != lcd.end() && e->first < addr; ++e) {
            LcdFrames &f = e->second;
            if (!f.line || addr >= e->first + f.line * f.lines || (addr - e->first) % f.line) continue;
            f.first = (addr - e->first) / f.line;
            it = e;
        }
    if (it != lcd.end() && it->second.latest >= 0) {
        t = it->second.tex[it->second.latest];
        *width = it->second.w, *height = it->second.h;
    }"""))
    edit("hle/gsp.cpp",
         ("            if ((c[3] >> 16) == 400) frames_rendered++;",
          "            if ((c[3] >> 16) >= 400 && (c[4] >> 16) >= 400) frames_rendered++;"))


def fast_calls(edit):
    """Every recompiled function starts with RECOMP_ENTER. With RECOMP_TRACE_CALLS it called
    recomp_trace_enter (log.cpp: a per-thread ring of recent calls, then the stop check of ends())
    across the module: a call and a thread-local write on every guest call. Now the check is
    inline, on a plain global that kernel::stop sets with guest_stop; the ring of recent calls comes
    back with -DHOME_TRACE_CALLS=ON (home_menu/CMakeLists.txt). Always the GPU renderer: settings
    with gpu_renderer=0 are ignored unless HOME_SOFTWARE_RENDERER=1 (to compare when debugging)."""
    edit("../include/recomp.h",
         ("""#ifdef RECOMP_TRACE_CALLS
void recomp_trace_enter(const Ctx *ctx, uint32_t addr);
#define RECOMP_ENTER(ctx, addr) recomp_trace_enter(ctx, addr)
#else""",
          """void recomp_trace_enter(const Ctx *ctx, uint32_t addr);
#ifdef RECOMP_TRACE_CALLS
#define RECOMP_ENTER(ctx, addr) recomp_trace_enter(ctx, addr)
#elif defined(RECOMP_STOP_CHECK)
/* set when the kernel stops: the next function entered ends its thread (recomp_trace_enter) */
extern volatile int recomp_stop_flag;
#define RECOMP_ENTER(ctx, addr) do { if (__builtin_expect(recomp_stop_flag, 0)) recomp_trace_enter(ctx, addr); } while (0)
#else"""))
    edit("log.cpp",
         ('extern "C" void recomp_trace_enter(const Ctx *ctx, uint32_t addr) {',
          'extern "C" volatile int recomp_stop_flag = 0;\n\nextern "C" void recomp_trace_enter(const Ctx *ctx, uint32_t addr) {'))
    edit("kernel/kernel.cpp",
         ("        guest_stop.store(true, std::memory_order_relaxed);\n",
          "        guest_stop.store(true, std::memory_order_relaxed);\n        recomp_stop_flag = 1;\n"),
         ("std::atomic<bool> guest_stop{false};",
          'std::atomic<bool> guest_stop{false};\n}\nextern "C" volatile int recomp_stop_flag;\nnamespace kernel {'))
    edit("frontend/settings.cpp",
         ('        else if (k == "gpu_renderer") gpu_renderer = b;',
          '        else if (k == "gpu_renderer") gpu_renderer = b || !std::getenv("HOME_SOFTWARE_RENDERER");'))


def console_model(edit):
    """The model the programs see (home_menu/console_model.cpp: system_model= / new3ds= in
    userdata/settings.ini): cfg GetSystemModel and GetModelNintendo2DS, APT GetTargetPlatform and
    CheckNew3DS, ptm:sysm CheckNew3DS, and the application memory of the game's ExHeader (a New 3DS
    game asks for 124 or 178 MB; the resource limit reads it from the config page)."""
    edit("hle/service.h",
         ("const ConsoleIdentity &console_identity();\n",
          "const ConsoleIdentity &console_identity();\n"
          "// home_menu/console_model.cpp: cfg's model numbering, and whether it is a New 3DS\n"
          "int system_model();\n"
          "bool new_3ds();\n"))
    edit("hle/cfg.cpp",
         ("""        case 0x0005: { // GetSystemModel: 0 = 3DS
            auto r = req.reply(2, 0);
            r.push(0);""", """        case 0x0005: { // GetSystemModel (home_menu/console_model.cpp)
            auto r = req.reply(2, 0);
            r.push(uint32_t(system_model()));"""),
         ("""        case 0x0006: { // GetModelNintendo2DS: 1 = not a 2DS
            auto r = req.reply(2, 0);
            r.push(1);""", """        case 0x0006: { // GetModelNintendo2DS: 0 = a 2DS
            auto r = req.reply(2, 0);
            r.push(system_model() == 3 ? 0 : 1);"""))
    edit("hle/apt.cpp",
         ("""        case 0x0101: { // GetTargetPlatform -> 0: old 3DS
            auto r = req.reply(2, 0);
            r.push(0);""", """        case 0x0101: { // GetTargetPlatform -> 0: old 3DS, 1: New 3DS
            auto r = req.reply(2, 0);
            r.push(new_3ds() ? 1 : 0);"""),
         ("""        case 0x0102: { // CheckNew3DS -> 0
            auto r = req.reply(2, 0);
            r.push(0);""", """        case 0x0102: { // CheckNew3DS
            auto r = req.reply(2, 0);
            r.push(new_3ds() ? 1 : 0);"""))
    edit("hle/ptm.cpp",
         ("        case 0x0811: reply_u32(req, 1); break; // GetShellStatus (ptm:sysm): lid open\n",
          "        case 0x0811: reply_u32(req, 1); break; // GetShellStatus (ptm:sysm): lid open\n"
          "        case 0x040A: reply_u32(req, new_3ds() ? 1 : 0); break; // CheckNew3DS (ptm:sysm)\n"
          "        case 0x0818: req.reply(1, 0); break; // ConfigureNew3DSCPU (804 MHz, L2): the PC runs at its own speed\n"))
    # the ExHeader's memory modes (ARM11 local capabilities: flag2 at 0x20D, bits 0-3 the New 3DS
    # mode; flag0 at 0x20E, bits 4-7 the Old 3DS mode)
    edit("loader.h",
         ("    int main_priority = 0x30;\n",
          "    int main_priority = 0x30;\n"
          "    uint8_t old_memory_mode = 0, new_memory_mode = 0; // ExHeader system modes\n"))
    edit("loader.cpp",
         ("    g.main_priority = exheader[0x20F];\n",
          "    g.main_priority = exheader[0x20F];\n"
          "    g.new_memory_mode = exheader[0x20D] & 0x0F;\n"
          "    g.old_memory_mode = exheader[0x20E] >> 4;\n"))
    # the resource limit's memory: the application region of the config page (home_menu/module.cpp)
    edit("kernel/svc.cpp",
         ("        case 1: v = current ? k().heap_size + k().linear_used : 0x04000000; break; // commit (memory)\n",
          "        case 1: v = current ? k().heap_size + k().linear_used : mem::read32(mem::CONFIG_PAGE + 0x40); break; // commit (memory)\n"))


def new_3ds_controls(edit):
    """The New 3DS's C-stick, ZL and ZR: four more controls (the C-stick's directions: T F G H on
    the keyboard, the right stick of a controller), the C-stick in Input, and each HID sample handed to
    ir:rst (home_menu/ir_rst.cpp), where the programs of a New 3DS read them."""
    edit("frontend/settings.h",
         ("    C_CIRCLE_UP, C_CIRCLE_DOWN, C_CIRCLE_LEFT, C_CIRCLE_RIGHT, CONTROL_COUNT\n",
          "    C_CIRCLE_UP, C_CIRCLE_DOWN, C_CIRCLE_LEFT, C_CIRCLE_RIGHT,\n"
          "    C_CSTICK_UP, C_CSTICK_DOWN, C_CSTICK_LEFT, C_CSTICK_RIGHT, CONTROL_COUNT\n"))
    edit("frontend/settings.cpp",
         ("""    {"circle_right", "Circle Pad Right", 0},
""", """    {"circle_right", "Circle Pad Right", 0},
    {"cstick_up", "C-Stick Up", 0},
    {"cstick_down", "C-Stick Down", 0},
    {"cstick_left", "C-Stick Left", 0},
    {"cstick_right", "C-Stick Right", 0},
"""),
         ("""        SDL_SCANCODE_W,      SDL_SCANCODE_S,         SDL_SCANCODE_A,    SDL_SCANCODE_D,
    };""", """        SDL_SCANCODE_W,      SDL_SCANCODE_S,         SDL_SCANCODE_A,    SDL_SCANCODE_D,
        SDL_SCANCODE_T,      SDL_SCANCODE_G,         SDL_SCANCODE_F,    SDL_SCANCODE_H,
    };"""),
         ("""        PAD_NONE,                     PAD_NONE,                     PAD_NONE,
    };""", """        PAD_NONE,                     PAD_NONE,                     PAD_NONE,
        PAD_NONE,                     PAD_NONE,                     PAD_NONE,                     PAD_NONE,
    };"""))
    edit("frontend/frontend.h",
         ("    int16_t circle_x = 0, circle_y = 0; // about +-156 at full tilt\n",
          "    int16_t circle_x = 0, circle_y = 0; // about +-156 at full tilt\n"
          "    int16_t cstick_x = 0, cstick_y = 0; // the New 3DS's C-stick, the same scale\n"))
    edit("frontend/sdl.cpp",
         ("""uint32_t keyboard_buttons(const bool *k, int16_t &cx, int16_t &cy) {
    const Settings &s = settings();
    uint32_t b = 0;
    bool dir[4] = {};""", """// the C-stick of this sample (keyboard_buttons and gamepad_buttons)
int16_t cstick_now_x = 0, cstick_now_y = 0;

void cstick_from(const bool *dir) {
    const int x = (dir[7] ? 1 : 0) - (dir[6] ? 1 : 0), y = (dir[4] ? 1 : 0) - (dir[5] ? 1 : 0);
    if (x || y) cstick_now_x = int16_t(x * CIRCLE_MAX), cstick_now_y = int16_t(y * CIRCLE_MAX);
}

uint32_t keyboard_buttons(const bool *k, int16_t &cx, int16_t &cy) {
    const Settings &s = settings();
    uint32_t b = 0;
    bool dir[8] = {};"""),
         ("""    int x = (dir[3] ? 1 : 0) - (dir[2] ? 1 : 0), y = (dir[0] ? 1 : 0) - (dir[1] ? 1 : 0);
    if (x || y) cx = int16_t(x * CIRCLE_MAX), cy = int16_t(y * CIRCLE_MAX);
    return b;
}

bool pad_pressed""", """    int x = (dir[3] ? 1 : 0) - (dir[2] ? 1 : 0), y = (dir[0] ? 1 : 0) - (dir[1] ? 1 : 0);
    if (x || y) cx = int16_t(x * CIRCLE_MAX), cy = int16_t(y * CIRCLE_MAX);
    cstick_from(dir);
    return b;
}

bool pad_pressed"""),
         ("""uint32_t gamepad_buttons(SDL_Gamepad *g, int16_t &cx, int16_t &cy) {
    const Settings &s = settings();
    uint32_t b = 0;
    bool dir[4] = {};""", """// the buttons chosen in Settings, on the port's page (set_buttons in host_main.cpp): read again when they change
void controls_changed() {
    static Sint64 seen = 0;
    const Sint64 now = SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.controls", 0);
    if (now == seen) return;
    seen = now;
    Settings chosen;
    chosen.load();
    std::copy(std::begin(chosen.keys), std::end(chosen.keys), settings().keys);
    std::copy(std::begin(chosen.pad), std::end(chosen.pad), settings().pad);
    LOG("controls: read again, A is %s", SDL_GetScancodeName(SDL_Scancode(settings().keys[C_A])));
}

uint32_t gamepad_buttons(SDL_Gamepad *g, int16_t &cx, int16_t &cy) {
    static const Settings first; // the phone's buttons already are the console's
    const Settings &s = SDL_IsJoystickVirtual(SDL_GetGamepadID(g)) ? first : settings();
    uint32_t b = 0;
    bool dir[8] = {};"""),
         ("""        cy = int16_t(-ay * CIRCLE_MAX / 32767);
    }
""", """        cy = int16_t(-ay * CIRCLE_MAX / 32767);
    }
    // the right stick is the C-stick
    const int rx = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX), ry = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY);
    if (std::abs(rx) > DEADZONE || std::abs(ry) > DEADZONE) {
        cstick_now_x = int16_t(rx * CIRCLE_MAX / 32767);
        cstick_now_y = int16_t(-ry * CIRCLE_MAX / 32767);
    }
    cstick_from(dir);
"""),
         ("""        in.buttons = frontend::event_hook ? 0 : keyboard_buttons(SDL_GetKeyboardState(nullptr), in.circle_x, in.circle_y);
        for (SDL_Gamepad *g : pads) in.buttons |= gamepad_buttons(g, in.circle_x, in.circle_y);
""", """        cstick_now_x = cstick_now_y = 0;
        in.buttons = frontend::event_hook ? 0 : keyboard_buttons(SDL_GetKeyboardState(nullptr), in.circle_x, in.circle_y);
        for (SDL_Gamepad *g : pads) in.buttons |= gamepad_buttons(g, in.circle_x, in.circle_y);
        in.cstick_x = cstick_now_x, in.cstick_y = cstick_now_y;
"""))
    # the 3D slider is in the pad section too (3dbrew, HID Shared Memory, +0x18), and that is where System
    # Settings looks: the same value as the shared page's (stereo_mode)
    edit("hle/hid.cpp",
         ("        write32(PAD + 0x1C, in.buttons);\n",
          "        std::memcpy(mem::ptr(shared->address + PAD + 0x18), mem::ptr(mem::SHARED_PAGE + 0x80), 4); // the 3D slider\n"
          "        write32(PAD + 0x1C, in.buttons);\n"))
    edit("hle/hid.cpp",
         ("namespace hle {\nnamespace {\n",
          "namespace hle {\n"
          "// each sample, for ir:rst (home_menu/ir_rst.cpp): buttons, C-stick, ticks (kernel lock held)\n"
          "void (*ir_rst_sample)(uint32_t buttons, int16_t cstick_x, int16_t cstick_y, uint64_t ticks) = nullptr;\n"
          "namespace {\n"),
         ("""        pad0->signal();
        pad1->signal();
""", """        pad0->signal();
        pad1->signal();
        if (ir_rst_sample) ir_rst_sample(in.buttons, in.cstick_x, in.cstick_y, now);
"""))

def country_codes(edit):
    """cfg 0x0009 GetCountryCodeString (country id -> two letters) and 0x000A GetCountryCodeID (the
    reverse), and cfg:s 0x0404/0x0405 (the friend code seed: LocalFriendCodeSeed_B in the identity
    folder, identity_dir= in userdata/settings.ini or system_dumps/identity next to dist; seed at
    0x108). The eShop asks for them when it starts."""
    edit("hle/cfg.cpp",
         ('#include "service.h"\n', '#include "service.h"\n#include "places.h"\n'),
         ("""        case 0x0005: { // GetSystemModel: 0 = 3DS""",
          """        case 0x0008: { // TranslateCountryInfo(country info, direction) -> country info: as it came
            // (the few regions it renames aren't documented here; zeros would be "no country")
            const uint32_t info = req.arg(0);
            auto r = req.reply(2, 0);
            r.push(info);
            break;
        }
        case 0x0009: { // GetCountryCodeString(id) -> two letters (0 and an error if unknown)
            const char *code = country_code(req.arg(0) & 0xFFFF);
            auto r = req.reply(2, 0, code ? kernel::RESULT_OK : 0xD8A103F9);
            r.push(code ? uint32_t(uint8_t(code[0])) | uint32_t(uint8_t(code[1])) << 8 : 0);
            break;
        }
        case 0x000A: { // GetCountryCodeID(two letters) -> id
            const uint32_t w = req.arg(0) & 0xFFFF;
            uint32_t id = 0;
            for (uint32_t i = 1; i < 256 && !id; i++)
                if (const char *c = country_code(i); c && (uint32_t(uint8_t(c[0])) | uint32_t(uint8_t(c[1])) << 8) == w) id = i;
            auto r = req.reply(2, 0, id ? kernel::RESULT_OK : 0xD8A103F9);
            r.push(id);
            break;
        }
        case 0x0404:   // GetLocalFriendCodeSeedData(size; buffer)
        case 0x0405: { // GetLocalFriendCodeSeed -> u64
            const std::vector<uint8_t> &lfcs = friend_code_seed();
            if (req.id() == 0x0405) {
                uint64_t seed = 0;
                if (lfcs.size() >= 0x110) std::memcpy(&seed, lfcs.data() + 0x108, 8);
                auto r = req.reply(3, 0, lfcs.size() >= 0x110 ? kernel::RESULT_OK : 0xC8A103F9);
                r.push(uint32_t(seed));
                r.push(uint32_t(seed >> 32));
            } else {
                const uint32_t size = std::min<uint32_t>(req.arg(0), uint32_t(lfcs.size()));
                if (size) std::memcpy(mem::ptr(req.in[3]), lfcs.data(), size);
                auto r = req.reply(1, 2, lfcs.empty() ? 0xC8A103F9 : kernel::RESULT_OK);
                r.push(req.in[2]);
                r.push(req.in[3]);
            }
            break;
        }
        case 0x0005: { // GetSystemModel: 0 = 3DS"""),
         ("""// a European console's country for its language: one where that language is spoken""",
          """// the console's country ids and their two letters (3dbrew, Country Code List)
const char *country_code(uint32_t id) {
    static const std::map<uint32_t, const char *> codes = {
        {1, "JP"}, {8, "AI"}, {9, "AG"}, {10, "AR"}, {11, "AW"}, {12, "BS"}, {13, "BB"}, {14, "BZ"}, {15, "BO"},
        {16, "BR"}, {17, "VG"}, {18, "CA"}, {19, "KY"}, {20, "CL"}, {21, "CO"}, {22, "CR"}, {23, "DM"}, {24, "DO"},
        {25, "EC"}, {26, "SV"}, {27, "GF"}, {28, "GD"}, {29, "GP"}, {30, "GT"}, {31, "GY"}, {32, "HT"}, {33, "HN"},
        {34, "JM"}, {35, "MQ"}, {36, "MX"}, {37, "MS"}, {38, "AN"}, {39, "NI"}, {40, "PA"}, {41, "PY"}, {42, "PE"},
        {43, "KN"}, {44, "LC"}, {45, "VC"}, {46, "SR"}, {47, "TT"}, {48, "TC"}, {49, "US"}, {50, "UY"}, {51, "VI"},
        {52, "VE"}, {64, "AL"}, {65, "AU"}, {66, "AT"}, {67, "BE"}, {68, "BA"}, {69, "BW"}, {70, "BG"}, {71, "HR"},
        {72, "CY"}, {73, "CZ"}, {74, "DK"}, {75, "EE"}, {76, "FI"}, {77, "FR"}, {78, "DE"}, {79, "GR"}, {80, "HU"},
        {81, "IS"}, {82, "IE"}, {83, "IT"}, {84, "LV"}, {85, "LS"}, {86, "LI"}, {87, "LT"}, {88, "LU"}, {89, "MK"},
        {90, "MT"}, {91, "ME"}, {92, "MZ"}, {93, "NA"}, {94, "NL"}, {95, "NZ"}, {96, "NO"}, {97, "PL"}, {98, "PT"},
        {99, "RO"}, {100, "RU"}, {101, "RS"}, {102, "SK"}, {103, "SI"}, {104, "ZA"}, {105, "ES"}, {106, "SZ"},
        {107, "SE"}, {108, "CH"}, {109, "TR"}, {110, "GB"}, {111, "ZM"}, {112, "ZW"}, {113, "AZ"}, {114, "MR"},
        {115, "ML"}, {116, "NE"}, {117, "TD"}, {118, "SD"}, {119, "ER"}, {120, "DJ"}, {121, "SO"}, {128, "TW"},
        {136, "KR"}, {144, "HK"}, {145, "MO"}, {152, "ID"}, {153, "SG"}, {154, "TH"}, {155, "PH"}, {156, "MY"},
        {160, "CN"}, {168, "AE"}, {169, "IN"}, {170, "EG"}, {171, "OM"}, {172, "QA"}, {173, "KW"}, {174, "SA"},
        {175, "SY"}, {176, "BH"}, {177, "JO"}, {184, "SM"}, {185, "VA"}, {186, "BM"}};
    const auto it = codes.find(id);
    return it == codes.end() ? nullptr : it->second;
}

// LocalFriendCodeSeed_B from the identity folder (identity_dir= in userdata/settings.ini, or
// system_dumps/identity next to dist), as the friends module reads it
const std::vector<uint8_t> &friend_code_seed() {
    static const std::vector<uint8_t> data = [] {
        const char *base = SDL_GetBasePath();
        const auto program = std::filesystem::u8path(base ? base : ".");
        auto folder = places::identity();
        std::ifstream ini(program / "userdata" / "settings.ini");
        for (std::string line; std::getline(ini, line);) {
            while (!line.empty() && (line.back() == '\\r' || line.back() == ' ')) line.pop_back();
            if (line.rfind("identity_dir=", 0) == 0 && line.size() > 13) folder = std::filesystem::u8path(line.substr(13));
        }
        std::ifstream f(folder / "LocalFriendCodeSeed_B", std::ios::binary);
        return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }();
    return data;
}

// a European console's country for its language: one where that language is spoken"""),
         ("const ConsoleIdentity &console_identity() {",
          """// the two letters of a country id (act: X-Nintendo-Country), null if unknown
const char *country_letters(uint32_t id) { return country_code(id); }

const ConsoleIdentity &console_identity() {"""))


def preemption(edit):
    """The scheduler hands the CPU over at SVCs; on the console a thread made ready by an interrupt
    or a timer takes it at once if it has priority. Face Raiders waits for its camera threads (0x2d)
    in a loop that sleeps 10 us at a time, and the SDK sleeps that little in a CPU loop without a SVC
    (0x29d24c -> 0x1e8f24): its main thread (0x30) never gave the CPU up and the game stood still on
    a white screen. Now when a thread is made ready with priority over the running one, the stop
    check at the entry of every recompiled function (fast_calls) also fires, and the running thread
    hands the CPU over there (maybe_preempt), as it would at its next SVC."""
    edit("kernel/kernel.cpp",
         ("[[noreturn]] void end_guest_thread() { throw host::Ended{}; }",
          """[[noreturn]] void end_guest_thread() { throw host::Ended{}; }

// a thread with priority over the running one is ready: it gets the CPU at the next guest call
std::atomic<bool> preempt_wanted{false};
void request_preemption() {
    preempt_wanted.store(true, std::memory_order_relaxed);
    recomp_stop_flag = 1;
}
// from a guest thread, at the entry of a recompiled function (log.cpp: recomp_trace_enter)
void preempt_from_guest() {
    if (!preempt_wanted.load(std::memory_order_relaxed)) return;
    if (!guest_stop.load(std::memory_order_relaxed)) recomp_stop_flag = 0; // before taking the request
    if (!preempt_wanted.exchange(false, std::memory_order_relaxed)) return;
    std::unique_lock lk(k().lock);
    check_stopping();
    maybe_preempt(lk);
}"""),
         ("""    if (!k().current) switch_to(pick_next());
}

void block_current""",
          """    if (!k().current) switch_to(pick_next());
    else if (t->priority < k().current->priority) request_preemption();
}

void block_current"""))
    edit("log.cpp",
         ("[[noreturn]] void end_guest_thread();\n}\n", "[[noreturn]] void end_guest_thread();\nvoid preempt_from_guest();\n}\n"),
         ("""    if (kernel::guest_stop.load(std::memory_order_relaxed)) [[unlikely]]
        kernel::end_guest_thread();
""",
          """    if (kernel::guest_stop.load(std::memory_order_relaxed)) [[unlikely]]
        kernel::end_guest_thread();
    kernel::preempt_from_guest();
"""))


def memory(edit):
    # ControlMemory MAP/UNMAP (the menu's thread stacks): the source can't be used while it is
    # mapped elsewhere, so its contents move there and back
    edit("kernel/svc.cpp",
         ("MEMOP_PROTECT = 6; // MAP (4) / UNMAP (5) not supported",
          "MEMOP_MAP = 4, MEMOP_UNMAP = 5, MEMOP_PROTECT = 6;"),
         ("    case MEMOP_PROTECT:\n",
          '''    case MEMOP_MAP: // addr1's pages at addr0
        mem::commit(addr0, size);
        std::memcpy(mem::ptr(addr0), mem::ptr(c->r[2]), size);
        kk.regions[addr0] = {size, perm, MEMSTATE_PRIVATE};
        LOG("[svc] ControlMemory map %08x+%08x at %08x", c->r[2], size, addr0);
        c->r[1] = addr0;
        return RESULT_OK;
    case MEMOP_UNMAP:
        std::memcpy(mem::ptr(c->r[2]), mem::ptr(addr0), size);
        mem::decommit(addr0, size);
        kk.regions.erase(addr0);
        LOG("[svc] ControlMemory unmap %08x+%08x from %08x", c->r[2], size, addr0);
        c->r[1] = addr0;
        return RESULT_OK;
    case MEMOP_PROTECT:
'''))


def ends(edit):
    stoppable(edit)
    # and the frontend in steps, every end told to the host
    source = edit.read("frontend/sdl.cpp")
    source = exits(session(source, "    for (;;) {\n        SDL_Event e;\n        while (SDL_PollEvent(&e)) {\n",
                           "start, cli_dump, false, false"))
    (edit.src / "frontend/sdl.cpp").write_text(source, encoding="utf-8")
    for name, change in (("frontend/frontend.h", lambda t: frontend_event_type(frontend_header(t))),
                         ("kernel/kernel.cpp", exits), ("kernel/svc.cpp", exits), ("log.cpp", fatal_log)):
        (edit.src / name).write_text(change(edit.read(name)), encoding="utf-8")
    # A guest thread that loops without a SVC never sees the kernel stopping, and stop() joins it
    # forever (Apollo Justice's worker at 0x2250c0, after HOME, Reanudar, HOME and Salir). Every
    # recompiled function starts with RECOMP_ENTER: there it ends as it would in a SVC
    edit("kernel/kernel.cpp",
         ("        stopping = true;\n",
          "        stopping = true;\n        guest_stop.store(true, std::memory_order_relaxed);\n"),
         ("void check_stopping() {", "std::atomic<bool> guest_stop{false};\n\n"
          "[[noreturn]] void end_guest_thread() { throw host::Ended{}; }\n\nvoid check_stopping() {"))
    edit("log.cpp",
         ('#include "recomp.h"\n', '#include "recomp.h"\n\n#include <atomic>\n\n'
          "namespace kernel {\nextern std::atomic<bool> guest_stop;\n[[noreturn]] void end_guest_thread();\n}\n"),
         ("    trace[trace_pos++ % TRACE_LEN] = {addr, ctx->r[14], ctx->r[13]};\n",
          "    trace[trace_pos++ % TRACE_LEN] = {addr, ctx->r[14], ctx->r[13]};\n"
          "    if (kernel::guest_stop.load(std::memory_order_relaxed)) [[unlikely]]\n"
          "        kernel::end_guest_thread();\n"))


def published_screens(edit):
    # An application's module (an installed title, title_program.cpp) gives the host both of its
    # emulated screens, for the HOME Menu's capture when HOME suspends it: the window has them side
    # by side, and its middle mixes them. The menu and its applets don't (their textures would be
    # gone once they are unloaded)
    edit("frontend/sdl.cpp",
         ('#include "split_view.h"\n',
          '#include "split_view.h"\n\nnamespace frontend {\nbool publish_screens = false; // title_program.cpp\n}\n'),
         ("        drawn = true; // the host presents it\n",
          "        if (frontend::publish_screens) {\n"
          '            SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.top_screen", shown[0]);\n'
          '            SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.bottom_screen", shown[1]);\n'
          "        }\n"
          "        drawn = true; // the host presents it\n"),
         ("void stop() {\n    session = Session();\n",
          "void stop() {\n"
          "    if (frontend::publish_screens) {\n"
          '        SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.top_screen", nullptr);\n'
          '        SDL_SetPointerProperty(SDL_GetGlobalProperties(), "home.bottom_screen", nullptr);\n'
          "    }\n"
          "    session = Session();\n"))


def pc_keyboard(edit):
    # A program may take the PC's keyboard for itself (the software keyboard applet types with it,
    # home_menu/swkbd_keys.h): event_hook sees each event first (in event(): SDL's text is only valid
    # until the host's next poll), its keys stop being the console's buttons, and input_hook can touch
    # the screen. The control command "text <string>" types like the keyboard does
    edit("frontend/sdl.cpp",
         ("namespace frontend {\nbool publish_screens = false; // title_program.cpp\n}\n",
          "#include <atomic>\n#include <memory>\n\nnamespace frontend {\nbool publish_screens = false; // title_program.cpp\n"
          "bool (*event_hook)(const SDL_Event &) = nullptr; // swkbd_keys.h\n"
          "void (*input_hook)(Input &) = nullptr;\n"
          "std::atomic<int> touch_frames{0}; // frames shown on the touch screen (swkbd_keys.h holds a tap for some)\n}\n"),
         ("void present(int screen, const uint8_t *rgba, int width, int height) {\n",
          "void present(int screen, const uint8_t *rgba, int width, int height) {\n    if (screen == 1) touch_frames++;\n"),
         ("void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height) {\n",
          "void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height) {\n    if (screen == 1) touch_frames++;\n"),
         ("void event(const SDL_Event &e) { queued_events.push_back(e); }",
          "void event(const SDL_Event &e) {\n"
          "    if (frontend::event_hook && frontend::event_hook(e)) return;\n"
          "    queued_events.push_back(e);\n}"),
         ("        in.buttons = keyboard_buttons(SDL_GetKeyboardState(nullptr), in.circle_x, in.circle_y);",
          "        controls_changed();\n"
          "        in.buttons = frontend::event_hook ? 0 : keyboard_buttons(SDL_GetKeyboardState(nullptr), in.circle_x, in.circle_y);"),
         ("    control.apply(in);\n", "    control.apply(in);\n    if (frontend::input_hook) frontend::input_hook(in);\n"),
         ('            } else if (w == "log") {',
          '            } else if (w == "text" && line.size() > 5) {\n'
          "                static std::vector<std::unique_ptr<std::string>> texts; // the events point at them\n"
          "                texts.push_back(std::make_unique<std::string>(line.substr(5)));\n"
          "                SDL_Event event{};\n"
          "                event.type = SDL_EVENT_TEXT_INPUT;\n"
          "                event.text.text = texts.back()->c_str();\n"
          '                LOG("control: text %s", event.text.text);\n'
          "                SDL_PushEvent(&event);\n"
          '            } else if (w == "log") {'),
         ("    session = Session();\n    queued_events.clear();\n",
          "    if (frontend::event_hook)\n"
          "        if (SDL_Window *w = host::config().window) SDL_StopTextInput(w);\n"
          "    frontend::event_hook = nullptr, frontend::input_hook = nullptr;\n"
          "    session = Session();\n    queued_events.clear();\n"))


def missing_code(edit):
    # A jump to code that wasn't recompiled: before the program ends, kernel::missing_code (an
    # installed title's module.cpp) writes it down, and the title is recompiled with it
    edit("kernel/kernel.cpp",
         ("extern \"C\" {\n\nvoid recomp_call_indirect(Ctx *ctx, uint32_t target) {\n    RecompFn fn = kernel::lookup(target);\n    if (!fn)\n",
          "namespace kernel {\nvoid (*missing_code)(uint32_t target, uint32_t lr) = nullptr; // home_menu/module.cpp\n}\n\n"
          "extern \"C\" {\n\nvoid recomp_call_indirect(Ctx *ctx, uint32_t target) {\n    RecompFn fn = kernel::lookup(target);\n"
          "    if (!fn && kernel::missing_code) kernel::missing_code(target, ctx->r[14]);\n    if (!fn)\n"))




def import_veneers(edit):
    # A program with CRO modules (the Internet Browser) calls their functions through veneers of its
    # own, `ldr pc, [pc, #-4]` + the address, which ldr:ro writes when it loads the module: recompiled,
    # a call to one is an indirect call to the veneer itself. It goes on to the address there now.
    edit("kernel/kernel.cpp",
         ("void recomp_call_indirect(Ctx *ctx, uint32_t target) {\n    RecompFn fn = kernel::lookup(target);\n",
          "void recomp_call_indirect(Ctx *ctx, uint32_t target) {\n    RecompFn fn = kernel::lookup(target);\n"
          "    for (int hops = 0; !fn && hops < 4 && !(target & 3) && mem::is_committed(target) &&\n"
          "                       mem::is_committed(target + 4) && rd32(target) == 0xE51FF004u && rd32(target + 4);\n"
          "         hops++) {\n"
          "        target = rd32(target + 4);\n"
          "        fn = kernel::lookup(target);\n"
          "    }\n"))


def retail_unit(edit):
    # UNITINFO (config page +0x14): bit 0 set on retail consoles, clear on development units.
    # Programs read it: the UDS library builds the local communication id with 0x10 on a retail
    # console and 0x90 on a development one (Mario Kart 7, 0x229fd0), so with 0 the PC hosted and
    # searched for networks that a real 3DS never sees.
    edit("kernel/kernel.cpp",
         ("    mem::write32(mem::CONFIG_PAGE + 0x40, 0x04000000); // APPMEMALLOC: 64 MiB application region\n",
          """    mem::write32(mem::CONFIG_PAGE + 0x40, 0x04000000); // APPMEMALLOC: 64 MiB application region
    *mem::ptr(mem::CONFIG_PAGE + 0x14) = 1;             // UNITINFO: a retail console
"""))


def process_info(edit):
    # svcGetProcessInfo (0x29) on this process: what it uses (types 0 and 2: its code, heap and linear
    # memory; Mario Kart 7 asks when it reads a local group) and type 20, the offset from linear
    # addresses to physical ones. Anything else: invalid
    edit("kernel/svc.cpp",
         ("    case 0x22: return arbitrate(lk, c);\n",
          """    case 0x22: return arbitrate(lk, c);
    case 0x29: { // GetProcessInfo(process, type) -> s64 in r1:r2
        int64_t v = 0;
        switch (c->r[2]) {
        case 0: case 2: v = int64_t(k().heap_size) + k().linear_used + 0x800000; break;
        case 1: case 3: v = 0; break;
        case 20: v = int64_t(0x20000000) - int64_t(mem::LINEAR_BASE); break;
        default: return 0xD8E007ED;
        }
        c->r[1] = uint32_t(uint64_t(v));
        c->r[2] = uint32_t(uint64_t(v) >> 32);
        return RESULT_OK;
    }
"""))

def kernel_completeness(edit):
    # Any game, not only the ones tried: the SVCs found in the code of the games, system apps and applets
    # that the runtime lacked (3dbrew, SVC list), and what the console's kernel does with the rest: an
    # unknown SVC, ControlMemory operation or arbitration type returns an error to the program (logged
    # once each) instead of ending it
    edit("kernel/svc.cpp",
         ("    case MEMOP_PROTECT:\n        c->r[1] = addr0;\n        return RESULT_OK;\n    default:\n"
          "        fatal(\"ControlMemory op %#x (addr0=%08x addr1=%08x size=%08x) not implemented\", op, addr0, c->r[2], size);\n",
          "    case MEMOP_PROTECT:\n        c->r[1] = addr0;\n        return RESULT_OK;\n"
          "    case 2: // RESERVE: nothing to do here (the pages are committed when used)\n"
          "        c->r[1] = addr0;\n        return RESULT_OK;\n    default:\n"
          "        LOG(\"[svc] ControlMemory op %#x (addr0=%08x addr1=%08x size=%08x) is not supported: invalid combination\", op, addr0, c->r[2], size);\n"
          "        return 0xE0E01BEE;\n"),
         ("    default:\n        fatal(\"ArbitrateAddress type %u\", type);\n",
          "    default:\n        LOG(\"[svc] ArbitrateAddress type %u: invalid\", type);\n        return 0xD8E093ED;\n"),
         ("    case 0x22: return arbitrate(lk, c);\n",
          """    case 0x22: return arbitrate(lk, c);
    case 0x06: // GetProcessIdealProcessor(process) -> r1: the application's, core 0
        c->r[1] = 0;
        return RESULT_OK;
    case 0x11: // GetCurrentProcessorNumber -> r0 (not a result)
        return 0;
    case 0x30: // SetResourceLimitValues(limit, names, values, count): the limits stay the system's
        return RESULT_OK;
    case 0x33: // OpenProcess(id) -> r1: this process (the only one here)
        c->r[1] = 0xFFFF8001;
        return RESULT_OK;
"""),
         ("    default:\n        fatal(\"unimplemented svc 0x%02x at %08x (r0=%08x r1=%08x r2=%08x r3=%08x lr=%08x)\", svc, addr, c->r[0], c->r[1],\n"
          "              c->r[2], c->r[3], c->r[14]);\n",
          "    default: {\n"
          "        static std::atomic<uint64_t> told[4];\n"
          "        if (!(told[svc >> 6].fetch_or(uint64_t(1) << (svc & 63)) & (uint64_t(1) << (svc & 63))))\n"
          "            LOG(\"[svc] unknown svc 0x%02x at %08x (r0=%08x r1=%08x r2=%08x r3=%08x lr=%08x): not implemented\", svc, addr,\n"
          "                c->r[0], c->r[1], c->r[2], c->r[3], c->r[14]);\n"
          "        return 0xF8C007F4;\n"
          "    }\n"))

def texture_mipmaps(edit):
    # Mipmaps (3dbrew, GPU/Internal Registers): GPUREG_TEXUNITi_LOD (0x084/0x094/0x09C) has the bias
    # (fixed1.4.8), the max level (bits 16-19) and the min level (24-27); bit 24 of PARAM is the filter
    # between levels; the levels follow the base one in memory, each half as wide and high. With
    # GPUREG_TEXUNIT_LOD_ENABLE (0x064) at 0 the level is the min level and the magnification filter is
    # always used. Only level 0 was uploaded: distant textures shimmered and the LOD settings were lost.
    # A texture with one level (max level 0) is made and sampled as before
    edit("video/internal.h",
         ("    bool mag_linear = false, min_linear = false;\n    Rgba border{};\n};\n",
          "    bool mag_linear = false, min_linear = false;\n    Rgba border{};\n"
          "    // mipmaps: levels in memory after the base one (bytes counts them all; base_bytes is level 0)\n"
          "    uint32_t levels = 1, min_level = 0, max_level = 0, base_bytes = 0;\n"
          "    bool mip_linear = false, lod_enabled = false;\n"
          "    float lod_bias = 0;\n};\n"))
    edit("video/texture.cpp",
         ("    t.addr = (r[4] & 0x0FFFFFFF) << 3, t.bytes = bytes;\n    t.data = phys(t.addr, bytes);\n",
          """    t.addr = (r[4] & 0x0FFFFFFF) << 3, t.bytes = bytes, t.base_bytes = bytes;
    t.data = phys(t.addr, bytes);
    {
        const uint32_t lod = r[3];
        t.lod_enabled = regs[0x064] & 1;
        t.mip_linear = (param >> 24) & 1;
        t.max_level = (lod >> 16) & 0xF, t.min_level = (lod >> 24) & 0xF;
        t.lod_bias = float(int32_t(lod << 19) >> 19) / 256.0f;
        uint32_t all = bytes, w = t.width, h = t.height, n = 1;
        while (n <= t.max_level && w >= 16 && h >= 16) {
            w /= 2, h /= 2;
            all += w * h * BITS[t.format] / 8;
            n++;
        }
        if (n > 1 && t.data && phys(t.addr, all)) t.levels = n, t.bytes = all;
        t.max_level = t.levels - 1;
        t.min_level = std::min(t.min_level, t.max_level);
    }
"""))
    edit("video/gpu/gpu.cpp",
         ("SDL_GPUTexture *make_texture(uint32_t w, uint32_t h, SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage) {\n",
          "uint32_t make_texture_levels = 1; // mip levels of the next texture made (texture_for)\n"
          "SDL_GPUTexture *make_texture(uint32_t w, uint32_t h, SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage) {\n"),
         ("    info.layer_count_or_depth = 1, info.num_levels = 1;\n",
          "    info.layer_count_or_depth = 1, info.num_levels = make_texture_levels;\n"),
         ("struct TextureUpload {\n    SDL_GPUTexture *tex;\n    std::vector<uint8_t> rgba;\n    uint32_t w, h;\n};\n",
          "struct TextureUpload {\n    SDL_GPUTexture *tex;\n    std::vector<uint8_t> rgba;\n    uint32_t w, h;\n    uint32_t level = 0;\n};\n"),
         ("        uint32_t w, h;\n    };\n    std::vector<Item> items;\n",
          "        uint32_t w, h;\n        uint32_t level;\n    };\n    std::vector<Item> items;\n"),
         ("        items.push_back({at, u.tex, u.w, u.h});\n", "        items.push_back({at, u.tex, u.w, u.h, u.level});\n"),
         ("        items.push_back({at, staging, l.surface->width, l.surface->height});\n",
          "        items.push_back({at, staging, l.surface->width, l.surface->height, 0});\n"),
         ("        dst.texture = it.tex, dst.w = it.w, dst.h = it.h, dst.d = 1;\n",
          "        dst.texture = it.tex, dst.w = it.w, dst.h = it.h, dst.d = 1, dst.mip_level = it.level;\n"),
         ("    auto key = std::make_tuple(t.addr, t.width, t.height, t.format);\n",
          "    auto key = std::make_tuple(t.addr, t.width, t.height, t.format | t.levels << 8);\n"),
         ("        it = textures.emplace(key, CachedTexture{make_texture(w, th, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,\n",
          "        make_texture_levels = hd ? 1 : t.levels,\n"
          "        it = textures.emplace(key, CachedTexture{make_texture(w, th, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,\n"),
         ("    texture_uploads.push_back(std::move(u));\n",
          """    texture_uploads.push_back(std::move(u));
    make_texture_levels = 1;
    // the other mip levels, each half the size of the one before, right after it in memory
    if (!hd && t.levels > 1) {
        uint32_t offset = t.base_bytes, lw = t.width, lh = t.height, level_bytes = t.base_bytes;
        for (uint32_t l = 1; l < t.levels; l++) {
            lw /= 2, lh /= 2;
            Texture m = t;
            m.width = lw, m.height = lh, m.data = t.data + offset;
            TextureUpload mu{it->second.tex, {}, lw, lh, l};
            mu.rgba.resize(size_t(lw) * lh * 4);
            decode_texture(m, mu.rgba.data());
            texture_uploads.push_back(std::move(mu));
            level_bytes /= 4;
            offset += level_bytes;
        }
    }
"""),
         ("SDL_GPUSampler *sampler(bool linear, uint32_t wrap_s, uint32_t wrap_t) {\n",
          """SDL_GPUSampler *sampler(bool linear, uint32_t wrap_s, uint32_t wrap_t);
// a texture's own sampler: with mip levels, its filters and the levels it may use
SDL_GPUSampler *sampler_for(const Texture &t) {
    if (t.levels <= 1) return sampler(t.mag_linear, t.wrap_s, t.wrap_t);
    static std::map<uint64_t, SDL_GPUSampler *> cache;
    const bool lod = t.lod_enabled, min_linear = lod ? t.min_linear : t.mag_linear;
    const uint32_t lo = t.min_level, hi = lod ? t.max_level : t.min_level;
    const int32_t bias = lod ? int32_t(std::lround(t.lod_bias * 256.0f)) : 0;
    const uint64_t key = uint64_t(t.mag_linear) | uint64_t(min_linear) << 1 | uint64_t(t.mip_linear) << 2 |
                         uint64_t(t.wrap_s & 7) << 3 | uint64_t(t.wrap_t & 7) << 6 | uint64_t(lo) << 9 |
                         uint64_t(hi) << 13 | uint64_t(uint32_t(bias) & 0x1FFF) << 17;
    if (auto it = cache.find(key); it != cache.end()) return it->second;
    auto mode = [](uint32_t w) {
        switch (w & 7) {
        case 2:
        case 6:
        case 7: return SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
        case 3: return SDL_GPU_SAMPLERADDRESSMODE_MIRRORED_REPEAT;
        default: return SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
        }
    };
    SDL_GPUSamplerCreateInfo info{};
    info.mag_filter = t.mag_linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    info.min_filter = min_linear ? SDL_GPU_FILTER_LINEAR : SDL_GPU_FILTER_NEAREST;
    info.mipmap_mode = t.mip_linear ? SDL_GPU_SAMPLERMIPMAPMODE_LINEAR : SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    info.address_mode_u = mode(t.wrap_s), info.address_mode_v = mode(t.wrap_t);
    info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    info.mip_lod_bias = float(bias) / 256.0f;
    info.min_lod = float(lo), info.max_lod = float(hi);
    SDL_GPUSampler *s = SDL_CreateGPUSampler(dev, &info);
    if (!s) return sampler(t.mag_linear, t.wrap_s, t.wrap_t);
    cache[key] = s;
    return s;
}

SDL_GPUSampler *sampler(bool linear, uint32_t wrap_s, uint32_t wrap_t) {
"""),
         ("        d.samp[unit] = sampler(t.mag_linear, t.wrap_s, t.wrap_t);\n",
          "        d.samp[unit] = sampler_for(t);\n"))
    # A texture the program also draws into (Minecraft's block atlas: its water and lava move) is a
    # surface, larger than the console's, that starts from what is in memory. Enlarged smoothly, every
    # block was blurred, though the game samples it with "nearest". Its sides tell it from a screen's.
    edit("video/gpu/gpu.cpp",
         ("        blit.destination.w = s->tw, blit.destination.h = s->height * uint32_t(s->scale);\n"
          "        blit.load_op = SDL_GPU_LOADOP_LOAD;\n"
          "        blit.filter = SDL_GPU_FILTER_LINEAR;\n",
          "        blit.destination.w = s->tw, blit.destination.h = s->height * uint32_t(s->scale);\n"
          "        blit.load_op = SDL_GPU_LOADOP_LOAD;\n"
          "        const bool texture = !(s->width & (s->width - 1)) && !(s->height & (s->height - 1));\n"
          "        blit.filter = texture ? SDL_GPU_FILTER_NEAREST : SDL_GPU_FILTER_LINEAR;\n"))

def surface_mipmaps(edit):
    """Mip levels for the textures the program draws into (Minecraft's block atlas: its water and lava
    move). Such a surface has one level, so distant blocks shimmered. Sampled with mipmaps, it goes
    through a copy with levels made from it, renewed when the surface has changed since."""
    edit("video/gpu/gpu.cpp",
         ("    SDL_GPUTexture *twin = nullptr;\n",
          "    SDL_GPUTexture *twin = nullptr;\n"
          "    // the copy with mip levels (surface_mipmaps), and the version of the surface it was made from\n"
          "    SDL_GPUTexture *mips = nullptr;\n"
          "    uint32_t mip_levels = 0;\n"
          "    uint64_t version = 1, mips_version = 0;\n"),
         ("struct DrawRec {\n", "struct DrawRec {\n    Surface *mips[3]; // surfaces sampled through their copy with levels\n"),
         ("        if (s->twin) SDL_ReleaseGPUTexture(dev, s->twin);\n",
          "        if (s->twin) SDL_ReleaseGPUTexture(dev, s->twin);\n"
          "        if (s->mips) SDL_ReleaseGPUTexture(dev, s->mips);\n"),
         ("SDL_GPUTexture *texture_for(const Texture &t) {\n",
          """Surface *sampled_mips = nullptr; // texture_for's answer is this surface's copy with levels
SDL_GPUTexture *with_mips(Surface *s, const Texture &t) {
    if (t.levels <= 1 || s->margin) return s->tex;
    uint32_t levels = t.levels; // the surface is `scale` times bigger: as many more to reach the same size
    for (int k = 1; k < s->scale; k *= 2) levels++;
    while (levels > 1 && !((std::min(s->tw, s->th)) >> (levels - 1))) levels--;
    if (s->mips && s->mip_levels < levels) {
        flush(); // draws queued with the old one
        SDL_ReleaseGPUTexture(dev, s->mips);
        s->mips = nullptr;
    }
    if (!s->mips) {
        make_texture_levels = levels;
        s->mips = make_texture(s->tw, s->th, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                               SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER);
        make_texture_levels = 1;
        s->mip_levels = levels, s->mips_version = 0;
    }
    sampled_mips = s;
    return s->mips;
}

SDL_GPUTexture *texture_for(const Texture &t) {
    sampled_mips = nullptr;
"""),
         ("        s->last_used = use_clock;\n        return s->tex;\n",
          "        s->last_used = use_clock;\n        return with_mips(s, t);\n"),
         ("        d.samp[unit] = sampler_for(t);\n",
          "        d.mips[unit] = sampled_mips;\n"
          "        d.samp[unit] = sampler_for(t, sampled_mips ? sampled_mips->scale : 1);\n"),
         ("SDL_GPUSampler *sampler_for(const Texture &t) {\n",
          "// (scale: the texture is a surface that many times bigger, whose level for a size is as much further)\n"
          "SDL_GPUSampler *sampler_for(const Texture &t, int scale = 1) {\n"),
         ("                         uint64_t(hi) << 13 | uint64_t(uint32_t(bias) & 0x1FFF) << 17;\n",
          "                         uint64_t(hi) << 13 | uint64_t(uint32_t(bias) & 0x1FFF) << 17 | uint64_t(scale & 0xFF) << 30;\n"),
         ("    info.min_lod = float(lo), info.max_lod = float(hi);\n",
          "    const float further = scale > 1 ? std::log2(float(scale)) : 0.0f;\n"
          "    info.min_lod = lo ? float(lo) + further : 0.0f, info.max_lod = float(hi) + further;\n"),
         ("        SDL_ReleaseGPUTexture(dev, loaded[i]);\n", "        SDL_ReleaseGPUTexture(dev, loaded[i]);\n        s->version++;\n"),
         ("        s->reload = false;\n        if (s->depth) {\n", "        s->reload = false, s->version++;\n        if (s->depth) {\n"),
         ("        begin_render_pass(cmd, pass, bc, bd, d.color, d.depth);\n        d.color->drawn = true;\n",
          """        for (Surface *s : d.mips)
            if (s && s->mips && s->mips_version != s->version) {
                if (pass) SDL_EndGPURenderPass(pass);
                pass = nullptr, bc = bd = nullptr;
                SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
                SDL_GPUTextureLocation from{}, to{};
                from.texture = s->tex, to.texture = s->mips;
                SDL_CopyGPUTextureToTexture(copy, &from, &to, s->tw, s->th, 1, false);
                SDL_EndGPUCopyPass(copy);
                SDL_GenerateMipmapsForGPUTexture(cmd, s->mips);
                s->mips_version = s->version;
            }
        begin_render_pass(cmd, pass, bc, bd, d.color, d.depth);
        d.color->drawn = true, d.color->version++;
"""))


def surface_hashes(edit):
    """Whether the CPU has rewritten a drawn texture is looked at once in each command list, as with the
    other textures (list_hashes): Minecraft's block atlas, a megabyte, was read again for every draw that
    sampled it (half of each second, 22 fps in a world)."""
    edit("video/gpu/gpu.cpp",
         ("bool overwritten(Surface *s) {\n    if (s->depth) return false;\n    if (guest_hash(*s) == s->guest_hash) return false;\n",
          "extern std::unordered_map<uint64_t, uint64_t> list_hashes;\n"
          "bool overwritten(Surface *s) {\n    if (s->depth) return false;\n"
          "    auto [known, fresh] = list_hashes.try_emplace((uint64_t(s->addr) << 32) ^ s->bytes());\n"
          "    if (fresh) known->second = guest_hash(*s);\n"
          "    if (known->second == s->guest_hash) return false;\n"))


def gpu_feature_notes(edit):
    # The PICA features this renderer doesn't draw yet (3dbrew, GPU/Internal Registers), logged once each
    # with the game that asked: cube and shadow textures, shadow and gas rendering, logic ops, the clip
    # plane, flat shading, the pixel mask, linear fog and gas fog. What the games really use decides
    # what comes next, and a game that draws wrong says why in its log
    edit("video/texture.cpp",
         ("    if (unit == 0 && ((param >> 28) & 7) != 0 && ((param >> 28) & 7) != 3) return t; // cube/shadow: TODO\n",
          """    if (unit == 0 && ((param >> 28) & 7) != 0 && ((param >> 28) & 7) != 3) { // cube/shadow: TODO
        static std::atomic<uint32_t> told{0};
        const uint32_t type = (param >> 28) & 7;
        static const char *names[8] = {"2D", "cube", "shadow 2D", "projection", "shadow cube", "disabled", "6", "7"};
        if (!(told.fetch_or(1u << type) & (1u << type)))
            LOG("pica: texture unit 0 is a %s texture, not drawn yet (format %u)", names[type], regs[UNIT_FORMAT[0]] & 0xF);
        return t;
    }
"""),
         ("#include <algorithm>\n", "#include <algorithm>\n#include <atomic>\n"))
    edit("video/gpu/gpu.cpp",
         ("    bool wbuffer = !(regs[DEPTHMAP_ENABLE] & 1);\n",
          """    {
        static std::atomic<uint32_t> told{0};
        auto note = [](int bit, const char *what) {
            if (!(told.fetch_or(1u << bit) & (1u << bit))) LOG("pica: the game uses %s, not drawn yet", what);
        };
        const uint32_t op = regs[COLOR_OP], fog_mode = regs[TEV_BUFFER_CONFIG] & 7;
        if ((op & 3) == 3) note(0, "shadow rendering (GPUREG_COLOR_OPERATION mode 3)");
        if ((op & 3) == 1) note(1, "gas rendering (GPUREG_COLOR_OPERATION mode 1)");
        if (!((op >> 8) & 1) && (regs[LOGIC_OP] & 0xF) != 3) note(2, "logic ops (GPUREG_LOGIC_OP)");
        if (regs[0x047] & 1) note(3, "the clip plane (GPUREG_FRAGOP_CLIP)");
        if (regs[0x058] & 1) note(4, "flat shading (GPUREG_FLAT_SHADING)");
        if ((regs[0x060] >> 8) & 3 && ((regs[0x060] >> 8) & 3) != 3) note(5, "the raster pixel mask (GPUREG_RASTER_PIXEL_MASK)");
        if (fog_mode == 1) note(6, "linear fog (fog mode 1)");
        if (fog_mode == 7) note(7, "gas (fog mode 7)");
        if (regs[0x11B] & 1) note(8, "32x32 render blocks (GPUREG_FRAMEBUFFER_BLOCK32)");
    }
    bool wbuffer = !(regs[DEPTHMAP_ENABLE] & 1);
"""))

def shader_rules(edit):
    # The vertex/geometry shader interpreter against 3dbrew (GPU/Shader Instruction Set):
    # - CMP operators 6 (LG: ordered and not equal) and 7 (OR: ordered) were always true: false with NaN
    # - relative addressing: an offset outside -128..127 is not applied; the index is masked by 0x7F, and
    #   above 95 it reads (1, 1, 1, 1) (it gave (1, 1, 1, 1) for any index outside 0..95, without wrapping)
    # - RCP and RSQ: the PICA has no -0, so rcp(-0) and rsq(-0) are +inf
    # - MOVA truncates; NaN and huge values (undefined in C++) become out-of-range offsets
    edit("video/shader.cpp",
         ("    case 5: return a >= b;\n    default: return true;\n",
          "    case 5: return a >= b;\n    case 6: return a < b || a > b;\n    default: return a <= b || a >= b;\n"),
         ("        int32_t index = int32_t(reg - 0x20) + offset;\n        return index >= 0 && index < 96 ? s.f[index] : ones;\n",
          "        if (offset < -128 || offset > 127) offset = 0;\n"
          "        const int32_t index = (int32_t(reg - 0x20) + offset) & 0x7F;\n"
          "        return index < 96 ? s.f[index] : ones;\n"),
         ("                float d = 1.0f / a[0];\n",
          "                float d = 1.0f / (a[0] == 0.0f ? 0.0f : a[0]);\n"),
         ("                float d = 1.0f / std::sqrt(a[0]);\n",
          "                float d = 1.0f / std::sqrt(a[0] == 0.0f ? 0.0f : a[0]);\n"),
         ("                if (mask & 8) addr[0] = int32_t(a[0]);\n                if (mask & 4) addr[1] = int32_t(a[1]);\n",
          "                if (mask & 8) addr[0] = std::isfinite(a[0]) ? int32_t(std::fmax(std::fmin(a[0], 1e6f), -1e6f)) : 1000000;\n"
          "                if (mask & 4) addr[1] = std::isfinite(a[1]) ? int32_t(std::fmax(std::fmin(a[1], 1e6f), -1e6f)) : 1000000;\n"))

def lighting_rules(edit):
    # Fragment lighting against 3dbrew (GPU/Internal Registers): the light colors are 8 bits a channel
    # (0-7, 10-17, 20-27); 10 were read, so stray high bits gave colors above 1.0.
    # LIGHTING_CONFIG1 bits 20-22: 3dbrew has RB at 20 and RR at 22, the old emulators RR at 20 and RB
    # at 22 (as here). It only matters with one of them on and the other off: the first game that does
    # it is logged with which of the two tables it filled, which tells the right order
    edit("video/gpu/gpu.cpp",
         ("        o[0] = float((c >> 20) & 0x3FF) / 255.0f, o[1] = float((c >> 10) & 0x3FF) / 255.0f;\n"
          "        o[2] = float(c & 0x3FF) / 255.0f, o[3] = 1.0f;\n",
          "        o[0] = float((c >> 20) & 0xFF) / 255.0f, o[1] = float((c >> 10) & 0xFF) / 255.0f;\n"
          "        o[2] = float(c & 0xFF) / 255.0f, o[3] = 1.0f;\n"),
         ("    color(regs[LIGHTING_AMBIENT], u.ambient);\n",
          """    color(regs[LIGHTING_AMBIENT], u.ambient);
    if (((c1 >> 20) & 1) != ((c1 >> 22) & 1)) {
        static std::atomic<int> told{0};
        if (told.fetch_add(1) < 3) {
            auto filled = [](int t) {
                for (int i = 0; i < 256; i++)
                    if (lighting_lut[t][i]) return true;
                return false;
            };
            LOG("pica: lighting with only one of config1 bits 20/22 off: bit20=%u bit22=%u; tables filled: 4 (RB) %s, "
                "6 (RR) %s (3dbrew: bit 20 disables RB, 22 RR)", (c1 >> 20) & 1, (c1 >> 22) & 1, filled(4) ? "yes" : "no",
                filled(6) ? "yes" : "no");
        }
    }
"""))

def light_tables(edit):
    """Only the lighting tables that change are converted. Games write a material's tables before
    each draw (Mario Party: The Top 100, 1400 times a second, mostly one or two of the 24, and often
    the values they had): every write counted as a change, and each change converted the 24, the fog
    and the procedural textures' (430 ms of every second)."""
    edit("video/pica.cpp",
         ("            if (table < 24) lighting_lut[table][at & 0xFF] = value, lighting_lut_version++;",
          "            if (table < 24 && lighting_lut[table][at & 0xFF] != value)\n"
          "                lighting_lut[table][at & 0xFF] = value, lighting_lut_version++, lighting_lut_dirty |= 1u << table;"),
         ("uint32_t lighting_lut_version = 0;", "uint32_t lighting_lut_version = 0;\nuint32_t lighting_lut_dirty = 0;"))
    edit("video/internal.h",
         ("extern uint32_t lighting_lut_version; // bumped by every LUT write",
          "extern uint32_t lighting_lut_version; // bumped by every LUT write that changes something\n"
          "extern uint32_t lighting_lut_dirty;   // the tables written since the GPU's copy was made (bit per table)"))
    edit("video/gpu/gpu.cpp",
         ("    if (!lights_changed && !fog_changed && !proc_changed) return;\n",
          """    static uint32_t lights_done[24][256];
    static bool made = false; // the first time, everything
    if (lights_changed) {
        for (int t = 0; t < 24; t++) // written and put back: the same table
            if ((lighting_lut_dirty >> t) & 1 && made && !std::memcmp(lights_done[t], lighting_lut[t], sizeof lights_done[t]))
                lighting_lut_dirty &= ~(1u << t);
        lut_version_done = lighting_lut_version;
        lights_changed = lighting_lut_dirty != 0 || !made;
    }
    if (!lights_changed && !fog_changed && !proc_changed) return;
"""),
         ("""    for (int t = 0; t < 24; t++)
        for (int i = 0; i < 256; i++) {
            uint32_t e = lighting_lut[t][i];
""", """    for (int t = 0; t < 24; t++) {
        if (made && !((lighting_lut_dirty >> t) & 1)) continue;
        std::memcpy(lights_done[t], lighting_lut[t], sizeof lights_done[t]);
        for (int i = 0; i < 256; i++) {
            uint32_t e = lighting_lut[t][i];
"""),
         ("""            lut_pixels[(t * 256 + i) * 2 + 1] = (e >> 23) & 1 ? -diff : diff;
        }
    for (int i = 0; i < 128; i++) {
""", """            lut_pixels[(t * 256 + i) * 2 + 1] = (e >> 23) & 1 ? -diff : diff;
        }
    }
    lighting_lut_dirty = 0;
    if (fog_changed || !made) for (int i = 0; i < 128; i++) {
"""),
         ("    for (int t = 0; t < 3; t++) // RGB map, alpha map, noise\n",
          "    if (proc_changed || !made) for (int t = 0; t < 3; t++) // RGB map, alpha map, noise\n"),
         ("""    for (int i = 0; i < 256; i++)
        for (int k = 0; k < 4; k++) {
            uint32_t c = proctex_lut[4][i]""", """    if (proc_changed || !made) for (int i = 0; i < 256; i++)
        for (int k = 0; k < 4; k++) {
            uint32_t c = proctex_lut[4][i]"""),
         ("""    lut_version_done = lighting_lut_version;
    proctex_done = proctex_lut_version;
    std::memcpy(fog_done, fog_lut, sizeof fog_done);
""", """    lut_version_done = lighting_lut_version;
    if (proc_changed || !made) proctex_done = proctex_lut_version;
    if (fog_changed || !made) std::memcpy(fog_done, fog_lut, sizeof fog_done);
    made = true;
"""))


def table_textures(edit):
    """The lighting, fog and procedural tables in several textures, found by their contents: each draw
    keeps the one it was queued with. With only one, each change of tables between two draws sent the
    batch so far (NSMB2's map: 7 of its 9 batches a frame, 300 ms of every second)."""
    edit("video/gpu/gpu.cpp",
         ("bool lut_upload = false;\n", """bool lut_upload = false;
struct TableTexture {
    SDL_GPUTexture *tex = nullptr;
    uint64_t hash = 0, used = 0; // `used`: the last batch with draws that sample it
};
std::vector<TableTexture> table_textures;
size_t table_now = 0; // the one with the current tables
uint64_t batch_number = 1;
struct TableUpload {
    SDL_GPUTexture *tex;
    std::vector<float> pixels;
};
std::vector<TableUpload> table_uploads;
"""),
         ("    float depth_map[4];\n    uint32_t first, count;\n", "    float depth_map[4];\n    SDL_GPUTexture *tables = nullptr; // lighting, fog and procedural\n    uint32_t first, count;\n"),
         ("    if (!batch.empty()) flush(); // earlier draws keep the old tables\n", ""),
         ("    made = true;\n    lut_upload = true;\n", """    made = true;
    const uint64_t hash = hash_bytes(reinterpret_cast<const uint8_t *>(lut_pixels.data()), lut_pixels.size() * sizeof(float));
    for (size_t i = 0; i < table_textures.size(); i++)
        if (table_textures[i].hash == hash) {
            table_now = i;
            return;
        }
    // new contents: the texture unused for longest, never one that draws still queued sample
    if (table_textures.empty()) table_textures.push_back({lut_tex});
    size_t at = 0;
    for (size_t i = 1; i < table_textures.size(); i++)
        if (table_textures[i].used < table_textures[at].used) at = i;
    if (table_textures[at].used + 2 > batch_number && table_textures.size() < 32) { // used just now: one more
        at = table_textures.size();
        table_textures.push_back({make_texture(256, 32, SDL_GPU_TEXTUREFORMAT_R32G32_FLOAT, SDL_GPU_TEXTUREUSAGE_SAMPLER)});
    }
    if (table_textures[at].used == batch_number) flush();
    table_textures[at].hash = hash, table_textures[at].used = batch_number;
    table_now = at;
    table_uploads.push_back({table_textures[at].tex, lut_pixels});
    lut_upload = true;
"""),
         ("    if (lut_upload) total += lut_pixels.size() * sizeof(float);\n",
          "    for (auto &l : table_uploads) total += l.pixels.size() * sizeof(float);\n"),
         ("""    if (lut_upload) {
        std::memcpy(map + at, lut_pixels.data(), lut_pixels.size() * sizeof(float));
        at += lut_pixels.size() * sizeof(float);
    }
""", """    for (auto &l : table_uploads) {
        std::memcpy(map + at, l.pixels.data(), l.pixels.size() * sizeof(float));
        at += l.pixels.size() * sizeof(float);
    }
"""),
         ("""    if (lut_upload) {
        SDL_GPUTextureTransferInfo src{tb, uint32_t(lut_at), 256, 32};
        SDL_GPUTextureRegion dst{};
        dst.texture = lut_tex,""", """    for (size_t i = 0; i < table_uploads.size(); i++) {
        SDL_GPUTextureTransferInfo src{tb, uint32_t(lut_at + i * lut_pixels.size() * sizeof(float)), 256, 32};
        SDL_GPUTextureRegion dst{};
        dst.texture = table_uploads[i].tex,"""),
         ("    surface_loads.clear();\n    lut_upload = false;\n", "    surface_loads.clear();\n    table_uploads.clear();\n    lut_upload = false;\n"),
         ("    update_luts(lighting, fog, proc);\n    d.depth_map[0]", """    update_luts(lighting, fog, proc);
    d.tables = lut_tex;
    if (table_now < table_textures.size()) {
        d.tables = table_textures[table_now].tex;
        table_textures[table_now].used = batch_number;
    }
    d.depth_map[0]"""),
         ("    flush_count++;\n", "    flush_count++, batch_number++;\n"),
         ("{d.tex[2], d.samp[2]}, {lut_tex, nearest_clamp}};\n        SDL_BindGPUFragmentSamplers",
          "{d.tex[2], d.samp[2]}, {d.tables ? d.tables : lut_tex, nearest_clamp}};\n        SDL_BindGPUFragmentSamplers"),
         ("                                                   {lut_tex, nearest_clamp}};",
          "                                                   {d.tables ? d.tables : lut_tex, nearest_clamp}};"))


def gsp_rules(edit):
    # GSP against 3dbrew (GSP Shared Memory):
    # - the interrupt queue holds at most 0x20 VBlank (PDC) entries, the rest of its 0x34 being kept for
    #   the others (end of a command list, of a transfer, of a fill), and with bit 0 of its flags (byte 3)
    #   set no VBlank is queued; a VBlank that doesn't fit counts in "missed PDC0/1" (0x4, 0x8). VBlanks
    #   used to fill it to 0x34: with a slow program, an end-of-list interrupt could be lost and the
    #   program waited for it forever ("interrupt queue is full", the hang of note 1b)
    # - a GX command with bit 0 of header byte 2 stops the queue after it (until the next
    #   TriggerCmdReqQueue), as does bit 0 of the queue's byte 3; byte 2 of the queue is then 1 (halted)
    # - a MemoryFill of both buffers raises PSC0 only
    # - FlushCacheRegions (up to 3 buffers, stopping at a size 0): the CPU's writes there are flushed,
    #   as FlushDataCache
    edit("hle/gsp.cpp",
         ("""            do {
                const uint8_t index = uint8_t(old), count = uint8_t(old >> 8);
                if (count >= 0x34) {
                    now = old | 0x10000u; // missed: the thread still hears of it below
                } else {
""", """            const bool pdc = irq == PDC0 || irq == PDC1;
            bool missed_pdc = false;
            do {
                const uint8_t index = uint8_t(old), count = uint8_t(old >> 8), flags = uint8_t(old >> 24);
                missed_pdc = false;
                if (pdc && (flags & 1)) {
                    now = old; // the thread doesn't take VBlanks
                } else if (pdc && count >= 0x20) {
                    now = old, missed_pdc = true;
                } else if (count >= 0x34) {
                    now = old | 0x10000u; // missed: the thread still hears of it below
                } else {
"""),
         ("""            } while (!__atomic_compare_exchange_n(header, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
            if (uint8_t(old >> 8) >= 0x34) {
""", """            } while (!__atomic_compare_exchange_n(header, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
            if (missed_pdc) __atomic_fetch_add(reinterpret_cast<uint32_t *>(q + (irq == PDC0 ? 4 : 8)), 1u, __ATOMIC_SEQ_CST);
            if (!pdc && uint8_t(old >> 8) >= 0x34) {
"""),
         ("            if (c[1]) raise(PSC0);\n            if (c[4]) raise(PSC1);\n",
          "            if (c[1]) raise(PSC0);\n            else if (c[4]) raise(PSC1);\n"),
         ("        case 0x05: // FlushCacheRegions: no caches here\n            break;\n",
          """        case 0x05: // FlushCacheRegions(address, size) x 3: stops at a size of 0
            for (int k = 0; k < 3 && c[2 + 2 * k]; k++) pica::gpu::cpu_flushed(c[1 + 2 * k], c[2 + 2 * k]);
            break;
"""),
         ("""        uint32_t *header = reinterpret_cast<uint32_t *>(q);
        for (;;) {
            uint32_t old = __atomic_load_n(header, __ATOMIC_SEQ_CST);
            const uint8_t index = uint8_t(old), count = uint8_t(old >> 8);
            if (!count) break;
""", """        uint32_t *header = reinterpret_cast<uint32_t *>(q);
        // byte 3 bit 0: the program holds the queue; otherwise a halt of the last run ends here
        if (q[3] & 1) return;
        __atomic_fetch_and(header, ~0x10000u, __ATOMIC_SEQ_CST);
        for (;;) {
            uint32_t old = __atomic_load_n(header, __ATOMIC_SEQ_CST);
            const uint8_t index = uint8_t(old), count = uint8_t(old >> 8);
            if (!count || (old >> 24) & 1) break;
"""),
         ("""            if (!__atomic_compare_exchange_n(header, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) continue;
            run_command(c, lk);
""", """            if (!__atomic_compare_exchange_n(header, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) continue;
            run_command(c, lk);
            if ((c[0] >> 16) & 1) { // this command stops the queue until the next TriggerCmdReqQueue
                static bool told = false;
                if (!told) LOG("gsp: a command stops the queue after it (header %08x)", c[0]);
                told = true;
                __atomic_fetch_or(header, 0x10000u, __ATOMIC_SEQ_CST);
                break;
            }
"""))

def vertex_rules(edit):
    # Fixed vertex attributes against 3dbrew (GPU/Programming Guide): an attribute that some vertex array
    # loads takes its values from the array whatever its bit in GPUREG_ATTRIBBUFFERS_FORMAT_HIGH says;
    # the fixed value is for the ones no array loads (the bit won here)
    # GPU/Pitfalls: padding entries (component type > 11) start at a 4-byte offset into the vertex,
    # like the attributes aligned to their element size (an int8 attribute before one left them unaligned)
    edit("video/pica.cpp",
         ("            if ((fixed_mask >> i) & 1 || !a.data) {\n",
          "            if (!a.data) { // no array loads it (or its memory isn't there): the fixed value\n"),
         ("                    offset += (attr - 11) * 4;\n",
          "                    offset = ((offset + 3) & ~3u) + (attr - 11) * 4;\n"))

def transfer_notes(edit):
    # The transfer engine against 3dbrew (GPU/External Registers). What is done already matches:
    # tiled->linear by default, bit 1 linear->tiled, bit 5 tiled->tiled, bit 0 flip, 2x1/2x2 box
    # downscale, the five formats, TextureCopy widths and gaps in 16-byte units, fills of 16/24/32 bits.
    # Not done, logged once so a game that uses them shows up:
    # - bit 16: 32x32 block tiling instead of 8x8 (the layout of the 8x8 tiles inside a block isn't on the page)
    # - conversions the hardware doesn't finish (no interrupt): from RGB8 to another format, and from a
    #   16-bit format to RGBA8/RGB8
    edit("video/transfer.cpp",
         ("    if (in_fmt > 4 || out_fmt > 4 || !in_w || !in_h || !out_w || !out_h) return;\n",
          """    if (in_fmt > 4 || out_fmt > 4 || !in_w || !in_h || !out_w || !out_h) return;
    if (flags & 0x10000) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true))
            LOG("pica: display transfer with 32x32 block tiling (flags %08x): drawn as 8x8 tiles, may look wrong", flags);
    }
    if ((in_fmt == 1 && out_fmt != 1) || (in_fmt >= 2 && out_fmt <= 1)) {
        static std::atomic<bool> told{false};
        if (!told.exchange(true))
            LOG("pica: display transfer from format %u to %u, which the hardware never finishes", in_fmt, out_fmt);
    }
"""))

def gsp_service_rules(edit):
    # gsp::Gpu against 3dbrew (GSP Services): the GX operations also exist as service commands (older
    # SDKs and homebrew use them instead of the shared-memory queue): SetDisplayTransfer (0x0D, the 5
    # words of GX command 3), SetTextureCopy (0x0E, the 6 of command 4), SetMemoryFill (0x0F: 2 x start,
    # value, end, then the two controls) and WriteHWRegRepeat (0x03: every word to the same register).
    # The stubbed ones on the console (SetCommandList, RequestDma, SetTestCommand) and the ones without
    # an effect here answer success without the [missing] line
    edit("hle/gsp.cpp",
         ("        case 0x000C: // TriggerCmdReqQueue\n",
          """        case 0x0003: { // WriteHWRegRepeat(reg offset, size, data): every word to the same register
            uint32_t base = req.arg(0), size = req.arg(1), src = req.arg(3);
            for (uint32_t i = 0; i < size; i += 4) regs[REG_BASE + base] = mem::read32(src + i);
            req.reply(1, 0);
            break;
        }
        case 0x000D:   // SetDisplayTransfer(in, out, in dims, out dims, flags)
        case 0x000E:   // SetTextureCopy(in, out, size, in line/gap, out line/gap, flags)
        case 0x000F: { // SetMemoryFill(start0, value0, end0, start1, value1, end1, control0, control1)
            static std::set<uint32_t> told;
            if (told.insert(req.id()).second) LOG("gsp: GX operation %#x through the service", req.id());
            uint32_t c[8] = {};
            if (req.id() == 0x000F) {
                c[0] = 2;
                for (int i = 0; i < 6; i++) c[1 + i] = req.arg(i);
                c[7] = (req.arg(6) & 0xFFFF) | req.arg(7) << 16;
            } else {
                c[0] = req.id() == 0x000D ? 3 : 4;
                for (int i = 0; i < (req.id() == 0x000D ? 5 : 6); i++) c[1 + i] = req.arg(i);
            }
            run_command(c, *req.lock);
            req.reply(1, 0);
            break;
        }
        case 0x0006: // SetCommandList (stubbed on the console)
        case 0x0007: // RequestDma (stubbed on the console)
        case 0x0011: // SetPerfLogMode
        case 0x0015: // TryAcquireRight
        case 0x001B: // ResetGpuCore
        case 0x001C: // SetLedForceOff
        case 0x001D: // SetTestCommand (stubbed on the console)
            req.reply(1, 0);
            break;
        case 0x000C: // TriggerCmdReqQueue
"""))
    source = edit.read("hle/gsp.cpp")
    if "#include <set>" not in source:
        edit("hle/gsp.cpp", ("#include <mutex>\n", "#include <mutex>\n#include <set>\n"))

def svc_rules(edit):
    # The kernel against 3dbrew (SVC):
    # - 0x29 is GetHandleInfo, not GetProcessInfo (0x2B): type 0 the creation tick of the process, 1 the
    #   object's reference count, 2 and 0x32107 zero; GetProcessInfo (0x2B) answered 0 for everything
    #   but type 20: now the memory used (0, 2), handles (4, 5), threads (7), memory region (19, the
    #   application's), the linear offset (20); 9-18 and unknown types are invalid (0xD8E007ED), and the
    #   New 3DS QTM block (21-23) doesn't exist (0xE0E01BF4)
    # - svcBreak with the notification bit (bit 31) or LOAD_RO/UNLOAD_RO (3, 4: what nn::ro tells a
    #   debugger after loading a module) goes on; only a real break ends the program
    # - affinity and ideal processor (0x04, 0x05, 0x07, 0x0D-0x10): two cores, the program on core 0;
    #   GetProcessIdOfThread (0x36) is this process; the cache SVCs (0x52-0x54) answer success, a store or
    #   flush lets the GPU see the CPU's writes there (as GSP FlushDataCache)
    edit("kernel/svc.cpp",
         ("""    case 0x29: { // GetProcessInfo(process, type) -> s64 in r1:r2
        int64_t v = 0;
        switch (c->r[2]) {
        case 0: case 2: v = int64_t(k().heap_size) + k().linear_used + 0x800000; break;
        case 1: case 3: v = 0; break;
        case 20: v = int64_t(0x20000000) - int64_t(mem::LINEAR_BASE); break;
        default: return 0xD8E007ED;
        }
        c->r[1] = uint32_t(uint64_t(v));
        c->r[2] = uint32_t(uint64_t(v) >> 32);
        return RESULT_OK;
    }
""", """    case 0x29: { // GetHandleInfo(handle, type) -> s64 in r1:r2
        int64_t v = 0;
        switch (c->r[2]) {
        case 0: v = 0x10000; break; // the process's creation, in ticks: soon after power-on
        case 1: v = 1; break;       // references to the object
        case 2: case 0x32107: v = 0; break;
        default: return 0xD8E007ED;
        }
        c->r[1] = uint32_t(uint64_t(v));
        c->r[2] = uint32_t(uint64_t(v) >> 32);
        return RESULT_OK;
    }
"""),
         ("""        uint64_t value = 0; // anything we don't track
        // the linear heap's offset to physical memory: newer SDKs (Yo-kai Watch 3, Blasters)
        // convert addresses for the GPU and DSP with it
        if (type == 20) value = 0x20000000u - mem::LINEAR_BASE;
""", """        uint64_t value = 0;
        switch (type) {
        case 0: case 2: { // memory used: the program's image, its main stack, the heap and linear memory (the
            // library applets size their heap from their budget minus this: with 8 MB more than real, the
            // Circle Pad Pro calibration asked for a negative heap)
            value = uint64_t(k().heap_size) + k().linear_used;
            for (const auto &[base, region] : k().regions)
                if (base == mem::CODE_BASE || region.state == 0x0B) value += region.size;
            break;
        }
        case 1: case 3: case 6: case 8: value = 0; break;
        case 4: case 5: value = 64; break; // handles
        case 7:
            for (auto &t : k().threads)
                if (t->state != ThreadState::Dead) value++;
            break;
        case 19: value = 0x100; break; // memory region: APPLICATION
        // the linear heap's offset to physical memory: newer SDKs (Yo-kai Watch 3, Blasters)
        // convert addresses for the GPU and DSP with it
        case 20: value = 0x20000000u - mem::LINEAR_BASE; break;
        case 21: case 22: case 23: c->r[1] = c->r[2] = 0; return 0xE0E01BF4; // no QTM block
        default: return 0xD8E007ED;
        }
"""),
         ("""    case 0x3C: fatal(""",
          """    case 0x3C:
        if ((c->r[0] & 0x80000000u) || c->r[0] == 3 || c->r[0] == 4) { // a notification for a debugger
            static std::atomic<int> told{0};
            if (told.fetch_add(1) < 3) LOG("svcBreak(%#x) is a notification: going on (at %08x)", c->r[0], addr);
            return RESULT_OK;
        }
        fatal("""),
         ("""    case 0x11: // GetCurrentProcessorNumber -> r0 (not a result)
""", """    case 0x04: // GetProcessAffinityMask(mask out, process, cores)
    case 0x0D: // GetThreadAffinityMask(mask out, thread, cores)
        for (uint32_t i = 0; i < std::min<uint32_t>(c->r[2], 8); i++) *mem::ptr(c->r[0] + i) = i < 2 ? 3 : 0;
        return RESULT_OK;
    case 0x05: case 0x07: case 0x0E: case 0x10: // Set*AffinityMask, Set*IdealProcessor
        return RESULT_OK;
    case 0x0F: // GetThreadIdealProcessor(thread) -> r1
        c->r[1] = 0;
        return RESULT_OK;
    case 0x36: // GetProcessIdOfThread(thread) -> r1: this process
        c->r[1] = 1;
        return RESULT_OK;
    case 0x52: // InvalidateProcessDataCache(process, address, size)
        return RESULT_OK;
    case 0x53: case 0x54: // StoreProcessDataCache, FlushProcessDataCache(process, address, size)
        pica::gpu::cpu_flushed(c->r[1], c->r[2]);
        return RESULT_OK;
    case 0x11: // GetCurrentProcessorNumber -> r0 (not a result)
"""),
         ('#include "memory.h"\n', '#include "memory.h"\n#include "video/gpu/gpu.h"\n'))

def fs_rules(edit):
    # fs:USER against 3dbrew (Filesystem services):
    # - anti-savegame-restore: SetSaveDataSecureValue/GetSaveDataSecureValue (0x0865/0x0866: Pokemon X/Y
    #   and ORAS, Animal Crossing: New Leaf, Smash...), SetThisSaveDataSecureValue (0x086E: slot, value)
    #   and GetSaveArchiveSecureValue (0x0876) keep the same per-slot value as the 0x086F/0x0875 already
    #   there; without them a game read "no value" after writing one
    # - GetMediaType (0x0868): an installed application runs from the SD (1), a system one from NAND (0)
    # - GetProgramLaunchInfo (0x082F): this program's ID and media; GetProductInfo (0x082E): its product
    #   code (the ExHeader's name stands in) and remaster version 0
    # - AbnegateAccessRight, SetArchivePriority, the SD's log and speed: success
    # - files: OpenSubFile (0x0801: a read-only window of the file, as the console), GetAttributes (0x0806)
    #   and SetAttributes (0x0807); directories: SetPriority/GetPriority (0x0803/0x0804)
    edit("hle/fs.cpp",
         ("""    File() : Service("fs file") {}

    uint64_t size() {
        if (romfs) return update ? dump().update_romfs_size() : dump().romfs_size();
        if (in_memory) return contents.size();
        return fs::file_size(host_path);
    }
""", """    File() : Service("fs file") {}
    // OpenSubFile: a read-only window [sub_offset, sub_offset + sub_size) of the file
    bool sub = false;
    uint64_t sub_offset = 0, sub_size = 0;

    uint64_t whole_size() {
        if (romfs) return update ? dump().update_romfs_size() : dump().romfs_size();
        if (in_memory) return contents.size();
        return fs::file_size(host_path);
    }
    uint64_t size() { return sub ? sub_size : whole_size(); }
"""),
         ("""        case 0x0802: { // Read(offset, size) -> bytes read, into a mapped buffer
            uint64_t offset = uint64_t(req.arg(0)) | (uint64_t(req.arg(1)) << 32);
            uint32_t len = req.arg(2), dest = req.arg(4);
""", """        case 0x0801: { // OpenSubFile(offset, size) -> a read-only session on that part
            auto s = std::make_shared<File>();
            s->romfs = romfs, s->update = update, s->contents = contents, s->in_memory = in_memory;
            s->host_path = host_path;
            if (!romfs && !in_memory) s->host.open(host_path, std::ios::in | std::ios::binary);
            s->sub = true;
            s->sub_offset = (sub ? sub_offset : 0) + (uint64_t(req.arg(0)) | (uint64_t(req.arg(1)) << 32));
            s->sub_size = uint64_t(req.arg(2)) | (uint64_t(req.arg(3)) << 32);
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(std::make_shared<kernel::Session>(s))}, true);
            break;
        }
        case 0x0806: { // GetAttributes
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0807: // SetAttributes
            req.reply(1, 0);
            break;
        case 0x0802: { // Read(offset, size) -> bytes read, into a mapped buffer
            uint64_t offset = uint64_t(req.arg(0)) | (uint64_t(req.arg(1)) << 32);
            uint32_t len = req.arg(2), dest = req.arg(4);
            if (sub) { // inside the window
                len = offset < sub_size ? uint32_t(std::min<uint64_t>(len, sub_size - offset)) : 0;
                offset += sub_offset;
            }
"""),
         ("""            uint32_t len = req.arg(2), desc = req.arg(4), src = req.arg(5);
            if (romfs || in_memory) {
""", """            uint32_t len = req.arg(2), desc = req.arg(4), src = req.arg(5);
            if (romfs || in_memory || sub) {
"""),
         ("""            if (!romfs && !in_memory) {
                host.flush();
""", """            if (!romfs && !in_memory && !sub) {
                host.flush();
"""),
         ("""        case 0x0802: // Close
            req.reply(1, 0);
            break;
        default:
""", """        case 0x0802: // Close
        case 0x0803: // SetPriority
            req.reply(1, 0);
            break;
        case 0x0804: { // GetPriority
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        default:
"""),
         ("""        case 0x086F: { // GetThisSaveDataSecureValue(slot) -> exists, is gamecard, value
""", """        case 0x086E: { // SetThisSaveDataSecureValue(slot, value lo, value hi)
            uint64_t value = req.arg(1) | (uint64_t(req.arg(2)) << 32);
            std::ofstream(secure_value_path(req.arg(0)), std::ios::binary)
                .write(reinterpret_cast<const char *>(&value), sizeof value);
            req.reply(1, 0);
            break;
        }
        case 0x0865: { // SetSaveDataSecureValue(value lo, value hi, slot, unique id, variation)
            uint64_t value = req.arg(0) | (uint64_t(req.arg(1)) << 32);
            std::ofstream(secure_value_path(req.arg(2)), std::ios::binary)
                .write(reinterpret_cast<const char *>(&value), sizeof value);
            req.reply(1, 0);
            break;
        }
        case 0x0866: { // GetSaveDataSecureValue(slot, unique id, variation) -> exists, value
            uint64_t value = 0;
            bool exists = bool(std::ifstream(secure_value_path(req.arg(0)), std::ios::binary)
                                   .read(reinterpret_cast<char *>(&value), sizeof value));
            auto r = req.reply(4, 0);
            r.push(exists);
            r.push64(exists ? value : 0);
            break;
        }
        case 0x0876: { // GetSaveArchiveSecureValue(archive lo, archive hi, slot) -> exists, is gamecard, value
            uint64_t value = 0;
            bool exists = bool(std::ifstream(secure_value_path(req.arg(2)), std::ios::binary)
                                   .read(reinterpret_cast<char *>(&value), sizeof value));
            auto r = req.reply(5, 0);
            r.push(exists);
            r.push(0);
            r.push64(exists ? value : 0);
            break;
        }
        case 0x0868: { // GetMediaType: installed applications run from the SD, system ones from NAND
            auto r = req.reply(2, 0);
            r.push((dump().program_id() >> 32) == 0x00040000u ? 1 : 0);
            break;
        }
        case 0x082F: { // GetProgramLaunchInfo(process id) -> ProgramInfo: program ID, media type
            auto r = req.reply(5, 0);
            r.push64(dump().program_id());
            r.push((dump().program_id() >> 32) == 0x00040000u ? 1 : 0);
            r.push(0);
            break;
        }
        case 0x082E: { // GetProductInfo(process id) -> product code (0x10), company, remaster version
            auto r = req.reply(6, 0);
            char code[16] = {};
            const uint64_t id = dump().program_id();
            std::snprintf(code, sizeof code, "CTR-P-%04X", unsigned(id >> 8) & 0xFFFF);
            uint32_t w[4];
            std::memcpy(w, code, 16);
            for (uint32_t v : w) r.push(v);
            r.push(0x3130); // company code "01"
            break;
        }
        case 0x0840: // AbnegateAccessRight
        case 0x085A: // SetArchivePriority
        case 0x081F: // ClearSdmcLog
        case 0x0820: // ClearNandLog
            req.reply(1, 0);
            break;
        case 0x085B: { // GetArchivePriority
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x086F: { // GetThisSaveDataSecureValue(slot) -> exists, is gamecard, value
"""))

def dsp_rules(edit):
    # dsp::DSP against 3dbrew (DSP Services): 0x0021 is GetIsDspOccupied (a value: not occupied), and
    # ForceHeadphoneOut is 0x0020; GetPipeReadableSize (0x0F) gives what the pipe holds; the semaphore
    # commands (0x08-0x0B), the FIFOs (0x05/0x06), the address conversions (0x18/0x19) and the codec's
    # filters and registers (0x1A-0x1E) answer as a DSP with nothing pending
    edit("hle/dsp.cpp",
         ("        case 0x0021: // ForceHeadphoneOut\n",
          "        case 0x0020: // ForceHeadphoneOut\n"
          "        case 0x0009: // ClearSemaphore\n"
          "        case 0x000A: // MaskSemaphore\n"
          "        case 0x0005: // SendFifoEx\n"
          "        case 0x001A: case 0x001B: case 0x001C: // the codec's IIR filters and EQ\n"
          "        case 0x001E: // WriteMultiEx_SPI2\n"),
         ("        case 0x001F: { // GetHeadphoneStatus\n",
          """        case 0x0021:   // GetIsDspOccupied: no
        case 0x0008:   // GetSemaphore: nothing set
        case 0x000B: { // CheckSemaphoreRequest: none
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x000F: { // GetPipeReadableSize(channel, peer) -> bytes waiting
            auto r = req.reply(2, 0);
            r.push(uint32_t(pipes[req.arg(0)].size()));
            break;
        }
        case 0x0018:   // GetPhysicalAddress(address): the linear heap's
        case 0x0019: { // GetVirtualAddress(address)
            const uint32_t a = req.arg(0);
            auto r = req.reply(2, 0);
            if (req.id() == 0x0018) r.push(a >= mem::LINEAR_BASE && a < mem::LINEAR_BASE + 0x10000000 ? a - mem::LINEAR_BASE + 0x20000000 : a);
            else r.push(a >= 0x20000000 && a < 0x30000000 ? a - 0x20000000 + mem::LINEAR_BASE : a);
            break;
        }
        case 0x0006: { // RecvFifoEx: empty
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x001D: { // ReadMultiEx_SPI2(device, register, size): zeros into the static buffer
            uint8_t zeros[0x100] = {};
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, zeros, std::min<uint32_t>(req.arg(2) & 0xFF, sizeof zeros));
            break;
        }
        case 0x001F: { // GetHeadphoneStatus
"""))

def motion_sensors(edit):
    """The accelerometer and the gyroscope (3dbrew, HID Shared Memory), from home_menu/motion.cpp
    (hle::motion_sample: a gamepad's sensors or the mouse), on the console's axes (measured in
    Ocarina of Time): x to the left, y up out of the touch screen, z away from the player. The accelerometer
    gives the acceleration with gravity, in g: at rest, the lower half lying flat, (0, -1, 0);
    512 a g. The gyroscope, the rotation about each axis in degrees per second, 14.375 a degree per second
    (GetGyroscopeLowRawToDpsCoefficient). Each ring's entries are (x, y, z) as they are; the current raw
    state at +0x18 is the sensor's own order: (-2x, -2z, 2y) for the accelerometer, (x, z, -y) for the
    gyroscope. Checked with Face Raiders held upright: the gyroscope's y turns the aim around the room,
    its z spins the view about its centre. Before, both rings were zeros: not even gravity."""
    edit("hle/hid.cpp",
         ("#include <cstring>\n", "#include <algorithm>\n#include <cmath>\n#include <cstring>\n"),
         ("namespace hle {\n",
          "namespace hle {\n"
          "// the motion sensors (home_menu/motion.cpp), on the console's axes (x left, y up, z away from the\n"
          "// player): acceleration with gravity in g (upright and still: 0, -1, 0), rotation about each axis in\n"
          "// degrees per second; null: upright and still\n"
          "void (*motion_sample)(float accel[3], float gyro[3]) = nullptr;\n"),
         ("""        // accelerometer and gyroscope: device at rest
        accel_index = (accel_index + 1) % 8;
        write64(ACCEL, now);
        write32(ACCEL + 0x10, accel_index);
        gyro_index = (gyro_index + 1) % 32;
        write64(GYRO, now);
        write32(GYRO + 0x10, gyro_index);
""", """        // accelerometer and gyroscope (motion_sample)
        float accel_g[3] = {0, -1, 0}, gyro_dps[3] = {};
        if (motion_sample) motion_sample(accel_g, gyro_dps);
        auto clamp16 = [](float v) { return int16_t(std::lround(std::max(-32768.0f, std::min(32767.0f, v)))); };
        auto write16 = [&](uint32_t off, float v) {
            const int16_t s = clamp16(v);
            std::memcpy(mem::ptr(shared->address + off), &s, 2);
        };
        const float ax = accel_g[0] * 512, ay = accel_g[1] * 512, az = accel_g[2] * 512;
        const float gx = gyro_dps[0] * 14.375f, gy = gyro_dps[1] * 14.375f, gz = gyro_dps[2] * 14.375f;
        accel_index = (accel_index + 1) % 8;
        // the ticks are entry 0's, the last time and the time before (3dbrew): from them and the index the
        // programs know which entries are new. Changed with every entry, the whole ring looked new at each
        // read, and every movement counted up to ten times (Ocarina of Time)
        if (accel_index == 0) {
            std::memcpy(&last, mem::ptr(shared->address + ACCEL), 8);
            write64(ACCEL + 0x08, last);
            write64(ACCEL, now);
        }
        write32(ACCEL + 0x10, accel_index);
        write16(ACCEL + 0x18, -2 * ax), write16(ACCEL + 0x1A, -2 * az), write16(ACCEL + 0x1C, 2 * ay);
        const uint32_t a = ACCEL + 0x20 + accel_index * 6;
        write16(a, ax), write16(a + 2, ay), write16(a + 4, az);
        gyro_index = (gyro_index + 1) % 32;
        if (gyro_index == 0) {
            std::memcpy(&last, mem::ptr(shared->address + GYRO), 8);
            write64(GYRO + 0x08, last);
            write64(GYRO, now);
        }
        write32(GYRO + 0x10, gyro_index);
        write16(GYRO + 0x18, gx), write16(GYRO + 0x1A, gz), write16(GYRO + 0x1C, -gy);
        const uint32_t g = GYRO + 0x20 + gyro_index * 6;
        write16(g, gx), write16(g + 2, gy), write16(g + 4, gz);
"""))

def motion_rate(edit):
    """The motion sensors at their own rate. The console samples the gyroscope 101 times a second (the
    accelerometer 104: here together); they came with the buttons, 60 times. Programs count on one
    gyroscope sample being 1/100 s of turning (Face Raiders: 0x1f6228), so everything turned 40 % too
    little."""
    edit("hle/hid.cpp",
         ("        // accelerometer and gyroscope (motion_sample)\n",
          "        pad0->signal();\n        pad1->signal();\n"
          "        if (ir_rst_sample) ir_rst_sample(in.buttons, in.cstick_x, in.cstick_y, now);\n    }\n\n"
          "    // accelerometer and gyroscope (motion_sample)\n    void update_motion() {\n"
          "        if (!shared->mapped) return;\n        const uint64_t now = kernel::ticks();\n        uint64_t last;\n"),
         ("        write16(g, gx), write16(g + 2, gy), write16(g + 4, gz);\n\n"
          "        pad0->signal();\n        pad1->signal();\n"
          "        if (ir_rst_sample) ir_rst_sample(in.buttons, in.cstick_x, in.cstick_y, now);\n",
          "        write16(g, gx), write16(g + 2, gy), write16(g + 4, gz);\n\n"),
         ("            update();\n        });\n",
          "            update();\n        });\n"
          "        kernel::schedule_periodic(1000000000ull / 101, [this] { update_motion(); });\n"))


def hid_rules(edit):
    # HID against 3dbrew (HID Services): hid:QTM is the same service (a New 3DS registers it: the New 3DS
    # mode's programs may ask for it). GetGyroscopeLowCalibrateParam gave zeros: for each axis {zero,
    # positive, negative} s16, and with positive = negative = 0 a program scaling the gyroscope by
    # (positive - zero) divided by zero. Now 0 / +6700 / -6700, a calibrated console's range
    edit("hle/hid.cpp",
         ("""            auto r = req.reply(6, 0);
            for (int i = 0; i < 5; i++) r.push(0);
""", """            auto r = req.reply(6, 0);
            const uint16_t unit = 6700, minus = uint16_t(-6700);
            // x {zero, +, -}, y {zero, +, -}, z {zero, +, -}, then padding: in 16-bit halves
            const uint16_t halves[10] = {0, unit, minus, 0, unit, minus, 0, unit, minus, 0};
            for (int i = 0; i < 5; i++) r.push(uint32_t(halves[2 * i]) | uint32_t(halves[2 * i + 1]) << 16);
"""),
         ('register_service({"hid:USER", "hid:SPVR"}', 'register_service({"hid:USER", "hid:SPVR", "hid:QTM"}'))
    # ...and not as an unavailable one any more
    edit("hle/offline.cpp", ('"cam:u", "nfc:u", "ir:USER", "hid:QTM", "gsp::Lcd"', '"cam:u", "nfc:u", "gsp::Lcd"'))

def daemon_service_rules(edit):
    # NDM, BOSS and CECD against 3dbrew (NDM/BOSS/CECD Services), what nearly every game asks at start:
    # - boss GetTaskFinishHandle (0x1F) gives an event (it was missing: a handle of 0 to wait on); a task
    #   never started is in state 5 ("not started"), not 0 ("last run successful", after which a game
    #   reads data that isn't there)
    # - ndm: QueryExclusiveMode (0x03: none), LockState/UnlockState (0x04/0x05), GetCurrentState and
    #   GetTargetState (0x0A/0x0B: suspended, 1), QueryStatus (0x0D: the daemon is idle, 1), the disable
    #   counts (0x0E/0x0F), the scan and retry intervals (0x10-0x13), ClearHalfAwakeMacFilter (0x17)
    # - cecd: Start is 0x0B and Stop 0x0C (0x0D is GetCecInfoBuffer), Delete 0x08, SetData 0x09: success
    edit("hle/stubs.cpp",
         ("""        auto it = outputs.find(req.id());
        if (it == outputs.end()) return unimplemented(*this, req);
""", """        if (name == "boss" && req.id() == 0x001F) { // GetTaskFinishHandle -> an event
            static std::shared_ptr<kernel::Event> finished =
                std::make_shared<kernel::Event>(kernel::ResetType::OneShot, "BOSS task finished");
            auto r = req.reply(1, 2);
            r.push_handles({kernel::add_handle(finished)});
            return;
        }
        if (name == "boss" && (req.id() == 0x0020 || req.id() == 0x0023)) { // GetTaskState/GetTaskStatus
            auto r = req.reply(req.id() == 0x0020 ? 4 : 2, 0);
            r.push(5); // not started
            if (req.id() == 0x0020) r.push(0), r.push(0);
            return;
        }
        auto it = outputs.find(req.id());
        if (it == outputs.end()) return unimplemented(*this, req);
"""),
         ("""                                                                    {0x0016, 1}, // GetDefaultDaemons
""", """                                                                    {0x0016, 1}, // GetDefaultDaemons
                                                                    {0x0003, 1}, // QueryExclusiveMode
                                                                    {0x0004, 0}, // LockState
                                                                    {0x0005, 0}, // UnlockState
                                                                    {0x000C, 0}, // (stubbed)
                                                                    {0x000E, 1}, // GetDaemonDisableCount
                                                                    {0x000F, 1}, // GetSchedulerDisableCount
                                                                    {0x0010, 0}, // SetScanInterval
                                                                    {0x0011, 1}, // GetScanInterval
                                                                    {0x0012, 0}, // SetRetryInterval
                                                                    {0x0013, 1}, // GetRetryInterval
                                                                    {0x0017, 0}, // ClearHalfAwakeMacFilter
"""))
    # GetCurrentState, GetTargetState (suspended) and QueryStatus (idle): a value of 1, not 0
    edit("hle/stubs.cpp",
         ("""        auto it = outputs.find(req.id());
        if (it == outputs.end()) return unimplemented(*this, req);
""", """        if (name == "ndm:u" && (req.id() == 0x000A || req.id() == 0x000B || req.id() == 0x000D)) {
            auto r = req.reply(2, 0);
            r.push(1);
            return;
        }
        auto it = outputs.find(req.id());
        if (it == outputs.end()) return unimplemented(*this, req);
"""))
    edit("hle/cecd.cpp",
         ("""        case 0x000C: // Start(command)
        case 0x000D: // Stop(command)
""", """        case 0x000B: // Start(command)
        case 0x000C: // Stop(command)
        case 0x000D: // GetCecInfoBuffer: nothing written
        case 0x0008: // Delete
"""))

def apt_rules(edit):
    # The application's APT against 3dbrew (NS and APT Services): every command of the table answers
    # as on a console instead of with zeros. What isn't a real thing here (resident applets, DSP sleep,
    # debug commands) succeeds; what returns something returns what a console would:
    # - CancelParameter (0x0F) drops the waiting parameter and says whether there was one
    # - Get/SetPreparationState (0x13/0x14), GetLastSignaledAppletId (0x07: the HOME Menu),
    #   CountRegisteredApplet (0x08), GetAttribute (0x0A)
    # - PrepareToStartNewestHomeMenu (0x1A) fails as on a console that has its menu
    # - StartSystemApplet (0x1F) from an application (the Browser, Miiverse...): it isn't run over the
    #   application here, so it ends at once like a missing library applet (WakeupByExit)
    # - Close/JumpToApplication (0x27, 0x24) and the deliver argument (SendDeliverArg 0x34,
    #   ReceiveDeliverArg 0x35): kept in a global SDL property, so the next program reads it as on
    #   a console (a game restarting itself, a demo passing data to the full game)
    # - GetProgramIdOnApplicationJump (0x33), GetStartupArgument (0x51), Load/StoreSysMenuArg
    #   (0x36/0x37), ReceiveCaptureBufferInfo (0x41), GetCaptureInfo (0x4A), GetAppletProgramInfo
    #   (0x4D), GetScreenCapturePostPermission (0x56), GetProgramID (0x58), 0x54 (media), Wrap1/Unwrap1
    #   (0x52/0x53: as Wrap/Unwrap), IsStandardMemoryLayout (0x104), IsTitleAllowed (0x105)
    edit("hle/apt.cpp",
         ('#include "apt_wrap.h"\n', '#include "apt_wrap.h"\n#include "dump.h"\n#include <SDL3/SDL.h>\n'),
         ("""        case 0x0046:   // Wrap(output size, input size, nonce offset, nonce size, input, output)
        case 0x0047: {""", """        case 0x0046:   // Wrap(output size, input size, nonce offset, nonce size, input, output)
        case 0x0052:   // Wrap1
        case 0x0053:   // Unwrap1
        case 0x0047: {"""),
         ("const bool ok = req.id() == 0x0046 ? apt_wrap::wrap", "const bool ok = (req.id() == 0x0046 || req.id() == 0x0052) ? apt_wrap::wrap"),
         ("""    uint32_t cpu_time_limit = 0;
""", """    uint32_t cpu_time_limit = 0;
    uint32_t preparation_state = 0, capture_post_permission = 0;
    // a blob that outlives this module (the next program reads it): hex in a global SDL property
    static void keep(const char *name, const std::vector<uint8_t> &data) {
        SDL_SetStringProperty(SDL_GetGlobalProperties(), name, hex(data.data(), uint32_t(data.size())).c_str());
    }
    static std::vector<uint8_t> kept(const char *name) {
        std::vector<uint8_t> out;
        const char *s = SDL_GetStringProperty(SDL_GetGlobalProperties(), name, "");
        for (size_t i = 0; s[i] && s[i + 1]; i += 2) out.push_back(uint8_t(std::strtoul(std::string(s + i, 2).c_str(), nullptr, 16)));
        return out;
    }
    static std::vector<uint8_t> bytes_at(uint32_t address, uint32_t size) {
        std::vector<uint8_t> v(size);
        if (size && address) std::memcpy(v.data(), mem::ptr(address), size);
        return v;
    }
    // the deliver argument: source program (8), parameter size (4), HMAC size (4), parameter, HMAC
    void send_deliver_arg(uint32_t param_size, uint32_t hmac_size, uint32_t param_at, uint32_t hmac_at) {
        param_size = std::min<uint32_t>(param_size, 0x300), hmac_size = std::min<uint32_t>(hmac_size, 0x20);
        std::vector<uint8_t> blob(16);
        const uint64_t self = dump().program_id();
        std::memcpy(blob.data(), &self, 8), std::memcpy(blob.data() + 8, &param_size, 4), std::memcpy(blob.data() + 12, &hmac_size, 4);
        auto p = bytes_at(param_at, param_size), h = bytes_at(hmac_at, hmac_size);
        blob.insert(blob.end(), p.begin(), p.end()), blob.insert(blob.end(), h.begin(), h.end());
        keep("home.deliver_arg", blob);
        LOG("apt: deliver argument kept (%u + %u bytes)", param_size, hmac_size);
    }
"""),
         ("""        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

void register_apt()""", """        case 0x0004: // Finalize
        case 0x0010: // DebugFunc
        case 0x0011: // MapProgramIdForDebug
        case 0x0012: // SetHomeMenuAppletIdForDebug
        case 0x0019: // PrepareToStartSystemApplet
        case 0x001D: // CancelApplication
        case 0x0020: // StartNewestHomeMenu
        case 0x0022: // PrepareToCloseApplication(cancel preload)
        case 0x0023: // PrepareToJumpToApplication(exiting)
        case 0x0025: // PrepareToCloseLibraryApplet
        case 0x0026: // PrepareToCloseSystemApplet
        case 0x0028: // CloseLibraryApplet
        case 0x0029: // CloseSystemApplet
        case 0x002A: // OrderToCloseSystemApplet
        case 0x002D: // PrepareToLeaveHomeMenu
        case 0x002E: // LeaveHomeMenu
        case 0x002F: // PrepareToLeaveResidentApplet
        case 0x0030: // LeaveResidentApplet
        case 0x0038: // PreloadResidentApplet
        case 0x0039: // PrepareToStartResidentApplet
        case 0x003A: // StartResidentApplet
        case 0x003C: // SendDspSleep
        case 0x003D: // SendDspWakeUp
        case 0x003F: // ReplySleepNotificationComplete
        case 0x0042: // SleepSystem
        case 0x0048: // GetProgramInfo (APT:S)
        case 0x004C: // SetFatalErrDispMode
        case 0x0057: // WakeupApplication2
            LOG_IPC("APT %#06x: done", req.id());
            req.reply(1, 0);
            break;
        case 0x0049: // Reboot (APT:S)
        case 0x004E: // HardwareResetAsync
            LOG("apt: the application restarts the console");
            SDL_SetBooleanProperty(SDL_GetGlobalProperties(), "home.restart", true);
            req.reply(1, 0);
            break;
        case 0x0027: // CloseApplication(parameter size, handle, parameter)
            if (req.arg(0)) send_deliver_arg(req.arg(0), 0, req.in[4], 0);
            LOG("apt: the application closes itself");
            req.reply(1, 0);
            break;
        case 0x0024: { // JumpToApplication(parameter size, handle, parameter): the application restarts
            if (req.arg(0)) send_deliver_arg(req.arg(0), 0, req.in[4], 0);
            const uint64_t self = dump().program_id();
            LOG("apt: the application restarts (%016llx)", (unsigned long long)self);
            req.reply(1, 0);
            if (self && apt_application_jump) apt_application_jump(self);
            break;
        }
        case 0x0007: { // GetLastSignaledAppletId
            auto r = req.reply(2, 0);
            r.push(APPID_HOMEMENU);
            break;
        }
        case 0x0008: { // CountRegisteredApplet
            auto r = req.reply(2, 0);
            r.push(2); // the HOME Menu and the application
            break;
        }
        case 0x000A: { // GetAttribute(app id) -> u8
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x000F: { // CancelParameter(check sender, sender, check receiver, receiver) -> u8 cancelled
            const bool matches = has_parameter && (!(req.arg(0) & 0xFF) || parameter.sender == req.arg(1));
            if (matches) has_parameter = false;
            auto r = req.reply(2, 0);
            r.push(matches ? 1 : 0);
            break;
        }
        case 0x0013: { // GetPreparationState
            auto r = req.reply(2, 0);
            r.push(preparation_state);
            break;
        }
        case 0x0014: // SetPreparationState(state)
            preparation_state = req.arg(0);
            req.reply(1, 0);
            break;
        case 0x001A: // PrepareToStartNewestHomeMenu: the menu is the newest already
            req.reply(1, 0, 0xC8A0CFFC);
            break;
        case 0x001F: { // StartSystemApplet(app id, size, handle, parameter): not run over an application
            const uint32_t size = req.in[5] ? std::min<uint32_t>(req.arg(1), 0x1000) : 0;
            std::vector<uint8_t> data = bytes_at(req.in[6], size);
            LOG("apt: StartSystemApplet(%#x, %#x bytes) from the application: not available, it ends at once",
                req.arg(0), size);
            req.reply(1, 0);
            send_parameter({req.arg(0), 10, 0}); // WakeupByExit
            parameter_data = std::move(data);
            break;
        }
        case 0x0033: { // GetProgramIdOnApplicationJump -> current id, media, new id, media
            auto r = req.reply(7, 0);
            r.push64(dump().program_id());
            r.push(1); // SD
            r.push64(jump_title ? jump_title : dump().program_id());
            r.push(1);
            break;
        }
        case 0x0034: // SendDeliverArg(parameter size, HMAC size, parameter, HMAC)
            send_deliver_arg(req.arg(0), req.arg(1), req.in[4], req.in[6]);
            req.reply(1, 0);
            break;
        case 0x0035: { // ReceiveDeliverArg(parameter size, HMAC size) -> source program, received, buffers
            const auto blob = kept("home.deliver_arg");
            uint64_t source = 0;
            uint32_t param_size = 0, hmac_size = 0;
            const bool received = blob.size() >= 16;
            if (received) {
                std::memcpy(&source, blob.data(), 8), std::memcpy(&param_size, blob.data() + 8, 4);
                std::memcpy(&hmac_size, blob.data() + 12, 4);
            }
            std::vector<uint8_t> param(req.arg(0), 0), mac(req.arg(1), 0);
            if (received) {
                std::copy_n(blob.begin() + 16, std::min<size_t>(param.size(), param_size), param.begin());
                if (blob.size() >= 16 + param_size)
                    std::copy_n(blob.begin() + 16 + param_size, std::min<size_t>(mac.size(), std::min<size_t>(hmac_size, blob.size() - 16 - param_size)), mac.begin());
            }
            auto r = req.reply(4, 4);
            r.push64(source);
            r.push(received ? 1 : 0);
            req.push_static_buffer(r, 0, param.data(), uint32_t(param.size()));
            req.push_static_buffer(r, 1, mac.data(), uint32_t(mac.size()));
            LOG("apt: ReceiveDeliverArg -> %s", received ? "the argument kept for it" : "none");
            break;
        }
        case 0x0036: { // LoadSysMenuArg(size) -> buffer
            auto arg = kept("home.sys_menu_arg");
            arg.resize(std::min<uint32_t>(req.arg(0), 0x40), 0);
            auto r = req.reply(1, 2);
            req.push_static_buffer(r, 0, arg.data(), uint32_t(arg.size()));
            break;
        }
        case 0x0037: // StoreSysMenuArg(size, buffer)
            keep("home.sys_menu_arg", bytes_at(req.in[3], std::min<uint32_t>(req.arg(0), 0x40)));
            req.reply(1, 0);
            break;
        case 0x0041:   // ReceiveCaptureBufferInfo(size) -> size, buffer
        case 0x004A: { // GetCaptureInfo(size) -> the same
            std::vector<uint8_t> info(std::min<uint32_t>(req.arg(0), 0x40), 0);
            std::copy_n(capture_request.begin(), std::min(capture_request.size(), info.size()), info.begin());
            auto r = req.reply(2, 2);
            r.push(uint32_t(info.size()));
            req.push_static_buffer(r, 0, info.data(), uint32_t(info.size()));
            break;
        }
        case 0x004D: { // GetAppletProgramInfo(id, flags) -> title version
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0051: { // GetStartupArgument(size, type) -> exists, buffer: none (started from the menu)
            std::vector<uint8_t> none(std::min<uint32_t>(req.arg(0), 0x1000), 0);
            auto r = req.reply(2, 2);
            r.push(0);
            req.push_static_buffer(r, 0, none.data(), uint32_t(none.size()));
            break;
        }
        case 0x0054: { // (unknown) -> media type
            auto r = req.reply(2, 0);
            r.push(1); // SD
            break;
        }
        case 0x0056: { // GetScreenCapturePostPermission
            auto r = req.reply(2, 0);
            r.push(capture_post_permission);
            break;
        }
        case 0x0058: { // GetProgramID(process) -> u64
            auto r = req.reply(3, 0);
            r.push64(dump().program_id());
            break;
        }
        case 0x0104:   // IsStandardMemoryLayout
        case 0x0105: { // IsTitleAllowed
            auto r = req.reply(2, 0);
            r.push(1);
            break;
        }
        default:
            unimplemented(*this, req);
        }
    }
};

} // namespace

void register_apt()"""))
    edit("hle/apt.cpp",
         ("""        case 0x0055: // SetScreenCapPostPermission(permission)
""", """        case 0x0055: // SetScreenCapPostPermission(permission)
            capture_post_permission = req.arg(0);
"""))

def svc_complete(edit):
    # The rest of the SVC table (3dbrew: SVC) that a program may call, so none answers "not
    # implemented" by surprise:
    # - DMA between processes (0x55 StartInterProcessDma, 0x56 StopDma, 0x57 GetDmaState, 0x58
    #   RestartDma): one process here, so the copy is done at once and the transfer reads as done
    #   (state 4); its handle is a signaled event
    # - 0x34 OpenThread (a thread of this process by id), 0x65 GetProcessList (this one), 0x66
    #   GetThreadList (the live threads), 0x7D QueryProcessMemory (QueryMemory of this process)
    # - 0x3E ControlPerformanceCounter, 0x59 SetGpuProt, 0x5A SetWifiEnabled, 0x7C KernelSetState:
    #   accepted; 0x76 TerminateProcess of this process ends it like ExitProcess
    edit("kernel/svc.cpp",
         ("""    default: {
        static std::atomic<uint64_t> told[4];""", """    case 0x55: { // StartInterProcessDma(dst process, dst, src process, src, size, config) -> handle
        const uint32_t dst = c->r[2], src = c->r[0], size = c->r[4];
        static std::atomic<bool> told{false};
        if (!told.exchange(true))
            LOG("[svc] StartInterProcessDma: %#x bytes from %08x to %08x, copied at once (config at %08x)", size, src,
                dst, c->r[5]);
        if (size && mem::ptr(dst) && mem::ptr(src)) std::memmove(mem::ptr(dst), mem::ptr(src), size);
        auto done = std::make_shared<Event>(ResetType::Sticky, "DMA");
        done->signaled = true;
        c->r[1] = add_handle(done);
        return RESULT_OK;
    }
    case 0x56: return RESULT_OK; // StopDma
    case 0x57: c->r[1] = 4; return RESULT_OK; // GetDmaState: done
    case 0x58: // RestartDma(dma, dst, src, size, flags)
        if (c->r[3] && mem::ptr(c->r[1]) && mem::ptr(c->r[2])) std::memmove(mem::ptr(c->r[1]), mem::ptr(c->r[2]), c->r[3]);
        return RESULT_OK;
    case 0x34: { // OpenThread(process, thread id) -> handle
        for (auto &t : k().threads)
            if (t->id == c->r[2] && t->state != ThreadState::Dead) {
                c->r[1] = add_handle(t);
                return RESULT_OK;
            }
        return 0xD9001BF7; // not found
    }
    case 0x65: { // GetProcessList(ids, max) -> count
        if (c->r[2] >= 1 && c->r[1]) mem::write32(c->r[1], 1);
        c->r[1] = 1;
        return RESULT_OK;
    }
    case 0x66: { // GetThreadList(ids, max, process) -> count
        uint32_t n = 0;
        for (auto &t : k().threads)
            if (t->state != ThreadState::Dead) {
                if (n < c->r[2] && c->r[1]) mem::write32(c->r[1] + 4 * n, t->id);
                n++;
            }
        c->r[1] = std::min<uint32_t>(n, c->r[2]);
        return RESULT_OK;
    }
    case 0x7D: // QueryProcessMemory(process, address): this process's
        c->r[2] = c->r[3];
        return query_memory(c);
    case 0x76: // TerminateProcess(process)
        if (c->r[0] == 0xFFFF8001) {
            LOG("process exited (svcTerminateProcess)");
            std::fflush(nullptr);
            host::end(0);
        }
        return RESULT_OK;
    case 0x3E: // ControlPerformanceCounter
        c->r[1] = c->r[2] = 0;
        return RESULT_OK;
    case 0x59: // SetGpuProt
    case 0x5A: // SetWifiEnabled
    case 0x7C: // KernelSetState
        return RESULT_OK;
    default: {
        static std::atomic<uint64_t> told[4];"""))

def y2r_rules(edit):
    # Y2R against 3dbrew (Camera Services, y2r:u):
    # - rotation (0x05: quarter turns clockwise) is applied: the output is the image turned, its width
    #   the input's height for 90 and 270 (it was written unrotated, with a note in the log)
    # - every getter answers what was set: formats, rotation, alignment, dithering, interrupt (0x02-0x0E),
    #   line width and lines (0x1B/0x1D), coefficients (0x1F), a standard one (0x21), alpha (0x23),
    #   dithering weights (0x25), the package parameter (0x2D)
    edit("hle/y2r.cpp",
         ("""                uint32_t index = block_alignment ? pica::tiled_index(x, row, w) : row * w + x;""",
          """                uint32_t ox = x, oy = row, ow = w;
                switch (rotation & 3) {
                case 1: ox = h - 1 - row, oy = x, ow = h; break;
                case 2: ox = w - 1 - x, oy = h - 1 - row; break;
                case 3: ox = row, oy = w - 1 - x, ow = h; break;
                }
                uint32_t index = block_alignment ? pica::tiled_index(ox, oy, ow) : oy * ow + ox;"""),
         ("""            LOG("y2r: rotation %u not implemented; output unrotated", rotation);""",
          """            LOG("y2r: rotation of %u quarter turns", rotation);"""),
         ("""    bool warned_rotation = false;
""", """    bool warned_rotation = false;
    uint8_t spatial_dither = 0, temporal_dither = 0, end_interrupt = 0;
    uint16_t dither_weights[16] = {};
    uint8_t standard = 0;
"""),
         ("""        case 0x0009: case 0x000B: case 0x000D: case 0x0024: case 0x0027: case 0x002B: case 0x002C:
""", """        case 0x0009: spatial_dither = uint8_t(req.arg(0)); req.reply(1, 0); break;
        case 0x000B: temporal_dither = uint8_t(req.arg(0)); req.reply(1, 0); break;
        case 0x000D: end_interrupt = uint8_t(req.arg(0)); req.reply(1, 0); break;
        case 0x0024: // SetDitheringWeightParams(16 x u16)
            for (int i = 0; i < 16; i++) dither_weights[i] = uint16_t(req.arg(i / 2) >> (16 * (i & 1)));
            req.reply(1, 0);
            break;
        case 0x0002: case 0x0004: case 0x0006: case 0x0008: case 0x000A: case 0x000C: case 0x000E:
        case 0x001B: case 0x001D: case 0x0023: {
            uint32_t v = 0;
            switch (req.id()) {
            case 0x0002: v = input_format; break;
            case 0x0004: v = output_format; break;
            case 0x0006: v = rotation; break;
            case 0x0008: v = block_alignment; break;
            case 0x000A: v = spatial_dither; break;
            case 0x000C: v = temporal_dither; break;
            case 0x000E: v = end_interrupt; break;
            case 0x001B: v = line_width; break;
            case 0x001D: v = lines; break;
            case 0x0023: v = alpha; break;
            }
            auto r = req.reply(2, 0);
            r.push(v);
            break;
        }
        case 0x001F:   // GetCoefficientParams -> 8 x s16
        case 0x0021: { // GetStandardCoefficientParams(index) -> 8 x s16
            const int16_t *c = req.id() == 0x001F ? coefficients : STANDARD_COEFFICIENTS[std::min<uint32_t>(req.arg(0), 3)];
            auto r = req.reply(5, 0);
            for (int i = 0; i < 4; i++) r.push(uint32_t(uint16_t(c[2 * i])) | uint32_t(uint16_t(c[2 * i + 1])) << 16);
            break;
        }
        case 0x0025: { // GetDitheringWeightParams -> 16 x u16
            auto r = req.reply(9, 0);
            for (int i = 0; i < 8; i++) r.push(uint32_t(dither_weights[2 * i]) | uint32_t(dither_weights[2 * i + 1]) << 16);
            break;
        }
        case 0x002D: { // GetPackageParameter
            auto r = req.reply(4, 0);
            r.push(uint32_t(input_format) | uint32_t(output_format) << 8 | uint32_t(rotation) << 16 | uint32_t(block_alignment) << 24);
            r.push(uint32_t(line_width) | uint32_t(lines) << 16);
            r.push(uint32_t(standard) | uint32_t(alpha) << 16);
            break;
        }
        case 0x0027: case 0x002B: case 0x002C:
"""),
         ("""            if (req.arg(0) < 4) std::memcpy(coefficients, STANDARD_COEFFICIENTS[req.arg(0)], sizeof coefficients);
            req.reply(1, 0);""", """            if (req.arg(0) < 4) std::memcpy(coefficients, STANDARD_COEFFICIENTS[req.arg(0)], sizeof coefficients);
            standard = uint8_t(req.arg(0));
            req.reply(1, 0);"""))

def keep_other_settings(edit):
    # userdata/settings.ini is shared with the host: Settings::save rewrote the whole
    # file with its own keys and dropped the others (console_serial=, discord_client_id=,
    # system_model=...); now only its own keys are rewritten
    edit("frontend/settings.cpp",
         ("#include <map>\n", "#include <map>\n#include <set>\n#include <sstream>\n"),
         ("    std::ofstream f(file());\n", r"""    // the file is shared (the HOME Menu, its host): only this program's keys are rewritten,
    // the lines it doesn't know (console_serial=, discord_client_id=, system_model=...) stay
    std::ostringstream f;
    struct KeepOthers {
        std::ostringstream &out;
        ~KeepOthers() {
            std::string text = out.str();
            std::set<std::string> mine;
            for (size_t at = 0; at < text.size();) {
                size_t end = text.find('\n', at);
                if (end == std::string::npos) end = text.size();
                const std::string line = text.substr(at, end - at);
                if (const auto eq = line.find('='); eq != std::string::npos) mine.insert(line.substr(0, eq));
                at = end + 1;
            }
            {
                std::ifstream old(file());
                for (std::string line; std::getline(old, line);) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    const auto eq = line.find('=');
                    if (eq == std::string::npos || mine.count(line.substr(0, eq))) continue;
                    text += line + "\n";
                }
            }
            std::ofstream(file()) << text;
        }
    } keep_others{f};
"""))

def loop_preemption(edit):
    """Minecraft's main thread (0x30) waited in a loop without calls or SVCs for its worker threads
    (0x1a, 0x20), ready but never given the CPU: preemption and stopping were checked only at the entry
    of a recompiled function, and a loop that calls nothing never gets there; on the console the
    timer interrupt takes the CPU from it. recomp-titles (home_menu/prepare_recomp.py) puts
    RECOMP_LOOP before every jump back inside a function: the same check as RECOMP_ENTER, on the same
    flag (preemption wanted or the kernel stopping). And every 100 ms the scheduler's watchdog asks for
    preemption again if a ready thread has priority over the running one (a request taken and lost)."""
    edit("../include/recomp.h",
         ("""#else
#define RECOMP_ENTER(ctx, addr) ((void)0)
#endif
""", """#else
#define RECOMP_ENTER(ctx, addr) ((void)0)
#endif
/* at every jump back inside a function (recomp-titles): preemption and stopping, as at a call */
extern volatile int recomp_stop_flag;
#define RECOMP_LOOP(ctx, addr) do { if (__builtin_expect(recomp_stop_flag, 0)) recomp_trace_enter(ctx, addr); } while (0)
"""))
    edit("kernel/kernel.cpp",
         ("namespace kernel {\n\nnamespace {\n", "namespace kernel {\n\nvoid request_preemption();\n\nnamespace {\n"),
         ("""    const uint64_t last = svc_ticks.load(std::memory_order_relaxed);
    if (last && now > last""", """    for (auto &t : k().threads)
        if (t->state == ThreadState::Ready && t->priority < k().current->priority) {
            request_preemption();
            break;
        }
    const uint64_t last = svc_ticks.load(std::memory_order_relaxed);
    if (last && now > last"""))

def cro_overlays(edit):
    """CRO modules have a table of their own (home_menu/cro.py merge): a game can load several modules
    one after another at the same address (Mario Party: The Top 100, mod_boot and mod_menu at
    0x87d000). Each table registers itself when the DLL loads (recomp_register_overlay); ldr:ro
    (home_menu/ldr_ro.cpp) activates the one of the module it loads, by its name and address, and
    the lookup of an address looks in the active ones first. Titles built before keep their modules in
    the program's table, which is still looked in after."""
    edit("../include/recomp.h",
         ("""extern const size_t recomp_function_count;
""", """extern const size_t recomp_function_count;
/* a CRO module's functions (home_menu/cro.py), used while ldr:ro has it loaded at that address */
void recomp_register_overlay(const char *name, uint32_t mapping, uint32_t start, uint32_t end,
                             const RecompEntry *entries, size_t count);
/* the same, for one recompiled for any address: `mapping` is only what its entries are relative to, and
   *base is where ldr:ro has it */
void recomp_register_movable(const char *name, uint32_t *base, uint32_t mapping, uint32_t start, uint32_t end,
                             const RecompEntry *entries, size_t count);
"""))
    edit("kernel/kernel.cpp",
         ("""RecompFn lookup(uint32_t addr) {
    addr &= ~1u;
    const RecompEntry *begin""", """struct Overlay {
    std::string name;
    uint32_t mapping, start, end;
    const RecompEntry *entries;
    size_t count;
    std::atomic<bool> active{false};
    uint32_t *base = nullptr;       // a movable one's (home_menu/cro.py): where it is now
    std::atomic<uint32_t> moved{0}; // and how far that is from the addresses of its entries
};
// filled while the DLL loads, before any thread runs; only `active` changes after
std::vector<Overlay *> &overlays() {
    static std::vector<Overlay *> all;
    return all;
}
std::atomic<int> active_overlays{0};
// the active ones (few: a game can have a hundred modules built), what lookup goes through. Super Smash
// Bros. has a stage, its fighters, items and enemies loaded together
constexpr int ACTIVE = 128;
std::atomic<Overlay *> active_list[ACTIVE];
std::atomic<uint32_t> overlay_generation{0}; // for interpreter.cpp's memory of them

} // namespace (for ldr_ro.cpp)

// ldr:ro loaded (or unloaded) the module `name` at `mapping`: true if it has a table here
bool set_overlay(const std::string &name, uint32_t mapping, bool on) {
    bool found = false;
    for (Overlay *o : overlays()) {
        if (!o->base || o->name != name) continue;
        const bool here = o->active.load() && *o->base == mapping;
        if (on ? o->active.load() && !here : !here) continue; // loaded twice: the second is interpreted
        if (on) *o->base = mapping, o->moved.store(mapping - o->mapping);
        if (o->active.exchange(on) != on) active_overlays += on ? 1 : -1;
        found = true;
    }
    for (Overlay *o : overlays()) {
        if (o->base || o->mapping != mapping) continue;
        const bool mine = o->name == name;
        // another module at the same address stops being looked in
        const bool now = on ? mine : (mine ? false : o->active.load());
        if (o->active.exchange(now) != now) active_overlays += now ? 1 : -1;
        found |= mine;
    }
    int n = 0;
    for (Overlay *o : overlays())
        if (o->active.load() && n < ACTIVE) active_list[n++].store(o);
    while (n < ACTIVE) active_list[n++].store(nullptr);
    overlay_generation++;
    return found;
}

namespace {

RecompFn lookup(uint32_t addr) {
    addr &= ~1u;
    if (active_overlays.load(std::memory_order_relaxed))
        for (const auto &slot : active_list) {
            Overlay *o = slot.load(std::memory_order_acquire);
            if (!o) break;
            const uint32_t at = addr - o->moved.load(std::memory_order_relaxed);
            if (at >= o->start && at < o->end) {
                auto it = std::lower_bound(o->entries, o->entries + o->count, at,
                                           [](const RecompEntry &e, uint32_t a) { return e.addr < a; });
                if (it != o->entries + o->count && it->addr == at) return it->fn;
            }
        }
    const RecompEntry *begin"""),
         ("""void recomp_call_indirect(Ctx *ctx, uint32_t target) {""",
          """void recomp_register_overlay(const char *name, uint32_t mapping, uint32_t start, uint32_t end,
                             const RecompEntry *entries, size_t count) {
    auto *o = new kernel::Overlay;
    o->name = name, o->mapping = mapping, o->start = start, o->end = end, o->entries = entries, o->count = count;
    kernel::overlays().push_back(o);
}

void recomp_register_movable(const char *name, uint32_t *base, uint32_t mapping, uint32_t start, uint32_t end,
                             const RecompEntry *entries, size_t count) {
    recomp_register_overlay(name, mapping, start, end, entries, count);
    kernel::overlays().back()->base = base;
}

void recomp_call_indirect(Ctx *ctx, uint32_t target) {"""))


def interpreted_code(edit):
    """Code that wasn't recompiled runs in an interpreter (home_menu/interpreter.cpp) instead of ending
    the program: a function only reached through a pointer the recompiler didn't take for one, or a CRO
    module this title's DLL doesn't have yet. module.cpp still learns the address, for the next build.
    HOME_INTERPRET=<first>-<end> (hex) hides the recompiled functions of a range, to test it with a
    program that has them."""
    edit("kernel/kernel.cpp",
         ("""RecompFn lookup(uint32_t addr) {
    addr &= ~1u;
""", """// HOME_INTERPRET=<first>-<end>
struct Hidden {
    uint32_t from = 1, to = 0;
    Hidden() {
        if (const char *s = std::getenv("HOME_INTERPRET")) std::sscanf(s, "%x-%x", &from, &to);
    }
} const hidden;

RecompFn lookup(uint32_t addr) {
    addr &= ~1u;
    if (addr >= hidden.from && addr < hidden.to) [[unlikely]] return nullptr;
"""),
         ("""    RecompFn fn = lookup(t->entry);
    if (!fn) fatal("thread entry %08x was not recompiled", t->entry);
    lk.unlock();
    fn(&t->ctx);
""", """    lk.unlock();
    recomp_call_indirect(&t->ctx, t->entry);
"""),
         ("""    RecompFn fn = lookup(game.entry);
    if (!fn) fatal("entry point %08x was not recompiled", game.entry);
""", ""),
         ("""    lk.unlock();
    fn(&main->ctx);
    LOG("main thread returned""", """    lk.unlock();
    recomp_call_indirect(&main->ctx, game.entry);
    LOG("main thread returned"""),
         ("""void (*missing_code)(uint32_t target, uint32_t lr) = nullptr; // home_menu/module.cpp
}
""", """void (*missing_code)(uint32_t target, uint32_t lr) = nullptr; // home_menu/module.cpp

// a program's text and its CRO modules are below the heap
bool code_at(uint32_t addr) { return addr >= 0x00100000 && addr < 0x08000000 && mem::is_committed(addr); }

// told and learned once each
bool first_time_missing(uint32_t target) {
    static thread_local uint32_t known[1024];
    uint32_t &k = known[(target >> 1) & 1023];
    if (k == target) return false;
    k = target;
    static std::mutex lock;
    static std::set<uint32_t> seen;
    std::lock_guard lk(lock);
    return seen.insert(target).second;
}

struct InterpreterHooks {
    InterpreterHooks() {
        interpreter::hooks.lookup = [](uint32_t a) { return lookup(a); };
        interpreter::hooks.code_at = code_at;
        interpreter::hooks.generation = &overlay_generation;
    }
} const interpreter_hooks;
}
"""),
         ("""    if (!fn && kernel::missing_code) kernel::missing_code(target, ctx->r[14]);
    if (!fn)
""", """    if (!fn && kernel::code_at(target & ~1u)) {
        if (kernel::first_time_missing(target)) {
            if (target < 0x06000000) LOG("interpreter: %08x wasn't recompiled (lr=%08x): it is interpreted", target, ctx->r[14]);
            if (kernel::missing_code) kernel::missing_code(target, ctx->r[14]);
        }
        interpreter::run(ctx, target);
        return;
    }
    if (!fn)
"""))
    edit("kernel/kernel.cpp",
         ('#include "game_code.h"\n', '#include "game_code.h"\n#include "interpreter.h"\n#include <cstdio>\n#include <mutex>\n#include <set>\n'))


def call_log(edit):
    """The control command `calls <ms>` writes every recompiled function the program enters in that time to
    the file of HOME_CALLS_LOG: thread, function, lr, sp, r0 (the last 500 000 calls). `calls 0`: until the end
    (HOME_RUN_SECONDS). HOME_CALLS_RANGE=
    <first>-<end> keeps only those of that code; HOME_CALLS_WORDS=<address>,... adds up to 6 words of memory. It uses the check each function already does
    for preemption (recomp_stop_flag), so a title needs no build of its own to be looked at."""
    edit("log.cpp",
         ('extern "C" void recomp_trace_enter(const Ctx *ctx, uint32_t addr) {\n',
          """#include "kernel/kernel.h"
namespace {
struct Call { uint32_t thread, addr, lr, sp, r0, words[6]; };
std::vector<Call> calls;
uint64_t calls_seen = 0;
constexpr size_t CALLS = 500000;
uint32_t calls_first = 0, calls_end = 0xFFFFFFFFu, calls_words[6] = {};
std::mutex calls_lock;
}
namespace kernel {
std::atomic<uint64_t> calls_until{0};
void log_calls(uint32_t ms) {
    if (!std::getenv("HOME_CALLS_LOG")) return;
    if (const char *range = std::getenv("HOME_CALLS_RANGE")) std::sscanf(range, "%x-%x", &calls_first, &calls_end);
    if (const char *w = std::getenv("HOME_CALLS_WORDS"))
        std::sscanf(w, "%x,%x,%x,%x,%x,%x", calls_words, calls_words + 1, calls_words + 2, calls_words + 3, calls_words + 4, calls_words + 5);
    calls_until.store(ms ? ticks() + ns_to_ticks(uint64_t(ms) * 1000000) : UINT64_MAX);
    recomp_stop_flag = 1;
}
// writes what there is and ends it
void write_calls() {
    std::lock_guard lk(calls_lock);
    if (!calls_until.exchange(0)) return;
    if (std::FILE *f = std::fopen(std::getenv("HOME_CALLS_LOG"), "w")) {
        for (size_t i = 0; i < calls.size(); i++) {
            const Call &c = calls[(calls_seen + i) % calls.size()];
            std::fprintf(f, "%u %08x %08x %08x %08x", c.thread, c.addr, c.lr, c.sp, c.r0);
            for (int w = 0; w < 6 && calls_words[w]; w++) std::fprintf(f, " %08x", c.words[w]);
            std::fprintf(f, "\\n");
        }
        std::fclose(f);
    }
    calls.clear(), calls_seen = 0;
}
}
static void note_call(const Ctx *ctx, uint32_t addr) {
    std::unique_lock lk(calls_lock);
    const uint64_t until = kernel::calls_until.load();
    if (!until) return;
    const kernel::Thread *t = kernel::current_thread();
    if (addr >= calls_first && addr < calls_end) {
        Call c{t ? t->id : 0, addr, ctx->r[14], ctx->r[13], ctx->r[0], {}};
        for (int i = 0; i < 6; i++)
            if (calls_words[i]) c.words[i] = rd32(calls_words[i]);
        if (calls.size() < CALLS) calls.push_back(c);
        else calls[calls_seen % CALLS] = c;
        calls_seen++;
    }
    if (kernel::ticks() < until) return;
    lk.unlock();
    kernel::write_calls();
}

extern "C" void recomp_trace_enter(const Ctx *ctx, uint32_t addr) {
    if (kernel::calls_until.load(std::memory_order_relaxed)) [[unlikely]] note_call(ctx, addr);
"""))
    edit("kernel/kernel.cpp",
         ("    if (!guest_stop.load(std::memory_order_relaxed)) recomp_stop_flag = 0;",
          "    if (!guest_stop.load(std::memory_order_relaxed) && !calls_until.load(std::memory_order_relaxed)) recomp_stop_flag = 0;"),
         ("std::atomic<bool> preempt_wanted{false};\n",
          "std::atomic<bool> preempt_wanted{false};\nextern std::atomic<uint64_t> calls_until; // log.cpp\n"))
    edit("frontend/sdl.cpp",
         ('            } else if (w == "log") {\n',
          '            } else if (w == "calls" && std::sscanf(line.c_str(), "%*s %d", &a) == 1) {\n'
          '                kernel::log_calls(uint32_t(a));\n'
          '            } else if (w == "log") {\n'))
    edit("kernel/kernel.h", ("void make_ready(Thread *t);\n", "void make_ready(Thread *t);\nvoid log_calls(uint32_t ms);\nvoid write_calls();\n"))


def linear_base(edit):
    """Where the linear heap is mapped, as the console's kernel decides: at 0x30000000 for a program made
    for system 8.0 or later (the kernel version in its ExHeader, 2.44 = 0x22C), at 0x14000000 for an
    older one. It was always 0x14000000. Minecraft takes a texture under 0x1F600000 for one in VRAM and
    asks for a DMA per row: 128 requests in a list with room for 128, which overwrote the list after it,
    and the picture stopped when the world opened. Set before the program starts (module.cpp)."""
    edit("memory.h",
         ("constexpr uint32_t LINEAR_BASE = 0x14000000; // FCRAM linear heap (old 3DS mapping)\n",
          "inline uint32_t LINEAR_BASE = 0x14000000; // FCRAM linear heap: 0x30000000 for newer programs (module.cpp)\n"))


def memory_transfers(edit):
    """Display transfers into memory (not to a screen) in one trip: the GPU shrinks and turns the part
    that is copied, and only that comes back, already in lines. Nintendo 3DS Camera records video so,
    40 pictures a second; bringing back every surface at that address, in tiles, took 22 ms each."""
    edit("video/gpu/gpu.cpp",
         ("bool display_transfer(uint32_t in, uint32_t out, uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h,\n",
          """bool transfer_to_memory(uint32_t in, uint32_t out, uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h,
                        uint32_t flags) {
    if (flags & 0x22) return false; // from lines, or tiles to tiles
    const uint32_t p = to_physical(in), hs = (flags >> 24 & 3) ? 1 : 0, vs = (flags >> 24 & 3) == 2 ? 1 : 0;
    const uint32_t w = out_w >> hs, h = out_h >> vs, format = (flags >> 12) & 7;
    if (!w || !h || out_w > in_w || out_h > in_h) return false;
    flush();
    Surface *src = nullptr;
    uint32_t row = 0;
    for (auto &s : surfaces) {
        const uint32_t strip = s->width * s->bpp() * 8;
        if (s->depth || !s->drawn || s->shadow_map || s->width != in_w || s->format != ((flags >> 8) & 7) || p < s->addr ||
            (p - s->addr) % strip || (p - s->addr) / strip * 8 + out_h > s->height)
            continue;
        if (!src || s->drawn_at > src->drawn_at) src = s.get(), row = (p - s->addr) / strip * 8;
    }
    if (!src || overwritten(src)) return false;
    for (auto &s : surfaces) // something else was drawn over it since
        if (s.get() != src && s->drawn && !s->depth && s->drawn_at > src->drawn_at && s->addr < p + in_w * out_h * src->bpp() &&
            p < s->addr + s->bytes())
            return false;
    const int64_t t0 = now_ns();
    static SDL_GPUTexture *tmp = nullptr;
    static SDL_GPUTransferBuffer *tb = nullptr;
    static uint32_t tmp_w = 0, tmp_h = 0;
    if (tmp_w != w || tmp_h != h || !tmp || !tb) {
        if (tmp) SDL_ReleaseGPUTexture(dev, tmp);
        if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
        tmp = make_texture(w, h, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
        SDL_GPUTransferBufferCreateInfo tbi{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, w * h * 4, 0};
        tb = SDL_CreateGPUTransferBuffer(dev, &tbi);
        tmp_w = w, tmp_h = h;
    }
    SDL_GPUCommandBuffer *cmd = tmp && tb ? SDL_AcquireGPUCommandBuffer(dev) : nullptr;
    if (!cmd) return false;
    SDL_GPUBlitInfo blit{};
    blit.source.texture = src->tex;
    blit.source.y = (uint32_t(src->margin) + row) * uint32_t(src->scale);
    blit.source.w = out_w * uint32_t(src->scale), blit.source.h = out_h * uint32_t(src->scale);
    blit.destination.texture = tmp;
    blit.destination.w = w, blit.destination.h = h;
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
    blit.filter = SDL_GPU_FILTER_LINEAR;
    blit.flip_mode = (flags & 1) ? SDL_FLIP_VERTICAL : SDL_FLIP_NONE;
    SDL_BlitGPUTexture(cmd, &blit);
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion from{};
    from.texture = tmp, from.w = w, from.h = h, from.d = 1;
    SDL_GPUTextureTransferInfo to{tb, 0, w, h};
    SDL_DownloadFromGPUTexture(copy, &from, &to);
    SDL_EndGPUCopyPass(copy);
    if (SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd)) {
        SDL_WaitForGPUFences(dev, true, &fence, 1);
        SDL_ReleaseGPUFence(dev, fence);
    } else
        SDL_WaitForGPUIdle(dev);
    const auto *rgba = static_cast<const uint8_t *>(SDL_MapGPUTransferBuffer(dev, tb, false));
    const uint32_t bpp = fb_bpp(format);
    uint8_t *guest = phys(out, w * h * bpp);
    if (!guest) guest = mem::ptr(out);
    if (rgba && guest)
        in_parallel(h, [&](size_t begin, size_t end) {
            for (size_t i = begin * w; i < end * w; i++)
                fb_encode(format, {rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]}, guest + i * bpp);
        });
    if (rgba) SDL_UnmapGPUTransferBuffer(dev, tb);
    readbacks++, costs.downloads++, costs.download_ns += now_ns() - t0;
    if (!rgba || !guest) return false;
    invalidate(out, w * h * bpp);
    return true;
}

bool display_transfer(uint32_t in, uint32_t out, uint32_t in_w, uint32_t in_h, uint32_t out_w, uint32_t out_h,
"""),
         ("""    if (!src || !to_lcd) {
        if (top) end_interp_frame();
        return false;
""", """    if (!src || !to_lcd) {
        if (top) end_interp_frame();
        return !to_lcd && transfer_to_memory(in, out, in_w, in_h, out_w, out_h, flags);
"""))


def cpu_log(edit):
    """HOME_CPU_LOG=1: each second, how long each guest thread had the CPU, how long threads that could run
    waited for it and how long nobody had it. Tells a program that computes from one that waits."""
    edit("kernel/kernel.cpp",
         ("""void switch_to(Thread *next) {
    k().current = next;
""", """void log_cpu() {
    static const bool on = std::getenv("HOME_CPU_LOG") != nullptr;
    if (!on) return;
    static std::map<uint32_t, std::pair<uint64_t, uint32_t>> used; // thread, its ticks and turns
    static uint64_t since = ticks(), last = since;
    const uint64_t now = ticks();
    auto &u = used[k().current ? k().current->id : 0];
    u.first += now - last, u.second++;
    last = now;
    if (now - since >= ns_to_ticks(1000000000)) {
        std::string text;
        for (auto &[id, v] : used) {
            char one[64];
            const double ms = v.first * 1000.0 / double(ns_to_ticks(1000000000));
            if (id) std::snprintf(one, sizeof(one), " %u: %.0f (%u)", id, ms, v.second);
            else std::snprintf(one, sizeof(one), " nobody: %.0f (%u)", ms, v.second);
            text += one;
        }
        LOG("cpu: ms of the last second (turns):%s", text.c_str());
        used.clear(), since = now;
    }
}

void switch_to(Thread *next) {
    log_cpu();
    k().current = next;
"""))


def cores(edit):
    """The threads of different cores take turns. One guest thread runs at a time, and by priority alone a
    thread of the system core or of a New 3DS's cores 2 and 3 always beat the main one, or never ran. On a
    console they run at once, and programs count on it: Minecraft's main thread queues an empty job for a
    worker on another core and looks whether the queue of finished ones is empty when it is signalled; the
    worker, with priority, had always put the job there first, and the world never finished loading.
    Within a core, priority decides as before. A thread woken up by one of another core runs right away;
    one that is ready while another core's runs waits a millisecond at most. A thread just created doesn't
    take the CPU from its creator (other_core). Programs with threads on one core only see no change."""
    edit("kernel/kernel.h",
         ("    int32_t priority = 0;\n    uint32_t entry = 0;\n",
          "    int32_t priority = 0;\n    int32_t core = 0;\n    uint64_t ready_since = 0;\n    uint32_t entry = 0;\n"),
         ("void make_ready(Thread *t);\n", "void make_ready(Thread *t);\nvoid set_core(Thread *t, int32_t core); // of a new thread\n"))
    edit("kernel/svc.cpp",
         ('    LOG_SVC("svc %02x at %08x -> %08x", imm, addr, r);\n',
          '    LOG_SVC("%u: svc %02x at %08x (lr %08x) -> %08x  %.2f ms", kernel::current_thread() ? kernel::current_thread()->id : 0, imm, addr, ctx->r[14], r, kernel::ticks() / 268111.856);\n'),
         ("        if (int32_t(c->r[4]) >= 1) other_core_created = true;\n",
          "        if (int32_t(c->r[4]) >= 1) other_core_created = true, set_core(t.get(), int32_t(c->r[4]));\n"))
    edit("kernel/kernel.cpp",
         ("""Thread *pick_next() {
    Thread *best = nullptr;
    for (auto &t : k().threads)
        if (t->state == ThreadState::Ready && t->priority < cpu_floor && (!best || t->priority < best->priority))
            best = t.get();
    return best;
}
""", """int32_t floor_core = 0; // of the thread that draws: the other cores' go on
constexpr int CORES = 4;
constexpr uint64_t CORE_SLICE_NS = 1000000;
bool several_cores = false;
bool core_woken = false; // a thread of another core than the running one was woken up: it runs next

bool can_run(const Thread *t) {
    return t->state == ThreadState::Ready && (t->priority < cpu_floor || t->core != floor_core);
}

// each core's thread is its first by priority; of several cores', the one that has been ready the
// longest. `but`: not that core's
Thread *pick_next(int but = -1) {
    Thread *best[CORES] = {};
    for (auto &t : k().threads)
        if (can_run(t.get()) && t->core != but && (!best[t->core] || t->priority < best[t->core]->priority))
            best[t->core] = t.get();
    Thread *next = nullptr;
    for (Thread *t : best)
        if (t && (!next || t->ready_since < next->ready_since)) next = t;
    return next;
}
"""),
         ("""    k().current = next;
    if (next) {
        next->state""", """    k().current = next;
    core_woken = false;
    if (next) {
        next->state"""),
         ("""    t->state = ThreadState::Ready;
    t->arbiter = nullptr;
    t->arbiter_addr = 0;
    if (!k().current) switch_to(pick_next());
    else if (t->priority < k().current->priority) request_preemption();
}
""", """    t->state = ThreadState::Ready;
    t->ready_since = ticks();
    t->arbiter = nullptr;
    t->arbiter_addr = 0;
    if (!k().current) switch_to(pick_next());
    else if (t->core != k().current->core) core_woken = true, request_preemption();
    else if (t->priority < k().current->priority) request_preemption();
}

void set_core(Thread *t, int32_t core) {
    if (core < 1 || core >= CORES) return;
    t->core = core;
    if (several_cores) return;
    several_cores = true;
    LOG("kernel: thread %u is for core %d: the cores' threads take turns", t->id, core);
    schedule_periodic(CORE_SLICE_NS, [] {
        const Thread *cur = k().current;
        if (!cur || core_woken) return;
        const uint64_t now = ticks();
        for (auto &t : k().threads)
            if (t->core != cur->core && can_run(t.get()) && now - t->ready_since >= ns_to_ticks(CORE_SLICE_NS)) {
                core_woken = true, request_preemption();
                return;
            }
    });
}
"""),
         ("    cpu_floor = cur->priority;\n", "    cpu_floor = cur->priority, floor_core = cur->core;\n"),
         ("""    t->state = ThreadState::Ready;
    if (!k().current) switch_to(pick_next());
    // otherwise""", """    t->state = ThreadState::Ready;
    t->ready_since = ticks();
    if (!k().current) switch_to(pick_next());
    else if (t->core != k().current->core) core_woken = true, request_preemption();
    // otherwise"""),
         ("""    Thread *best = pick_next();
    if (!cur || !best || best->priority >= cur->priority) return;
    cur->state = ThreadState::Ready;
    switch_to(best);""", """    if (!cur) return;
    Thread *best = nullptr;
    for (auto &t : k().threads)
        if (t->core == cur->core && can_run(t.get()) && t->priority < cur->priority && (!best || t->priority < best->priority))
            best = t.get();
    if (!best && core_woken) best = pick_next(cur->core);
    core_woken = false;
    if (!best) return;
    cur->state = ThreadState::Ready;
    cur->ready_since = ticks();
    switch_to(best);"""),
         ("""    cur->state = ThreadState::Ready;
    rotate_to_back(cur);
""", """    cur->state = ThreadState::Ready;
    cur->ready_since = ticks();
    rotate_to_back(cur);
"""),
         ("        if (t->state == ThreadState::Ready && t->priority < k().current->priority) {\n",
          "        if (t->core == k().current->core && t->state == ThreadState::Ready && t->priority < k().current->priority) {\n"))


def fast_textures(edit):
    """Textures decoded a tile at a time, big ones on the vertex threads: NSMB2 rewrites a big one
    nearly every frame, and a texel at a time that took 15 ms of the 16 there are."""
    edit("video/internal.h",
         ("void decode_texture(const Texture &t, uint8_t *rgba);\n",
          "void decode_texture(const Texture &t, uint8_t *rgba);\n"
          "// runs fn(begin, end) over slices of [0, count) on the vertex threads (the PICA's thread only)\n"
          "void in_parallel(size_t count, const std::function<void(size_t, size_t)> &fn);\n"),
         ("#pragma once\n", "#pragma once\n#include <functional>\n"))
    edit("video/pica.cpp",
         ("void stop_workers() {\n",
          "void in_parallel(size_t count, const std::function<void(size_t, size_t)> &fn) { workers().run(count, fn); }\n\nvoid stop_workers() {\n"))
    edit("video/texture.cpp", ("""void decode_texture(const Texture &t, uint8_t *rgba) {
    for (uint32_t y = 0; y < t.height; y++)
        for (uint32_t x = 0; x < t.width; x++) {
            Rgba c = texel(t, x, y);
            uint8_t *o = rgba + (size_t(y) * t.width + x) * 4;
            o[0] = c.r, o[1] = c.g, o[2] = c.b, o[3] = c.a;
        }
}
""", """namespace {

// one texel at a time: what the tile decoder below must match
void decode_slowly(const Texture &t, uint8_t *rgba) {
    for (uint32_t y = 0; y < t.height; y++)
        for (uint32_t x = 0; x < t.width; x++) {
            Rgba c = texel(t, x, y);
            uint8_t *o = rgba + (size_t(y) * t.width + x) * 4;
            o[0] = c.r, o[1] = c.g, o[2] = c.b, o[3] = c.a;
        }
}

// a 4x4 ETC1 block (alpha: its 16 4-bit values, or null) into rows `stride` bytes apart
void etc1_block(const uint8_t *sub, const uint8_t *alpha, uint8_t *out, size_t stride) {
    static constexpr int MODIFIERS[8][2] = {{2, 8}, {5, 17}, {9, 29}, {13, 42}, {18, 60}, {24, 80}, {33, 106}, {47, 183}};
    uint64_t block, alphas = ~0ull;
    std::memcpy(&block, sub, 8);
    if (alpha) std::memcpy(&alphas, alpha, 8);
    int base[2][3];
    if ((block >> 33) & 1) {
        auto delta = [&](int shift) { return int(int64_t(block << (61 - shift)) >> 61); };
        const int r = int((block >> 59) & 31), g = int((block >> 51) & 31), b = int((block >> 43) & 31);
        base[0][0] = expand5(uint32_t(r)), base[0][1] = expand5(uint32_t(g)), base[0][2] = expand5(uint32_t(b));
        base[1][0] = expand5(uint32_t(r + delta(56)) & 31), base[1][1] = expand5(uint32_t(g + delta(48)) & 31);
        base[1][2] = expand5(uint32_t(b + delta(40)) & 31);
    } else {
        for (int k = 0; k < 2; k++) {
            const int shift = k ? 0 : 4;
            base[k][0] = expand4((block >> (56 + shift)) & 15), base[k][1] = expand4((block >> (48 + shift)) & 15);
            base[k][2] = expand4((block >> (40 + shift)) & 15);
        }
    }
    uint32_t colours[2][4]; // half, then sign and size of the modifier
    for (int k = 0; k < 2; k++) {
        const int *m = MODIFIERS[k ? (block >> 34) & 7 : (block >> 37) & 7];
        for (int i = 0; i < 4; i++) {
            const int d = i & 2 ? -m[i & 1] : m[i & 1];
            auto c = [&](int v) { return uint32_t(std::clamp(v + d, 0, 255)); };
            colours[k][i] = c(base[k][0]) | c(base[k][1]) << 8 | c(base[k][2]) << 16;
        }
    }
    const bool flip = (block >> 32) & 1;
    for (uint32_t y = 0; y < 4; y++)
        for (uint32_t x = 0; x < 4; x++) {
            const uint32_t i = 4 * x + y;
            const uint32_t c = colours[(flip ? y : x) >= 2][((block >> i) & 1) | ((block >> (16 + i)) & 1) << 1] |
                               uint32_t(expand4((alphas >> (4 * i)) & 15)) << 24;
            std::memcpy(out + y * stride + x * 4, &c, 4);
        }
}

// tiles [from, to) of rows of 8x8 tiles; read(p) gives a texel from its bytes
template <class Read>
void tiles(const Texture &t, uint8_t *rgba, size_t from, size_t to, uint32_t bits, Read read) {
    static const auto PLACE = [] {
        std::array<uint8_t, 64> at{};
        for (uint32_t y = 0; y < 8; y++)
            for (uint32_t x = 0; x < 8; x++) at[morton8(x, y)] = uint8_t(y << 3 | x);
        return at;
    }();
    const size_t stride = size_t(t.width) * 4;
    for (size_t ty = from; ty < to; ty++)
        for (uint32_t tx = 0; tx < t.width / 8; tx++) {
            const uint8_t *d = t.data + (ty * (t.width / 8) + tx) * 8 * bits;
            uint8_t *out = rgba + ty * 8 * stride + tx * 32;
            for (uint32_t i = 0; i < 64; i++) {
                const Rgba c = read(d, i);
                uint8_t *o = out + (PLACE[i] >> 3) * stride + (PLACE[i] & 7) * 4;
                o[0] = c.r, o[1] = c.g, o[2] = c.b, o[3] = c.a;
            }
        }
}

void decode_rows(const Texture &t, uint8_t *rgba, size_t from, size_t to) {
    const uint8_t *d = t.data;
    switch (t.format) {
    case T_ETC1:
    case T_ETC1A4: {
        const bool alpha = t.format == T_ETC1A4;
        const size_t stride = size_t(t.width) * 4, size = alpha ? 16 : 8;
        for (size_t ty = from; ty < to; ty++)
            for (uint32_t tx = 0; tx < t.width / 8; tx++)
                for (uint32_t k = 0; k < 4; k++) {
                    const uint8_t *sub = d + ((ty * (t.width / 8) + tx) * 4 + k) * size;
                    etc1_block(alpha ? sub + 8 : sub, alpha ? sub : nullptr, rgba + (ty * 8 + (k & 2) * 2) * stride + tx * 32 + (k & 1) * 16, stride);
                }
        return;
    }
    case T_RGBA8: return tiles(t, rgba, from, to, 32, [](const uint8_t *p, uint32_t i) { return fb_decode(FB_RGBA8, p + i * 4); });
    case T_RGB8: return tiles(t, rgba, from, to, 24, [](const uint8_t *p, uint32_t i) { return fb_decode(FB_RGB8, p + i * 3); });
    case T_RGB5A1: return tiles(t, rgba, from, to, 16, [](const uint8_t *p, uint32_t i) { return fb_decode(FB_RGB5A1, p + i * 2); });
    case T_RGB565: return tiles(t, rgba, from, to, 16, [](const uint8_t *p, uint32_t i) { return fb_decode(FB_RGB565, p + i * 2); });
    case T_RGBA4: return tiles(t, rgba, from, to, 16, [](const uint8_t *p, uint32_t i) { return fb_decode(FB_RGBA4, p + i * 2); });
    case T_IA8: return tiles(t, rgba, from, to, 16, [](const uint8_t *p, uint32_t i) { return Rgba{p[i * 2 + 1], p[i * 2 + 1], p[i * 2 + 1], p[i * 2]}; });
    case T_RG8: return tiles(t, rgba, from, to, 16, [](const uint8_t *p, uint32_t i) { return Rgba{p[i * 2 + 1], p[i * 2], 0, 255}; });
    case T_I8: return tiles(t, rgba, from, to, 8, [](const uint8_t *p, uint32_t i) { return Rgba{p[i], p[i], p[i], 255}; });
    case T_A8: return tiles(t, rgba, from, to, 8, [](const uint8_t *p, uint32_t i) { return Rgba{0, 0, 0, p[i]}; });
    case T_IA4: return tiles(t, rgba, from, to, 8, [](const uint8_t *p, uint32_t i) {
        const uint8_t v = expand4(p[i] >> 4);
        return Rgba{v, v, v, expand4(p[i] & 15)};
    });
    case T_I4: return tiles(t, rgba, from, to, 4, [](const uint8_t *p, uint32_t i) {
        const uint8_t v = expand4((i & 1 ? p[i / 2] >> 4 : p[i / 2]) & 15);
        return Rgba{v, v, v, 255};
    });
    default: return tiles(t, rgba, from, to, 4, [](const uint8_t *p, uint32_t i) {
        return Rgba{0, 0, 0, expand4((i & 1 ? p[i / 2] >> 4 : p[i / 2]) & 15)};
    });
    }
}

} // namespace

void decode_texture(const Texture &t, uint8_t *rgba) {
    if (t.format > T_ETC1A4 || t.width % 8 || t.height % 8) return decode_slowly(t, rgba); // small mip levels
    const size_t rows = t.height / 8;
    if (size_t(t.width) * t.height < 128 * 128) return decode_rows(t, rgba, 0, rows);
    in_parallel(rows, [&](size_t from, size_t to) { decode_rows(t, rgba, from, to); });
}
"""),
         ("#include <algorithm>\n", "#include <algorithm>\n#include <array>\n#include <cstring>\n"))
    # HOME_TEXTURE_LOG=1: the textures that are decoded again because their bytes changed
    edit("video/gpu/gpu.cpp",
         ("    costs.textures++, costs.texture_ns += now_ns() - t0;\n    return it->second.tex;\n",
          """    costs.textures++, costs.texture_ns += now_ns() - t0;
    static const bool tell = std::getenv("HOME_TEXTURE_LOG") != nullptr;
    if (tell && t.width * t.height >= 128 * 128)
        LOG("gpu: texture %08x %ux%u format %u levels %u, change %u, %.2f ms", t.addr, t.width, t.height, t.format, t.levels, changes,
            double(now_ns() - t0) / 1e6);
    return it->second.tex;
"""))


def plugin_loader(edit):
    """Luma3DS's game plugins (home_menu/plugins.cpp): the plugin's entry point runs before the game's, on
    the main thread, and the kernel calls Luma adds are answered."""
    edit("kernel/kernel.cpp",
         ("        interpreter::hooks.generation = &overlay_generation;\n",
          "        interpreter::hooks.generation = &overlay_generation;\n"
          "        interpreter::hooks.linear_base = [] { return uint32_t(mem::LINEAR_BASE); };\n"
          "        interpreter::hooks.io_read = plugins::io_read;\n"
          "        interpreter::hooks.io_write = plugins::io_write;\n"),
         ("    if (addr >= hidden.from && addr < hidden.to) [[unlikely]] return nullptr;\n",
          "    if (addr >= hidden.from && addr < hidden.to) [[unlikely]] return nullptr;\n"
          "    if (plugins::any_changed && plugins::changed(addr)) [[unlikely]] return nullptr;\n"),
         ("    recomp_call_indirect(&main->ctx, game.entry);\n",
          "    plugins::enter(&main->ctx);\n    recomp_call_indirect(&main->ctx, game.entry);\n"),
         ("#include <algorithm>\n", "#include \"plugins.h\"\n#include <algorithm>\n"))
    # its code recompiled (home_menu/plugin_code.py): each access asks if that MiB is seen in another way
    # (interpreter.cpp: the console's registers, second views of memory, the screens, the game's code)
    edit("../include/recomp.h",
         ("static inline uint32_t rd32(uint32_t a) { uint32_t v; memcpy(&v, recomp_mem + a, 4); return v; }\n"
          "static inline uint32_t rd16(uint32_t a) { uint16_t v; memcpy(&v, recomp_mem + a, 2); return v; }\n"
          "static inline uint32_t rd8(uint32_t a) { return recomp_mem[a]; }\n",
          """#ifdef RECOMP_CHECKED_MEMORY
extern uint8_t recomp_views[4096];
uint32_t recomp_checked_read(uint32_t a, uint32_t bytes);
void recomp_checked_write(uint32_t a, uint32_t v, uint32_t bytes);
uint32_t recomp_checked_address(uint32_t a);
#define RECOMP_VIEW(a) __builtin_expect(recomp_views[(a) >> 20], 0)
#define RECOMP_AT(a) (RECOMP_VIEW(a) ? recomp_checked_address(a) : (a))
#else
#define RECOMP_VIEW(a) 0
#define RECOMP_AT(a) (a)
#define recomp_checked_read(a, n) 0
#define recomp_checked_write(a, v, n) ((void)0)
#endif
static inline uint32_t rd32(uint32_t a) { uint32_t v; if (RECOMP_VIEW(a)) return recomp_checked_read(a, 4); memcpy(&v, recomp_mem + a, 4); return v; }
static inline uint32_t rd16(uint32_t a) { uint16_t v; if (RECOMP_VIEW(a)) return recomp_checked_read(a, 2); memcpy(&v, recomp_mem + a, 2); return v; }
static inline uint32_t rd8(uint32_t a) { if (RECOMP_VIEW(a)) return recomp_checked_read(a, 1); return recomp_mem[a]; }
"""),
         ("static inline void wr32(uint32_t a, uint32_t v) { memcpy(", "static inline void wr32(uint32_t a, uint32_t v) { if (RECOMP_VIEW(a)) { recomp_checked_write(a, v, 4); return; } memcpy("),
         ("static inline void wr16(uint32_t a, uint32_t v) { uint16_t h", "static inline void wr16(uint32_t a, uint32_t v) { if (RECOMP_VIEW(a)) { recomp_checked_write(a, v, 2); return; } uint16_t h"),
         ("static inline void wr8(uint32_t a, uint32_t v) { recomp_mem[a] = (uint8_t)v; }\n",
          "static inline void wr8(uint32_t a, uint32_t v) { if (RECOMP_VIEW(a)) { recomp_checked_write(a, v, 1); return; } recomp_mem[a] = (uint8_t)v; }\n"
          "#ifndef RECOMP_CHECKED_MEMORY\n#undef recomp_checked_read\n#undef recomp_checked_write\n#endif\n"),
         ("    T v = __atomic_load_n((T *)(recomp_mem + (a)), __ATOMIC_SEQ_CST); \\\n", "    T v = __atomic_load_n((T *)(recomp_mem + RECOMP_AT(a)), __ATOMIC_SEQ_CST); \\\n"),
         ("    return __atomic_compare_exchange_n((T *)(recomp_mem + (a)), &expected,", "    return __atomic_compare_exchange_n((T *)(recomp_mem + RECOMP_AT(a)), &expected,"))
    # the plugin's pause (ControlProcess 5): the game's threads get no CPU
    edit("kernel/kernel.h", ("    uint64_t ready_since = 0;\n", "    uint64_t ready_since = 0;\n    bool stopped = false; // by a plugin (plugins.cpp)\n    bool of_plugin = false; // its stack is in the plugin's memory\n"))
    edit("kernel/kernel.cpp",
         ("    return t->state == ThreadState::Ready && (", "    return t->state == ThreadState::Ready && !t->stopped && (t->of_plugin || "),
         # On a console the processor is free while the GPU draws: a plugin's threads (the game's own
         # priority, or under it) get their turn there. Here a list is drawn on the program's thread and only
         # threads over it ran meanwhile (gpu_keeps_priority): in a full scene, NSMB2's map, the plugin
         # missed frames, up to 16 in a row, and with them short presses of its menu's button. The game's
         # thread takes the CPU back as soon as its list is drawn
         ("    t->state = ThreadState::Ready;\n    k().threads.push_back(t);\n",
          "    t->state = ThreadState::Ready;\n    t->of_plugin = stack_top >= 0x06000000 && stack_top < 0x08000000;\n    k().threads.push_back(t);\n"),
         ("    // otherwise the running thread hands over at its next SVC if `t` has priority\n",
          "    else if (k().current->of_plugin && t->priority < k().current->priority) request_preemption();\n"
          "    // otherwise the running thread hands over at its next SVC if `t` has priority\n"))
    # its drawing: the picture in an LCD buffer as pixels, and which one it is
    edit("video/gpu/gpu.h",
         ("SDL_GPUTexture *lcd_frame(uint32_t addr, int *width, int *height);\n",
          """SDL_GPUTexture *lcd_frame(uint32_t addr, int *width, int *height);
// how many pictures the LCD buffers have got; which of them a buffer has (0: none); and that picture, 240 high
// RGBA, unless it is `known`
inline std::atomic<uint64_t> lcd_pictures{0};
uint64_t lcd_picture(uint32_t addr);
uint64_t read_lcd_picture(uint32_t addr, int columns, uint64_t known, std::vector<uint8_t> &rgba);
"""),
         ("#pragma once\n", "#pragma once\n#include <atomic>\n#include <vector>\n"))
    edit("video/gpu/gpu.cpp",
         ("    int w = 0, h = 0, next = 0, latest = -1;\n    uint32_t line = 0,", "    int w = 0, h = 0, next = 0, latest = -1;\n    uint64_t picture = 0; // lcd_picture\n    uint32_t line = 0,"),
         ("    f.latest = slot;\n", "    f.latest = slot;\n    f.picture = ++lcd_pictures;\n"),
         ("SDL_GPUTexture *lcd_frame(uint32_t addr, int *width, int *height) {\n",
          "static thread_local uint64_t found_picture = 0; // lcd_frame's\nSDL_GPUTexture *lcd_frame(uint32_t addr, int *width, int *height) {\n    found_picture = 0;\n"),
         ("        *width = it->second.w, *height = it->second.h;\n    }\n    SDL_UnlockMutex(lcd_lock);\n    return t;\n}\n",
          """        *width = it->second.w, *height = it->second.h;
        found_picture = it->second.picture;
    }
    SDL_UnlockMutex(lcd_lock);
    return t;
}

uint64_t lcd_picture(uint32_t addr) {
    int w, h;
    return lcd_frame(addr, &w, &h) ? found_picture : 0;
}

uint64_t read_lcd_picture(uint32_t addr, int columns, uint64_t known, std::vector<uint8_t> &rgba) {
    int w, h;
    SDL_GPUTexture *from = lcd_frame(addr, &w, &h);
    const uint64_t picture = found_picture;
    if (!from || picture == known) return picture;
    static SDL_GPUTexture *small[2] = {}; // the console's size, one for each screen
    static SDL_GPUTransferBuffer *buffer = nullptr;
    SDL_GPUTexture *&to = small[columns == 320];
    if (!to) to = make_texture(uint32_t(columns), 240, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET);
    if (!buffer) {
        SDL_GPUTransferBufferCreateInfo info{SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, 400 * 240 * 4, 0};
        buffer = SDL_CreateGPUTransferBuffer(dev, &info);
    }
    SDL_GPUCommandBuffer *cmd = to && buffer ? SDL_AcquireGPUCommandBuffer(dev) : nullptr;
    if (!cmd) return 0;
    SDL_GPUBlitInfo blit{};
    blit.source.texture = from, blit.source.w = uint32_t(w), blit.source.h = uint32_t(h);
    blit.destination.texture = to, blit.destination.w = uint32_t(columns), blit.destination.h = 240;
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE, blit.filter = SDL_GPU_FILTER_LINEAR;
    SDL_BlitGPUTexture(cmd, &blit);
    SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(cmd);
    SDL_GPUTextureRegion region{};
    region.texture = to, region.w = uint32_t(columns), region.h = 240, region.d = 1;
    SDL_GPUTextureTransferInfo target{buffer, 0, uint32_t(columns), 240};
    SDL_DownloadFromGPUTexture(copy, &region, &target);
    SDL_EndGPUCopyPass(copy);
    if (SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd)) {
        SDL_WaitForGPUFences(dev, true, &fence, 1);
        SDL_ReleaseGPUFence(dev, fence);
    } else {
        SDL_WaitForGPUIdle(dev);
    }
    const auto *pixels = static_cast<const uint8_t *>(SDL_MapGPUTransferBuffer(dev, buffer, false));
    if (!pixels) return 0;
    rgba.assign(pixels, pixels + size_t(columns) * 240 * 4);
    SDL_UnmapGPUTransferBuffer(dev, buffer);
    return picture;
}
"""))
    edit("hle/gsp.cpp",
         ("        lcd_readback::shown(screen, info[1], info[3], info[4]);\n",
          "        lcd_readback::shown(screen, info[1], info[3], info[4]);\n        plugins::shown(screen, info[1], info[3], info[4]);\n"),
         ("                frontend::present_gpu(screen, frame, gw, gh);\n                continue;\n",
          "                if (plugins::loaded) {\n"
          "                    uint32_t under = lcd[screen].addr;\n"
          "                    frontend::present_over(screen, plugins::drawn_over(screen, under));\n"
          "                    if (under != lcd[screen].addr)\n"
          "                        if (SDL_GPUTexture *same = pica::gpu::lcd_frame(under, &gw, &gh)) frame = same;\n"
          "                }\n"
          "                frontend::present_gpu(screen, frame, gw, gh);\n                continue;\n"),
         ("        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};\n",
          # HOME_FRAME_LOG=<file>: at each refresh, the time (us) and, for each screen, its buffer and which picture it has
          """        static std::FILE *frame_log = std::getenv("HOME_FRAME_LOG") ? std::fopen(std::getenv("HOME_FRAME_LOG"), "a") : nullptr;
        if (frame_log)
            std::fprintf(frame_log, "%llu %08x %llu %08x %llu\\n", (unsigned long long)(SDL_GetTicksNS() / 1000), lcd[0].addr,
                         (unsigned long long)pica::gpu::lcd_picture(lcd[0].addr), lcd[1].addr, (unsigned long long)pica::gpu::lcd_picture(lcd[1].addr));
        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};
"""),
         ("            uint32_t columns, height, stride, format;\n            if (const uint8_t *wide",
          "            if (plugins::loaded) frontend::present_over(screen, nullptr);\n"
          "            uint32_t columns, height, stride, format;\n            if (const uint8_t *wide"),
         ('#include "log.h"\n', '#include "log.h"\n#include "plugins.h"\n'),
         ("    the_gsp = gsp.get();\n",
          "    the_gsp = gsp.get();\n    plugins::show_buffer = [](uint32_t screen, uint32_t address) { the_gsp->lcd[screen].addr = address; };\n"))
    edit("frontend/frontend.h",
         ("void present_right_eye(SDL_GPUTexture *texture, int width, int height);\n",
          "void present_right_eye(SDL_GPUTexture *texture, int width, int height);\n"
          "// what a plugin drew over that screen's next picture (RGBA, the console's size); nullptr: nothing\n"
          "void present_over(int screen, const uint8_t *rgba);\n"))
    edit("frontend/sdl.cpp",
         ("void present_right_eye(SDL_GPUTexture *texture, int width, int height) {\n",
          """static std::vector<uint8_t> over_pixels[2];
static bool over_shown[2] = {}, over_new[2] = {};
void present_over(int screen, const uint8_t *rgba) {
    std::lock_guard lk(frame_lock);
    over_shown[screen] = rgba != nullptr;
    if (rgba) over_pixels[screen].assign(rgba, rgba + size_t(screen ? 320 : 400) * 240 * 4), over_new[screen] = true;
}

void present_right_eye(SDL_GPUTexture *texture, int width, int height) {
"""),
         ("            if (view.rect[i].w > 0) SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);\n        }\n",
          """            if (view.rect[i].w > 0) SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);
        }
        static SDL_Texture *over[2] = {};
        for (const int i : {view.first, 1 - view.first}) { // a plugin's menu and messages
            std::lock_guard lk(frame_lock);
            if (!over_shown[i] || view.rect[i].w <= 0) continue;
            if (!over[i]) {
                over[i] = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, i ? 320 : 400, 240);
                SDL_SetTextureBlendMode(over[i], SDL_BLENDMODE_BLEND);
                SDL_SetTextureScaleMode(over[i], SDL_SCALEMODE_NEAREST);
            }
            if (over_new[i]) SDL_UpdateTexture(over[i], nullptr, over_pixels[i].data(), (i ? 320 : 400) * 4), over_new[i] = false;
            SDL_RenderTexture(renderer, over[i], nullptr, &view.rect[i]);
        }
"""))
    # a console has been on for a while when a program starts: CTRPluginFramework gives out its hooks'
    # places by how long they have been free, and near 0 none has been for 5 s
    edit("kernel/kernel.cpp",
         ("    return ns_to_ticks(uint64_t(ns.count()));", "    return ns_to_ticks(uint64_t(ns.count()) + 30000000000ull); // since the console was turned on"))
    # the memory a plugin takes isn't the game's, which sizes its own from what is left
    edit("kernel/svc.cpp",
         ("            kk.heap_size = std::max(kk.heap_size, addr + size - mem::HEAP_BASE);\n",
          "            if (const uint32_t pc = current_thread()->last_svc_addr; plugins::loaded && pc >= 0x05000000 && pc < 0x08000000)\n"
          "                LOG(\"plugins: takes %#x bytes at %08x\", size, addr);\n"
          "            else\n"
          "                kk.heap_size = std::max(kk.heap_size, addr + size - mem::HEAP_BASE);\n"))
    edit("kernel/svc.cpp",
         ("uint32_t dispatch(Lock &lk, Ctx *c, uint32_t svc, uint32_t addr) {\n",
          """uint32_t dispatch(Lock &lk, Ctx *c, uint32_t svc, uint32_t addr) {
    if (plugins::loaded) [[unlikely]] {
        uint32_t result;
        const plugins::Lock let_go{[](void *l) { static_cast<Lock *>(l)->unlock(); }, [](void *l) { static_cast<Lock *>(l)->lock(); }, &lk};
        if (plugins::svc(c, svc, let_go, result)) return result;
    }
"""),
         ("            if (at && at != sm->address)\n                fatal(",
          "            if (at && at != sm->address && plugins::loaded)\n"
          "                sm->address = plugins::map_again(at, uint32_t(mem::page_up(sm->size)), sm->address, addr);\n"
          "            else if (at && at != sm->address)\n                fatal("),
         ("#include <algorithm>\n", "#include \"plugins.h\"\n#include <algorithm>\n"))


def plugin_pause(edit):
    """While a plugin has the game standing still (its menu): no sound, faded out and in, instead of the
    DSP's last frame again and again (a whine); and the buffers the game asked GSP to show wait, or the
    screen went back and forth between the plugin's and the game's."""
    edit("hle/dsp.cpp",
         ("                owed++;\n                make_owed();\n",
          """                static int still = 0; // frames the game has stood still for
                static bool quiet = false;
                static const bool keep = std::getenv("HOME_PLUGIN_SOUND") != nullptr; // as before, to compare
                if (!keep && plugins::game_stopped.load(std::memory_order_relaxed)) {
                    if (++still < 3) return void(owed++); // CTRPluginFramework also stops it for a moment at each picture
                    owed = 0, quiet = true;
                    frontend::pause_audio(true);
                    return;
                }
                still = 0;
                if (quiet) quiet = false, frontend::pause_audio(false);
                owed++;
                make_owed();
"""),
         ('#include "log.h"\n', '#include "frontend/frontend.h"\n#include "log.h"\n#include "plugins.h"\n'))
    edit("hle/gsp.cpp",
         ("        if (!shared->mapped || !threads) return;\n        for (uint32_t block = 0;",
          "        if (!shared->mapped || !threads || plugins::game_stopped.load(std::memory_order_relaxed)) return;\n        for (uint32_t block = 0;"))


def transition_lock(edit):
    """AppletUtility 6 is TryLockTransition (3dbrew): a program asks for it before it goes to the HOME
    Menu, and its answer is one byte. Answered with 0 ("no"), Face Raiders didn't go and then waited for
    the menu to wake it up for ever: neither HOME nor Salir worked."""
    edit("hle/apt.cpp",
         ("            uint8_t zeros[0x100] = {};\n", "            uint8_t zeros[0x100] = {};\n"
          "            if ((req.arg(0) & 0xFF) == 6) zeros[0] = 1; // TryLockTransition: locked\n"))


def file_errors(edit):
    """A file operation the PC refuses (std::filesystem throws) answers with an error, as a console's
    does, instead of closing everything: Minecraft creates a world's folders from the innermost out, and
    creating one whose parent doesn't exist yet ended the program."""
    edit("hle/service.cpp",
         ("    service.handle(req);", """    try {
        service.handle(req);
    } catch (const std::filesystem::filesystem_error &e) {
        LOG("%s command %#06x (header %08x): the PC's files: %s", service.name.c_str(), req.id(), req.header(), e.what());
        req.reply(1, 0, 0xC8804478); // fs: path not found
    }"""),
         ('#include "service.h"\n', '#include "service.h"\n#include <filesystem>\n'))
    edit("hle/fs.cpp",
         ("""            uint32_t result = !p                 ? ERR_PATH_NOT_FOUND
                              : fs::exists(*p)   ? ERR_DIR_ALREADY_EXISTS
                              : fs::create_directory(*p) ? kernel::RESULT_OK
                                                         : ERR_PATH_NOT_FOUND;
""", """            std::error_code ec;
            uint32_t result = !p                 ? ERR_PATH_NOT_FOUND
                              : fs::exists(*p, ec) ? ERR_DIR_ALREADY_EXISTS
                              : fs::create_directory(*p, ec) ? kernel::RESULT_OK
                                                             : ERR_PATH_NOT_FOUND;
            LOG("[fs] CreateDirectory \\"%s\\" -> %08x", path.text().c_str(), result);
"""))


def service_sessions(edit):
    """A service can tell its sessions apart (hle::current_session, set while the handler runs): cecd
    keeps the file each session opened (home_menu/cecd.cpp), as the console's does."""
    edit("hle/service.h",
         ("""void handle_request(std::unique_lock<std::mutex> &lk, Ctx *ctx, Service &service);""",
          """void handle_request(std::unique_lock<std::mutex> &lk, Ctx *ctx, Service &service);
// the session the request came on, while a handler runs (in the calling thread)
extern thread_local const void *current_session;"""))
    edit("hle/service.cpp",
         ("""void handle_request(std::unique_lock<std::mutex> &lk, Ctx *ctx, Service &service) {""",
          """thread_local const void *current_session = nullptr;

void handle_request(std::unique_lock<std::mutex> &lk, Ctx *ctx, Service &service) {"""))
    edit("kernel/svc.cpp",
         ("""        hle::handle_request(lk, c, *s->service);""",
          """        hle::current_session = s.get();
        hle::handle_request(lk, c, *s->service);"""))

def menu_boot_commands(edit):
    """What the HOME Menu asks for at every boot and was answered with zeros (3dbrew: PTM, FS and Config
    Services), now as a console answers:
    - ptm:gets GetSystemTime (0x0401 with no arguments; ptm:sysm's 0x0401 is SetRtcAlarmEx): local time
      in ms since 2000. ptm:sysm: GetSoftwareClosedFlag (0x080F, no program was closed by the system),
      ClearSoftwareClosedFlag, ClearPlayHistory (0x080A; it was taken for CalcPlayHistoryStart, which
      is 0x080B), sleep and power commands accepted, IsShutdownByBatteryEmpty and
      GetLegacyJumpProhibitedFlag no, GetInfoLEDStatus off, GetAwakeReason 0
    - fs: GetCardType (0x0813, a 3DS card), the seed database (0x087B-0x087F, 0x0885: none stored; the
      installed titles are decrypted at install), the title tags (0x0880-0x0884: none) and
      CheckUpdatedDat (0x0886: no)
    - cfg:s/cfg:i SecureInfoGetByte101 (0x0407): 0, as on retail consoles"""
    edit("hle/ptm.cpp",
         ("""        case 0x080A: reply_u32(req, 0); break; // CalcPlayHistoryStart
""", """        case 0x080A: { // ClearPlayHistory
            std::error_code ec;
            std::filesystem::remove(platform::state_dir() / "play_history.bin", ec);
            req.reply(1, 0);
            break;
        }
        case 0x080B: reply_u32(req, 0); break; // CalcPlayHistoryStart
        case 0x0401:
            if (req.normal_count() == 0) { // ptm:gets GetSystemTime: local time, ms since 2000
                const auto now = std::chrono::system_clock::now();
                const std::time_t t = std::chrono::system_clock::to_time_t(now);
                std::tm utc{};
#ifdef _WIN32
                gmtime_s(&utc, &t);
#else
                gmtime_r(&t, &utc);
#endif
                utc.tm_isdst = -1;
                const int64_t offset = int64_t(t) - int64_t(std::mktime(&utc));
                const int64_t ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
                auto r = req.reply(3, 0);
                r.push64(uint64_t(ms + (offset - 946684800ll) * 1000));
            } else { // ptm:sysm SetRtcAlarmEx
                req.reply(1, 0);
            }
            break;
        case 0x0402: // ReplySleepQuery
        case 0x0403: // NotifySleepPreparationComplete
        case 0x0404: // SetWakeupTrigger
        case 0x0406: // RequestSleep
        case 0x0407: // ShutdownAsync
        case 0x0408: // Awake
        case 0x0409: // RebootAsync
        case 0x0801: // SetInfoLEDPattern
        case 0x0802: // SetInfoLEDPatternHeader
        case 0x0804: // SetBatteryEmptyLEDPattern
        case 0x0805: // ClearStepHistory
        case 0x0806: // SetStepHistory
        case 0x080C: // SetUserTime
        case 0x080D: // InvalidateSystemTime
        case 0x080E: // NotifyPlayEvent
        case 0x0810: // ClearSoftwareClosedFlag
        case 0x0813: // FormatSavedata
        case 0x0815: // SetPlayHistoryRecordingMode
            req.reply(1, 0);
            break;
        case 0x0405: reply_u32(req, 0); break; // GetAwakeReason
        case 0x0803: reply_u32(req, 0); break; // GetInfoLEDStatus: off
        case 0x080F: reply_u32(req, 0); break; // GetSoftwareClosedFlag: none was closed
        case 0x0812: reply_u32(req, 0); break; // IsShutdownByBatteryEmpty: no
        case 0x0814: reply_u32(req, 0); break; // GetLegacyJumpProhibitedFlag: no
"""),
         ("""#include <algorithm>
""", """#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
"""))
    edit("hle/fs.cpp",
         ("""        case 0x0812: { // GetFreeBytes(archive)
""", """        case 0x0813: { // GetCardType: a 3DS card (0; 1 = DS)
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x087D:   // GetNumSeeds: none stored
        case 0x0883: { // GetNumTitleTags: none
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x087F:   // TitleContentHasSeed(title, content): no
        case 0x0885:   // CheckTitleSeed(title): no
        case 0x0886: { // CheckUpdatedDat: no
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x087B: // GetSeed(title): not stored
        case 0x0881: // GetTitleTag(title): none
            req.reply(1, 0, 0xC8804478); // not found
            break;
        case 0x087A: // AddSeed: accepted
        case 0x087C: // DeleteSeed
        case 0x0880: // AddTitleTag
        case 0x0882: // DeleteTitleTag
            req.reply(1, 0);
            break;
        case 0x087E:   // ListSeeds(count; buffer) -> 0
        case 0x0884: { // ListTitleTags(count; buffer) -> 0
            auto r = req.reply(2, 2);
            r.push(0);
            r.push(req.arg(1));
            r.push(req.arg(2));
            break;
        }
        case 0x0812: { // GetFreeBytes(archive)
"""))
    edit("hle/cfg.cpp",
         ("""        case 0x0401: // GetConfigInfoBlk8
""", """        case 0x0407: { // SecureInfoGetByte101: 0 on retail consoles
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        case 0x0401: // GetConfigInfoBlk8
"""))

def richer_thread_dump(edit):
    # A frozen program's threads, with what is needed to tell who blocks whom: each event's address,
    # reset type, whether it is signaled and how many wait on it; the value at an arbiter address;
    # and GSP's full-queue notice names its event (a thread waiting on a signaled event would be a
    # lost wakeup)
    edit("kernel/kernel.cpp",
         ("""            std::fprintf(to, " | waits on %s%s%s", o->type_name(), e ? " " : "", e ? e->name.c_str() : "");
""",
          """            std::fprintf(to, " | waits on %s%s%s", o->type_name(), e ? " " : "", e ? e->name.c_str() : "");
            if (e) std::fprintf(to, " [%p reset %u %s, %zu waiting]", (void *)e, unsigned(e->reset), e->signaled ? "SIGNALED" : "clear", e->waiters.size());
"""),
         ("""        if (t->arbiter) std::fprintf(to, " | arbiter address %08x", t->arbiter_addr);
""",
          """        if (t->arbiter) std::fprintf(to, " | arbiter address %08x (value %d)", t->arbiter_addr, int32_t(mem::read32(t->arbiter_addr)));
"""))
    edit("hle/gsp.cpp",
         ("""                if (!told) told = true, LOG("gsp: thread %u's interrupt queue is full", t);
""",
          """                if (!told) {
                    told = true;
                    kernel::Event *e = events[t].get();
                    LOG("gsp: thread %u's interrupt queue is full (event %p, %s, %zu waiting)", t, (void *)e,
                        e && e->signaled ? "signaled" : "clear", e ? e->waiters.size() : size_t(0));
                }
"""))

def deadlock_dump(edit):
    """Who blocks whom in a frozen program (Face Raiders after HOME): for a thread waiting on an address
    (the SDK's locks), the word after it, where nn::os keeps the owner's TLS address, named as the
    thread it belongs to; and the code addresses found on each waiting thread's stack (its callers, most
    recent first)."""
    edit("kernel/kernel.cpp",
         ("""        if (t->arbiter) std::fprintf(to, " | arbiter address %08x (value %d)", t->arbiter_addr, int32_t(mem::read32(t->arbiter_addr)));
        std::fputc('\\n', to);""",
          """        // read once and checked: when the kernel's lock is busy the thread may wake up meanwhile, and
        // the address became 0 between the two reads (the report itself then closed the window)
        if (const uint32_t at = t->arbiter_addr; t->arbiter && at && mem::is_committed(at) && mem::is_committed(at + 4)) {
            std::fprintf(to, " | arbiter address %08x (value %d)", at, int32_t(mem::read32(at)));
            const uint32_t owner_tls = mem::read32(at + 4);
            for (auto &o : k().threads)
                if (owner_tls && o->ctx.tls == owner_tls) std::fprintf(to, " owner? thread %u (TLS at +4)", o->id);
        }
        if (t->state == ThreadState::Waiting && t->ctx.r[13]) {
            const auto code = k().regions.find(mem::CODE_BASE);
            const uint32_t code_end = code != k().regions.end() ? mem::CODE_BASE + code->second.size : 0;
            int found = 0;
            std::fprintf(to, "\\n    stack from %08x:", t->ctx.r[13]);
            for (uint32_t a = t->ctx.r[13] & ~3u, n = 0; n < 512 && found < 16; a += 4, n++) {
                if (!mem::is_committed(a)) break;
                const uint32_t v = mem::read32(a);
                if (v > mem::CODE_BASE && v < code_end && (v & 1 || (v & 3) == 0)) std::fprintf(to, " %08x", v), found++;
            }
        }
        std::fputc('\\n', to);"""))

def scheduler_watchdog(edit):
    # The scheduler hands the CPU over at SVCs. Two states it should never reach, checked by the
    # timer thread every 100 ms: no thread has the CPU while one is ready (a lost wakeup: that
    # thread gets the CPU, logged), and the thread with the CPU isn't running (rescheduled). And
    # one to find: the thread with the CPU makes no SVC for 5 s (a guest loop that never calls the
    # kernel, or a host call that never returns): logged once, with the threads
    edit("kernel/kernel.h",
         ("uint64_t ticks();\n",
          "uint64_t ticks();\n"
          "inline std::atomic<uint64_t> svc_ticks{0}; // when the last SVC came in (scheduler watchdog)\n"),
         ("#include <condition_variable>\n", "#include <atomic>\n#include <condition_variable>\n"))
    edit("kernel/kernel.cpp",
         ("std::atomic<bool> guest_paused{false};\n",
          """std::atomic<bool> guest_paused{false};

// with the kernel lock held, from the timer thread; true: dump the threads (without the lock)
bool watch_scheduler() {
    static uint64_t checked = 0, told_stuck = 0;
    const uint64_t now = ticks();
    if (now - checked < ns_to_ticks(100000000)) return false;
    checked = now;
    if (!k().current) {
        if (Thread *t = pick_next()) {
            LOG("kernel: no thread had the CPU while thread %u was ready: it gets it", t->id);
            switch_to(t);
        }
        return false;
    }
    if (k().current->state != ThreadState::Running) {
        LOG("kernel: thread %u has the CPU but isn't running: rescheduled", k().current->id);
        switch_to(pick_next());
        return false;
    }
    const uint64_t last = svc_ticks.load(std::memory_order_relaxed);
    if (last && now > last && now - last > ns_to_ticks(5000000000ull) && told_stuck != last) {
        told_stuck = last;
        LOG("kernel: thread %u has had the CPU for 5 s without an SVC (last svc %#x at %08x, lr %08x)",
            k().current->id, k().current->last_svc, k().current->last_svc_addr, k().current->last_svc_lr);
        return true;
    }
    return false;
}
"""),
         ("        auto fn = std::move(timers.begin()->second);\n        timers.erase(timers.begin());\n        fn();\n",
          """        auto fn = std::move(timers.begin()->second);
        timers.erase(timers.begin());
        fn();
        if (watch_scheduler()) {
            lk.unlock();
            dump_threads();
            lk.lock();
        }
"""))
    edit("kernel/svc.cpp",
         ("    std::unique_lock lk(kernel::k().lock);\n    kernel::check_stopping();\n",
          "    std::unique_lock lk(kernel::k().lock);\n"
          "    kernel::svc_ticks.store(kernel::ticks(), std::memory_order_relaxed);\n"
          "    kernel::check_stopping();\n"))


def drag_command(edit):
    # control command `drag x1 y1 x2 y2 n`: the stylus goes down at (x1, y1) and moves to (x2, y2)
    # in n frames (lists that scroll by dragging: the HOME Menu's settings)
    edit("frontend/sdl.cpp",
         ("""                                  Sint64(line.rfind("wait", 0) && line.rfind("hold", 0) && line.rfind("tap", 0) ? next : next - 1));""",
          """                                  Sint64(line.rfind("wait", 0) && line.rfind("hold", 0) && line.rfind("tap", 0) &&
                                                 line.rfind("drag", 0) ? next : next - 1));"""),
         ("""            if (until >= 0 && frame < until) break;
""",
          """            if (until >= 0 && frame < until) {
                if (drag_frames > 0) { // the stylus moves on
                    std::lock_guard lk(lock);
                    const float t = std::min(1.0f, float(frame - (until - drag_frames - 2)) / float(drag_frames));
                    held.touch_x = uint16_t(drag[0] + (drag[2] - drag[0]) * t + 0.5f);
                    held.touch_y = uint16_t(drag[1] + (drag[3] - drag[1]) * t + 0.5f);
                }
                break;
            }
            drag_frames = 0;
"""),
         ("""            } else if (w == "wait" && std::sscanf(line.c_str(), "%*s %d", &a) == 1) {""",
          """            } else if (int d = 0, e = 0; w == "drag" && std::sscanf(line.c_str(), "%*s %d %d %d %d %d", &a, &b, &c, &d, &e) == 5) {
                std::lock_guard lk(lock);
                held = {}, held.touching = true, held.touch_x = uint16_t(a), held.touch_y = uint16_t(b);
                drag[0] = a, drag[1] = b, drag[2] = c, drag[3] = d, drag_frames = std::max(e, 1);
                until = frame + drag_frames + 2; // still down for two frames at the end
            } else if (w == "wait" && std::sscanf(line.c_str(), "%*s %d", &a) == 1) {"""),
         ("""    void apply(Input &in) {
        std::lock_guard lk(lock);""",
          """    int drag[4] = {}, drag_frames = 0;

    void apply(Input &in) {
        std::lock_guard lk(lock);"""))


def ptm_shell(edit):
    # ptm:sysm 0x0811 is GetShellStatus: with 0 (closed, what an unknown command answers) the HOME
    # Menu ignores L+R and never opens the camera applet
    edit("hle/ptm.cpp",
         ("        case 0x0808: reply_u32(req, 0); break; // GetPlayHistoryStart",
          "        case 0x0811: reply_u32(req, 1); break; // GetShellStatus (ptm:sysm): lid open\n"
          "        case 0x0808: reply_u32(req, 0); break; // GetPlayHistoryStart"))


def gsp_queue(edit):
    # A full interrupt queue (0x34 entries) skipped the event's signal: once a thread fell that far
    # behind its event was never signalled again and the HOME Menu froze for good (now and then,
    # right after a touch). The GSP module marks the queue as having missed one and signals anyway,
    # as Citra does, so the thread wakes up and drains it
    edit("hle/gsp.cpp",
         ("""            if (count >= 0x34) {
                q[2] = 1; // missed
                continue;
            }
            q[0xC + (index + count) % 0x34] = irq;
            q[1] = uint8_t(count + 1);
""", """            if (count >= 0x34) {
                q[2] = 1; // missed: the thread still hears of it below
                static bool told = false;
                if (!told) told = true, LOG("gsp: thread %u's interrupt queue is full", t);
            } else {
                q[0xC + (index + count) % 0x34] = irq;
                q[1] = uint8_t(count + 1);
            }
"""))


def patch_titles(edit):
    # am:app 0x100D (header 100D0084: media, count, the title ids, room for their infos) is
    # GetPatchTitleInfos, not ListExistingContentInfos: the stub answered with an extra word (a
    # count) before the buffers, and StreetPass Mii Plaza said "Error 009-8401: the update data is
    # damaged". With no update installed the console's am answers "not found", as Citra does
    edit("hle/stubs.cpp",
         ("        case 0x100D: // ListExistingContentInfos\n", ""),
         ("        case 0x100B: { // IsExternalTitleDatabaseInitialized\n",
          "        case 0x100D: { // GetPatchTitleInfos(media, count; title ids, infos): none installed\n"
          "            auto r = req.reply(1, translates, 0xD8A08078);\n"
          "            for (uint32_t i = 0; i < translates; i++) r.push(req.arg(int(normals + i)));\n"
          "            break;\n"
          "        }\n"
          "        case 0x100B: { // IsExternalTitleDatabaseInitialized\n"))


def pause(edit):
    # the menu stands still while a title's program runs: no VBlank, audio or input timers
    edit("kernel/kernel.cpp",
         ("#include <algorithm>\n", "#include <algorithm>\n#include <atomic>\n"),
         ("void timer_loop() {\n", "std::atomic<bool> guest_paused{false};\n\nvoid timer_loop() {\n"),
         ("    for (;;) {\n        auto &timers = k().timers;",
          """    for (;;) {
        if (guest_paused.load(std::memory_order_relaxed)) {
            k().timer_cv.wait_for(lk, std::chrono::milliseconds(5));
            continue;
        }
        auto &timers = k().timers;"""),
         ("uint64_t ticks() {", """void set_paused(bool paused) {
    guest_paused = paused; // the timer loop looks every 5 ms
}

uint64_t ticks() {"""))


def files(edit):
    # another title's content isn't this program's RomFS
    # a directory entry as the console writes it: short name 0x20C (9), extension 0x216 (4), then the
    # attributes at 0x21C (directory, hidden, archive, read-only); the extension and the directory flag
    # were a byte early, and FBI took every folder for a file
    # Deleting "/" empties an archive; the archive itself stays (Checkpoint empties a save that way before
    # it restores one: the folder went too, and the save was lost). And when a file was written
    # (ControlArchive's action 1, SD only: milliseconds since 2000 of the console's clock, which is the PC's)
    edit("hle/fs.cpp",
         ("                if (req.id() == 0x0807) fs::remove_all(*p, ec);\n                else fs::remove(*p, ec);\n",
          """                if (path.text().find_first_not_of("/.") == std::string::npos) {
                    std::vector<fs::path> inside;
                    if (req.id() == 0x0807)
                        for (const auto &e : fs::directory_iterator(*p, ec)) inside.push_back(e.path());
                    for (const auto &e : inside)
                        if (!ec) fs::remove_all(e, ec);
                } else if (req.id() == 0x0807) fs::remove_all(*p, ec);
                else fs::remove(*p, ec);
"""),
         ("        case 0x080D: // ControlArchive(archive, action, ...): action 0 commits save data, already on disk\n",
          """        case 0x080D: // ControlArchive(archive, action, ...): action 0 commits save data, already on disk
            if (req.arg(2) == 1 && req.arg(4) >= 8) { // GetTimestamp(UTF-16 path) -> u64
                Archive *a = archive(req.arg(0), req.arg(1));
                std::u16string text(req.arg(3) / 2, u'\\0');
                std::memcpy(text.data(), mem::ptr(req.arg(6)), text.size() * 2);
                while (!text.empty() && !text.back()) text.pop_back();
                Path path{PATH_UTF16, {}};
                path.data.resize(text.size() * 2);
                std::memcpy(path.data.data(), text.data(), path.data.size());
                const auto p = a && !a->root.empty() ? host_path(a->root, path) : std::nullopt;
                struct _stat64 st;
                if (!p || _wstat64(p->c_str(), &st)) {
                    req.reply(1, 0, ERR_FILE_NOT_FOUND);
                    break;
                }
                std::tm local{};
                _localtime64_s(&local, &st.st_mtime);
                const uint64_t ms = uint64_t(std::max<int64_t>(_mkgmtime64(&local) - 946684800, 0)) * 1000;
                std::memcpy(mem::ptr(req.arg(8)), &ms, 8);
            }
"""),
         # names with accents and the like (they became "_": the file wasn't found, or two were the same)
         ("""                // save paths are ASCII in practice; keep anything else visible but harmless
                s.push_back(c < 0x80 ? char(c) : '_');
""", """                uint32_t u = c;
                if (c >= 0xD800 && c < 0xDC00 && i + 3 < data.size()) {
                    const uint32_t low = uint32_t(data[i + 2] | (data[i + 3] << 8));
                    if (low >= 0xDC00 && low < 0xE000) u = 0x10000 + ((c - 0xD800u) << 10) + (low - 0xDC00), i += 2;
                }
                if (u >= 0xD800 && u < 0xE000) u = '_'; // half a character
                if (u < 0x80) s.push_back(char(u));
                else {
                    if (u < 0x800) s.push_back(char(0xC0 | (u >> 6)));
                    else {
                        if (u < 0x10000) s.push_back(char(0xE0 | (u >> 12)));
                        else s.push_back(char(0xF0 | (u >> 18))), s.push_back(char(0x80 | ((u >> 12) & 63)));
                        s.push_back(char(0x80 | ((u >> 6) & 63)));
                    }
                    s.push_back(char(0x80 | (u & 63)));
                }
"""),
         # the same in the lists of a folder's files
         ("d->entries.push_back({e.path().filename().string(), e.is_directory(ec),",
          "d->entries.push_back({utf8_name(e.path()), e.is_directory(ec),"),
         ("struct Directory : Service {\n",
          """std::string utf8_name(const fs::path &p) {
    const auto name = p.filename().u8string();
    return std::string(name.begin(), name.end());
}

struct Directory : Service {
"""),
         ("""                std::string name = en.name;
                for (size_t i = 0; i < name.size() && i < 0x105; i++) {
                    e[i * 2] = uint8_t(name[i]); // UTF-16LE
                }
""", """                std::string name = en.name;
                const std::u16string wide = fs::u8path(name).u16string();
                std::memcpy(e, wide.data(), std::min<size_t>(wide.size(), 0x105) * 2);
                for (char &ch : name)
                    if (uint8_t(ch) >= 0x80) ch = '_'; // the short name below
"""),
         # and no way out of the folder through the PC's own separators
         ('        if (part == "..") return std::nullopt;\n        if (!part.empty() && part != ".") out /= part;\n',
          '        if (part == ".." || part.find_first_of("\\\\:") != std::string::npos) return std::nullopt;\n'
          '        if (!part.empty() && part != ".") out /= fs::u8path(part);\n'),
         ("#include <filesystem>\n", "#include <filesystem>\n#include <ctime>\n#include <sys/stat.h>\n"))
    edit("hle/fs.cpp",
         ("for (size_t i = 0; i < 3 && i < ext.size(); i++) e[0x215 + i] = uint8_t(std::toupper(ext[i]));",
          "for (size_t i = 0; i < 3 && i < ext.size(); i++) e[0x216 + i] = uint8_t(std::toupper(ext[i]));"),
         ("""                e[0x219] = 1;
                bool dir = en.dir;
                e[0x21B] = dir;""",
          """                bool dir = en.dir;
                e[0x21C] = dir;  // directory
                e[0x21E] = !dir; // archive"""))
    # a folder opened as a file: on the SD card "not a file" (NotAFile, Canceled); in save data and extra
    # data 0xE0C04702, as Nintendo's own library inside Minecraft answers (0x4ac5f4). With the SD card's
    # answer Minecraft, which asks that way whether its worlds' folder is there, reported a broken
    # microSD card and refused to play as soon as there was one world
    edit("hle/fs.cpp",
         ("""        if (!write && !create) p = fill_version(a, *p);
        if (!fs::exists(*p)) {""",
          """        if (!write && !create) p = fill_version(a, *p);
        if (fs::is_directory(*p)) return a.id == SDMC || a.id == 0xA ? 0xC82044FA : 0xE0C04702;
        if (!fs::exists(*p)) {"""))
    # the SD card: <dist>/sdmc, next to the program (FBI installs the .cia files in sdmc/cias); with
    # HOME_DATA_DIR (tests), in that folder
    edit("hle/fs.cpp",
         ("""            fs::path root = platform::state_dir() / "sdmc";
            fs::create_directories(root);""",
          """            const char *data = std::getenv("HOME_DATA_DIR");
            fs::path root = data && *data ? platform::state_dir() / "sdmc"
                                          : platform::state_dir().parent_path().parent_path() / "sdmc";
            fs::create_directories(root);"""))
    edit("hle/fs.cpp",
         ("        case SELF_NCCH:\n        case NCCH:\n",
          '''        case NCCH: { // binary path: title id low, high, media, index
            uint32_t w[3] = {};
            std::memcpy(w, path.data.data(), std::min<size_t>(path.data.size(), sizeof w));
            const uint64_t title = uint64_t(w[1]) << 32 | w[0];
            // of the system's own titles, which aren't here, only the logo (a stand-in) can be read
            const bool system = w[1] == 0x00040010 || w[1] == 0x00040030;
            // a system data archive, for the applications and the system applets (the Friend List reads
            // the Mii resources) only: the menu, given one (0004009b00013302), starts the error applet
            // and stays black
            const uint64_t self = dump().program_id();
            const bool applet = uint32_t(self >> 32) == 0x00040030 && self != 0x0004003000008F02;
            // the menu: its other ones (000400db00010302, 0004001b00010702) are fine
            const bool menu_ok = self == 0x0004003000008F02 && title != 0x0004009B00013302;
            const bool data = (titles::find(self) || applet || menu_ok) && !titles::system_data(title).empty();
            if (title != dump().program_id() && !system && !data && !titles::find(title)) return ERR_ARCHIVE_NOT_FOUND;
            *out = {id, {}};
            if (title != dump().program_id()) out->title = title; // an installed title: its ExeFS (icon, banner)
            return kernel::RESULT_OK;
        }
        case SYSTEM_SAVE_DATA: { // binary path: media, save id
            uint32_t w[2] = {};
            std::memcpy(w, path.data.data(), std::min<size_t>(path.data.size(), sizeof w));
            // a system applet's (00040030, not the HOME Menu's): on a console it was made at the factory,
            // and the applet only deletes it when it can't be opened (Game Notes then stops). Not
            // Miiverse's or the Internet Browser's: they make their own (Create/DeleteSystemSaveData) and
            // their files in it; given an empty one, Miiverse never loaded its storage objects and mounted
            // the archive twice, and the Browser found no s.bin and stopped
            const uint64_t self = dump().program_id();
            if (uint32_t(self >> 32) == 0x00040030 && self != 0x0004003000008F02 && self != 0x000400300000BD02 &&
                self != 0x0004003000009402 &&
                !fs::exists(sysdata_root(w[1]))) {
                std::error_code ec;
                fs::create_directories(sysdata_root(w[1]), ec);
                LOG("[fs] system save %08x made for the applet", w[1]);
            }
            if (!fs::exists(sysdata_root(w[1]))) return ERR_NOT_FORMATTED;
            *out = {id, sysdata_root(w[1])};
            return kernel::RESULT_OK;
        }
        case SELF_NCCH:
'''),
         ("    fs::path secure_value_path(uint32_t slot) const {",
          '''    // the system's own saves, by save id
    fs::path sysdata_root(uint32_t save) const {
        char name[12];
        std::snprintf(name, sizeof name, "%08x", save);
        return platform::state_dir() / "sysdata" / name;
    }
    fs::path secure_value_path(uint32_t slot) const {'''),
         ("    std::fstream host;\n",
          "    std::fstream host;\n    std::vector<uint8_t> contents; // of an installed title's ExeFS\n"
          "    bool in_memory = false;\n"),
         ("        return fs::file_size(host_path);",
          "        if (in_memory) return contents.size();\n        return fs::file_size(host_path);"),
         ("            } else {\n                host.clear();\n                host.seekg(",
          '''            } else if (in_memory) {
                got = offset < contents.size() ? std::min<uint64_t>(len, contents.size() - offset) : 0;
                if (got) std::memcpy(mem::ptr(dest), contents.data() + offset, size_t(got));
            } else {
                host.clear();
                host.seekg('''),
         ("            if (romfs) {\n                req.reply(1, 0, ERR_UNSUPPORTED);",
          "            if (romfs || in_memory) {\n                req.reply(1, 0, ERR_UNSUPPORTED);"),
         ("            if (!romfs) {\n                host.flush();",
          "            if (!romfs && !in_memory) {\n                host.flush();"),
         ("        auto f = std::make_shared<File>();\n        if (a.root.empty()) {",
          '''        auto f = std::make_shared<File>();
        if (a.title) { // binary path: open type, content index, 2 = ExeFS, file name
            uint32_t w[5] = {};
            std::memcpy(w, path.data.data(), std::min<size_t>(path.data.size(), sizeof w));
            char name[9] = {};
            std::memcpy(name, &w[3], 8);
            const titles::Title *t = titles::find(a.title);
            if (!t && w[1] == 0 && w[2] == 0) { // a system data archive's RomFS
                f->contents = titles::system_data_romfs(a.title), f->in_memory = true;
                LOG("[fs] system data %08x%08x: RomFS (%zu bytes)", uint32_t(a.title >> 32), uint32_t(a.title),
                    f->contents.size());
                if (f->contents.empty()) return ERR_FILE_NOT_FOUND;
                *out = f;
                return kernel::RESULT_OK;
            }
            if (!t) {
                // the menu stops for good if a system title it is about to start has no logo
                if (w[2] != 2 || std::strcmp(name, "logo") || titles::installed().empty()) return ERR_ARCHIVE_NOT_FOUND;
                t = &titles::installed().front();
            }
            LOG("[fs] %08x%08x: content %u, section %u, \\"%s\\"", uint32_t(t->id >> 32), uint32_t(t->id), w[1], w[2], name);
            if (!t->folder.empty() && w[2] == 0) { // downloadable content: only what the ticket gives
                const dlc::Info info = dlc::read(t->folder);
                for (const dlc::Content &c : info.contents)
                    if (c.index == w[1] && c.here && c.owned)
                        f->contents = titles::romfs_of(dlc::content_path(t->folder, c.index)), f->in_memory = true;
            } else if (w[2] == 0 && w[1] == 1) // the e-manual's RomFS
                f->contents = titles::manual_romfs(*t), f->in_memory = true;
            else if (w[2] != 2)
                return ERR_FILE_NOT_FOUND;
            else
                f->contents = titles::exefs_file(*t, name), f->in_memory = true;
            if (f->contents.empty()) return ERR_FILE_NOT_FOUND;
            *out = f;
            return kernel::RESULT_OK;
        }
        if (a.root.empty()) {'''),
         ('#include "service.h"\n', '#include "service.h"\n#include "dlc.h"\n#include "titles.h"\n'),
         # its own ExeFS (type 2 and the file's name): an installed title reads its icon or banner
         ("            if (type == 5 && !dump().has_update()) return ERR_FILE_NOT_FOUND;\n",
          """            if (type == 5 && !dump().has_update()) return ERR_FILE_NOT_FOUND;
            if (type == 2 && path.data.size() >= 12) {
                char name[9] = {};
                std::memcpy(name, path.data.data() + 4, 8);
                const titles::Title *t = titles::find(dump().program_id());
                if (t) f->contents = titles::exefs_file(*t, name), f->in_memory = true;
                LOG("[fs] its own ExeFS: \\"%s\\" (%zu bytes)", name, f->contents.size());
                if (f->contents.empty()) return ERR_FILE_NOT_FOUND;
                *out = f;
                return kernel::RESULT_OK;
            }
"""),
         ("    const VersionFamily *versions = nullptr;\n",
          "    const VersionFamily *versions = nullptr;\n"
          "    uint64_t title = 0; // another installed title's content\n"),
         ("        case 0x0821: { // CardSlotIsInserted\n            auto r = req.reply(2, 0);\n            r.push(1);",
          "        case 0x0821: { // CardSlotIsInserted: no game card\n            auto r = req.reply(2, 0);\n            r.push(0);"),
         # shared extdata (ids 00048000f00000xx) is opened by its low word
         ("        std::snprintf(name, sizeof name, \"%08x%08x\", high, low);\n",
          '''        if (high == 0x00048000) {
            std::snprintf(name, sizeof name, "%08x", low);
            return platform::state_dir() / "extdata" / "shared" / name;
        }
        std::snprintf(name, sizeof name, "%08x%08x", high, low);
'''),
         ("        case 0x0852: { // DeleteExtSaveData",
          '''        case 0x083A: { // GetSpecialContentIndex(media, title id, type) -> index; 2: the e-manual (content 1)
            const uint32_t type = req.arg(3) & 0xFF;
            const titles::Title *t = titles::find(uint64_t(req.arg(2)) << 32 | req.arg(1));
            LOG("[fs] GetSpecialContentIndex(%08x%08x, type %u)", req.arg(2), req.arg(1), type);
            if (!t || type != 2 || t->manual.empty()) {
                req.reply(1, 0, ERR_FILE_NOT_FOUND);
                break;
            }
            auto r = req.reply(2, 0);
            r.push(1);
            break;
        }
        case 0x083C:   // GetLegacyBannerData(media, title id) -> buffer: a DS title's icon and names (titles.cpp)
        case 0x0846:   // GetLegacyRomHeader2(size, media, title id) -> buffer
        case 0x084D: { // GetLegacySubBannerData(size, media, title id) -> buffer
            const bool banner = req.id() == 0x083C;
            const int at = banner ? 1 : 2; // where the title id is
            const uint64_t id = uint64_t(req.arg(at + 1)) << 32 | req.arg(at);
            const uint32_t desc = req.arg(at + 2), to = req.arg(at + 3);
            const titles::Title *t = titles::find(id);
            std::vector<uint8_t> data(std::min<uint32_t>(banner ? desc >> 4 : req.arg(0), 0x4000));
            LOG("[fs] %s(%016llx, %zu bytes)", banner ? "GetLegacyBannerData" : req.id() == 0x0846 ? "GetLegacyRomHeader2" : "GetLegacySubBannerData",
                (unsigned long long)id, data.size());
            bool ok = t && !t->ds.empty() && req.id() != 0x084D;
            if (ok) {
                std::ifstream f(t->ds, std::ios::binary);
                uint32_t from = 0;
                if (banner) f.seekg(0x68).read(reinterpret_cast<char *>(&from), sizeof from);
                ok = bool(f.seekg(from)) && (!banner || from);
                if (ok) f.read(reinterpret_cast<char *>(data.data()), std::streamsize(data.size())); // cut short: zeros
            }
            if (!ok) {
                req.reply(1, 0, ERR_FILE_NOT_FOUND);
                break;
            }
            std::memcpy(mem::ptr(to), data.data(), data.size());
            auto r = req.reply(1, 2);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x084F: { // ReadSpecialFile(0, offset, size) -> bytes read, buffer: the list of DS games that may run
            const std::vector<uint8_t> list = titles::ds_whitelist();
            const uint64_t from = uint64_t(req.arg(2)) << 32 | req.arg(1);
            const uint32_t desc = req.arg(4), to = req.arg(5), size = std::min(req.arg(3), desc >> 4);
            const uint32_t n = from < list.size() ? uint32_t(std::min<uint64_t>(size, list.size() - from)) : 0;
            if (n) std::memcpy(mem::ptr(to), list.data() + from, n);
            auto r = req.reply(2, 2);
            r.push(n);
            r.push(desc);
            r.push(to);
            break;
        }
        case 0x0850: { // GetSpecialFileSize(0) -> u64
            auto r = req.reply(3, 0);
            r.push(uint32_t(titles::ds_whitelist().size()));
            r.push(0);
            break;
        }
        case 0x0814:   // GetSdmcArchiveResource
        case 0x0815:   // GetNandArchiveResource
        case 0x0849: { // GetArchiveResource(media): sector and cluster size, clusters in all and free,
                       // from this PC's disk (FBI shows it, and checks it before installing)
            std::error_code ec;
            const auto space = fs::space(platform::state_dir(), ec);
            constexpr uint64_t CLUSTER = 0x8000;
            const uint64_t total = ec ? 0 : std::min<uint64_t>(space.capacity / CLUSTER, 0xFFFFFFFF);
            const uint64_t free = ec ? 0 : std::min<uint64_t>(space.available / CLUSTER, 0xFFFFFFFF);
            auto r = req.reply(5, 0);
            r.push(0x200);
            r.push(uint32_t(CLUSTER));
            r.push(uint32_t(total));
            r.push(uint32_t(free));
            break;
        }
        case 0x0810: { // CreateLegacySystemSaveData(save id, size, block size, dirs, files, ...): NAND
            std::error_code ec;
            fs::create_directories(sysdata_root(req.arg(0)), ec);
            LOG("[fs] CreateLegacySystemSaveData(%08x, %#x bytes)", req.arg(0), req.arg(1));
            req.reply(1, 0);
            break;
        }
        case 0x0856: { // CreateSystemSaveData(media, save id, size, block size, dirs, files, ...)
            std::error_code ec;
            fs::create_directories(sysdata_root(req.arg(1)), ec);
            LOG("[fs] CreateSystemSaveData(media %u, %08x, %#x bytes)", req.arg(0), req.arg(1), req.arg(2));
            req.reply(1, 0);
            break;
        }
        case 0x0857: { // DeleteSystemSaveData(media, save id)
            std::error_code ec;
            fs::remove_all(sysdata_root(req.arg(1)), ec);
            LOG("[fs] DeleteSystemSaveData(media %u, %08x)", req.arg(0), req.arg(1));
            req.reply(1, 0);
            break;
        }
        case 0x0852: { // DeleteExtSaveData'''))
    # archives and files: always in the log, with their binary paths
    edit("hle/fs.cpp",
         ("// Maps a guest path under `root`",
          '''std::string bytes_text(const Path &p) {
    std::string s;
    char buf[4];
    for (uint8_t b : p.data) std::snprintf(buf, sizeof buf, "%02x", b), s += buf;
    return s;
}

// Maps a guest path under `root`'''),
         ('LOG_IPC("fs %s \\"%s\\" -> %08x", what, path.type == PATH_BINARY ? "<binary>" : path.text().c_str(), result);',
          'LOG("[fs] %s \\"%s\\" -> %08x", what,\n'
          '            (path.type == PATH_BINARY ? bytes_text(path) : path.text()).c_str(), result);'),
         ('LOG_IPC("fs OpenArchive %#x -> %08x", req.arg(0), result);',
          'LOG("[fs] OpenArchive %#x (%s) -> %08x", req.arg(0), bytes_text(path).c_str(), result);'),
         ('LOG_IPC("fs OpenArchive %#x (extdata', 'LOG("[fs] OpenArchive %#x (extdata'),
         ('            uint32_t result = open_archive(req.arg(1), apath, &a);\n            std::shared_ptr<File> f;',
          '            uint32_t result = open_archive(req.arg(1), apath, &a);\n'
          '            LOG("[fs] OpenFileDirectly: archive %#x (%s) -> %08x", req.arg(1), bytes_text(apath).c_str(), result);\n'
          '            std::shared_ptr<File> f;'),
         ('LOG_IPC("fs CreateFile', 'LOG("[fs] CreateFile'),
         ('LOG_IPC("fs Delete', 'LOG("[fs] Delete'))


def streetpass(edit):
    """cecd: a console's StreetPass list of mailboxes exists from the start (empty), and StreetPass Mii
    Plaza stops (svcBreak) when reading it fails."""
    edit("hle/cecd.cpp",
         ("""            std::ifstream f(box_file(req.arg(1), req.arg(2)), std::ios::binary);
            if (!f) {""",
          """            LOG("cecd: OpenAndRead(title %08x, path type %u, %#x bytes)", req.arg(1), req.arg(2), size);
            if (req.arg(2) == 1 && !std::filesystem::exists(box_file(req.arg(1), 1))) {
                // MBoxList: magic 0x6868, version 1, no boxes, 24 names of 16 bytes
                std::vector<char> list(0x18C, 0);
                list[0] = 0x68, list[1] = 0x68, list[4] = 1;
                std::ofstream(box_file(req.arg(1), 1), std::ios::binary).write(list.data(), std::streamsize(list.size()));
            }
            std::ifstream f(box_file(req.arg(1), req.arg(2)), std::ios::binary);
            if (!f) {"""),
         # a missing file: NoData, InvalidState, module CEC (66), and no bytes read, as Citra answers
         # (the program then makes its mailbox); ERR_NOT_FOUND was of module 46 (SSL)
         ("""            if (!f) {
                req.reply(1, 0, ERR_NOT_FOUND);
                break;
            }
            std::vector<char> data((std::istreambuf_iterator<char>(f)), {});""",
          """            if (!f) {
                auto r = req.reply(2, 2, 0xC8A10BEF);
                r.push(0);
                r.push(desc);
                r.push(dest);
                break;
            }
            std::vector<char> data((std::istreambuf_iterator<char>(f)), {});"""))


def aliased_surfaces(edit):
    """Colour surfaces over the same memory: the last one drawn is what a read sees, and a surface
    written back by the GPU is not a change by the CPU. The Camera applet (0004003000009002) draws its
    upper screen (240x400 RGBA8), its lower one (240x320) and the tiles of a photo (256x512 RGB565,
    copied out with TextureCopy, two a frame, to make a 640x480 picture) all at 0x1f188000. A tile's
    copy is not exactly one surface's buffer (its span has one more line), so every drawn surface over
    it went back to memory, in the order of the list: the upper screen over the tile, or, the other
    way round, the tile was then taken for overwritten by the CPU and dropped. Every other tile of the
    photo held the screens. Now they go back from the oldest draw to the newest, and a write back
    refreshes the hash of the other drawn surfaces over it (the ones not drawn reload it)."""
    edit("video/gpu/gpu.cpp",
         ("    uint64_t last_used; // use_clock when last drawn to or sampled\n",
          "    uint64_t last_used; // use_clock when last drawn to or sampled\n"
          "    uint64_t drawn_at = 0; // when it was last drawn into: of surfaces over the same memory, the newest wins\n"),
         ("        d.color->drawn = true;\n",
          "        d.color->drawn = true;\n"
          "        { static uint64_t draws = 0; d.color->drawn_at = ++draws; }\n"),
         ("    for (auto &s : surfaces) {\n        if (s->depth || !s->drawn || !overlaps(s.get())) continue;\n",
          "    std::vector<Surface *> newest_last;\n"
          "    for (auto &s : surfaces) {\n        if (s->depth || !s->drawn || !overlaps(s.get())) continue;\n"),
         ("        if (!overwritten(s.get())) download_surface(s.get());\n",
          "        if (!overwritten(s.get())) newest_last.push_back(s.get());\n"
          "    }\n"
          "    std::sort(newest_last.begin(), newest_last.end(),\n"
          "              [](const Surface *a, const Surface *b) { return a->drawn_at < b->drawn_at; });\n"
          "    for (Surface *s : newest_last) {\n"
          "        if (s->drawn) download_surface(s);\n"),
         ("    s->drawn = false;\n    s->guest_hash = guest_hash(*s);\n    costs.downloads++",
          "    s->drawn = false;\n    s->guest_hash = guest_hash(*s);\n"
          "    for (auto &o : surfaces)\n"
          "        if (o.get() != s && !o->depth && o->addr < s->addr + s->bytes() && s->addr < o->addr + o->bytes()) {\n"
          "            if (o->drawn) o->guest_hash = guest_hash(*o); // still its own image: the GPU wrote here\n"
          "            else o->reload = true;\n"
          "        }\n"
          "    costs.downloads++"))


def pedometer(edit):
    """ptm's step counter: the steps the host counts (home_menu/steps.h). The HOME Menu makes Play Coins of
    them itself, from GetStepHistory."""
    edit("hle/ptm.cpp",
         ('#include "play_history.h"\n', '#include "play_history.h"\n#include "steps.h"\n'),
         ("        case 0x0009: reply_u32(req, 0); break; // GetPedometerState: not counting\n",
          "        case 0x0009: reply_u32(req, 1); break; // GetPedometerState: counting\n"),
         ("        case 0x000C: reply_u32(req, 0); break; // GetTotalStepCount\n",
          "        case 0x000C: reply_u32(req, steps::settle(platform::state_dir()).total); break; // GetTotalStepCount\n"),
         ("""            std::memset(mem::ptr(dest), 0, hours * 2);
""", """            hours = std::min(hours, desc >> 5);
            std::memset(mem::ptr(dest), 0, hours * 2);
            // the start: ms since 2000, local time
            const uint32_t first = uint32_t((uint64_t(req.arg(2)) << 32 | req.arg(1)) / 3600000);
            for (const auto &[hour, count] : steps::settle(platform::state_dir()).hours)
                if (hour >= first && hour - first < hours) {
                    const uint16_t n = uint16_t(count);
                    std::memcpy(mem::ptr(dest) + (hour - first) * 2, &n, 2);
                }
            if (std::getenv("HOME_STEPS_LOG")) LOG("ptm: GetStepHistory(%u hours from hour %u; now %u)", hours, first, steps::hour_now());
"""),
         ("        case 0x0805: // ClearStepHistory\n", ""),
         ("        case 0x0801: // SetInfoLEDPattern\n", """        case 0x0805: { // ClearStepHistory
            std::error_code ec;
            std::filesystem::remove(platform::state_dir() / "steps.bin", ec);
            req.reply(1, 0);
            break;
        }
        case 0x0801: // SetInfoLEDPattern
"""))


def play_history(edit):
    """ptm:play: the play history the host keeps (home_menu/play_history.h): the Friend List's
    favorite title is one of the applications in it, and it had none."""
    edit("hle/ptm.cpp",
         ('#include "memory.h"\n', '#include "memory.h"\n#include "platform.h"\n#include "play_history.h"\n\n#include <algorithm>\n'),
         ("""        default:
            unimplemented(*this, req);""",
          """        case 0x0807: { // GetPlayHistory(first, count, mapped buffer) -> entries given, 12 bytes each
            const std::vector<uint8_t> all = play_history::load(platform::state_dir());
            const uint32_t total = uint32_t(all.size() / play_history::ENTRY);
            const uint32_t first = std::min(req.arg(0), total), count = std::min(req.arg(1), total - first);
            // each entry as the console gives it: the title id's high word first, then its low word
            // (the play log library reads them so: with the halves swapped, no title had an icon and
            // the Friend List offered none as a favorite)
            uint8_t *out = mem::ptr(req.in[4]);
            for (uint32_t i = 0; i < count; i++) {
                const uint8_t *entry = all.data() + size_t(first + i) * play_history::ENTRY;
                std::memcpy(out + size_t(i) * play_history::ENTRY, entry + 4, 4);
                std::memcpy(out + size_t(i) * play_history::ENTRY + 4, entry, 4);
                std::memcpy(out + size_t(i) * play_history::ENTRY + 8, entry + 8, 4);
            }
            auto r = req.reply(2, 2);
            r.push(count);
            r.push(req.in[3]);
            r.push(req.in[4]);
            break;
        }
        case 0x0808: reply_u32(req, 0); break; // GetPlayHistoryStart: the oldest is the first
        case 0x0809: // GetPlayHistoryLength
            reply_u32(req, uint32_t(play_history::load(platform::state_dir()).size() / play_history::ENTRY));
            break;
        case 0x080A: reply_u32(req, 0); break; // CalcPlayHistoryStart
        default:
            unimplemented(*this, req);"""))


def geometry_shader(edit):
    """The PICA's geometry shader unit (upstream had none: GS draws were assembled as triangle lists
    from the vertex shader's raw output). Mario Kart 7 draws its underwater trails with one: two
    vertices a draw, which the GS turns into a ribbon; without it, loose triangles with the
    texture repeated hundreds of times (cyan streaks around the kart in Cheep Cheep Cape).
    Registers 0x280-0x2AD mirror the vertex shader's (0x2B0-0x2DD): bool/int/float uniforms, entry,
    input permutation, output mask, code and operand descriptors; while 0x244 bit 0 is clear the
    vertex shader's code and descriptors are written to both units. The vertex shader's enabled
    outputs (0x24A bits 0-3 + 1 of them) go to the GS by its mode (0x252 bits 0-1). Point mode (0,
    Mario Kart 7's): they fill the GS input buffer (0x289 bits 0-3 + 1 registers); each time it is
    full the GS runs. Fixed primitive (2): they fill float uniforms from c<0x252 bits 24-28>, and
    the GS runs (without inputs) after 0x252 bits 8-12 + 1 vertices. Variable primitive (1): each
    primitive starts with an index that is its vertex count (to c0), then the vertices go to c1 on:
    all outputs of the first 0x254 bits 0-4 + 1 (main) vertices, only the first output of the
    rest; the GS runs after the last one. The two uniform modes are not seen in a game yet (logged
    once). SETEMIT picks one of three
    buffered vertices (and whether EMIT completes a triangle, and its winding); EMIT stores o0-o15
    there. The emitter and the GS outputs last for the whole draw. The emitted vertices use the
    output map (0x50-0x56) with the GS output mask (0x28D)."""
    edit("video/internal.h",
         ("extern ShaderSetup vs;\n",
          "extern ShaderSetup vs, gs; // vertex and geometry shader units\n"),
         ("void run_shader(const ShaderSetup &s, uint32_t entry, const Vec4 in[16], Vec4 out[16]);\n",
          """// geometry shaders: SETEMIT picks a buffered vertex, EMIT stores o0-o15 in it and, for a
// primitive, hands the three on
struct Emitter {
    Vec4 buffer[3][16];
    uint8_t vertex = 0;
    bool primitive = false, winding = false;
    void (*emit)(const Vec4 *a, const Vec4 *b, const Vec4 *c) = nullptr;
};
void run_shader(const ShaderSetup &s, uint32_t entry, const Vec4 in[16], Vec4 out[16], Emitter *emitter = nullptr);
extern uint32_t gs_shader_version; // shader_version of the geometry shader unit
"""))
    edit("video/shader.cpp",
         ("Decoded decoded[4096];\n", "Decoded decoded[4096], decoded_gs[4096]; // vertex and geometry shader units\n"),
         ("""    Decoded &d = decoded[at];
    if (d.version.load(std::memory_order_acquire) == shader_version) return d;
""",
          """    const bool geometry = &s == &gs;
    Decoded &d = (geometry ? decoded_gs : decoded)[at];
    const uint32_t version = geometry ? gs_shader_version : shader_version;
    if (d.version.load(std::memory_order_acquire) == version) return d;
"""),
         ("    d.version.store(shader_version, std::memory_order_release);\n",
          "    d.version.store(version, std::memory_order_release);\n"),
         ("uint32_t shader_version = 1;\n", "uint32_t shader_version = 1;\nuint32_t gs_shader_version = 1;\n"),
         ("void run_shader(const ShaderSetup &s, uint32_t entry, const Vec4 in[16], Vec4 out[16]) {\n",
          "void run_shader(const ShaderSetup &s, uint32_t entry, const Vec4 in[16], Vec4 out[16], Emitter *emitter) {\n"),
         ("""        default: // NOP, EMIT, SETEMIT (geometry shaders only)
            break;
""",
          """        case 0x2A: // EMIT
            if (emitter && emitter->vertex < 3) {
                Emitter &e = *emitter;
                for (int r = 0; r < 16; r++) e.buffer[e.vertex][r] = out[r];
                if (e.primitive && e.emit) {
                    if (e.winding) e.emit(e.buffer[1], e.buffer[0], e.buffer[2]);
                    else e.emit(e.buffer[0], e.buffer[1], e.buffer[2]);
                }
            }
            break;
        case 0x2B: // SETEMIT: vertex 0-2, whether EMIT completes a primitive, its winding
            if (emitter) {
                emitter->vertex = uint8_t((ins >> 24) & 3);
                emitter->primitive = (ins >> 23) & 1;
                emitter->winding = (ins >> 22) & 1;
            }
            break;
        default: // NOP
            break;
"""))
    edit("video/pica.cpp",
         ("ShaderSetup vs;\n", "ShaderSetup vs, gs;\n"),
         ("""    regs[VS_FLOAT_INDEX] = (regs[VS_FLOAT_INDEX] & ~0xFFu) | ((index + 1) & 0xFF);
}
""",
          """    regs[VS_FLOAT_INDEX] = (regs[VS_FLOAT_INDEX] & ~0xFFu) | ((index + 1) & 0xFF);
}

// the geometry shader's float uniforms: index 0x290, data 0x291-0x298
uint32_t gs_float_buffer[4];
int gs_float_words = 0;
void write_gs_float_uniform(uint32_t value) {
    bool f32 = regs[0x290] >> 31;
    gs_float_buffer[gs_float_words++] = value;
    if (gs_float_words < (f32 ? 4 : 3)) return;
    gs_float_words = 0;
    uint32_t index = regs[0x290] & 0xFF;
    Vec4 v;
    if (f32) {
        for (int i = 0; i < 4; i++) std::memcpy(&v[i], &gs_float_buffer[3 - i], 4);
    } else {
        v = unpack_f24x4(gs_float_buffer);
    }
    if (index < 96) gs.f[index] = v;
    regs[0x290] = (regs[0x290] & ~0xFFu) | ((index + 1) & 0xFF);
}
"""),
         ("""    OutputMap() {
        std::memset(semantic, -1, sizeof semantic);
        mask = regs[VS_OUTPUT_MASK] & 0xFFFF;
""",
          """    explicit OutputMap(uint32_t mask_register = VS_OUTPUT_MASK) { // 0x28D: the geometry shader's
        std::memset(semantic, -1, sizeof semantic);
        mask = regs[mask_register] & 0xFFFF;
"""),
         ("""void draw(bool indexed) {
""",
          """// a geometry shader's emitted triangle: its output registers through the output map
const OutputMap *gs_output_map = nullptr;
float gs_last_w = 1.0f;
Vertex gs_vertex(const Vec4 *out) {
    Vertex v{};
    for (int r = 0; r < 16; r++)
        for (int c = 0; c < 4; c++)
            if (gs_output_map->semantic[r][c] >= 0) v.a[gs_output_map->semantic[r][c]] = out[r][c];
    for (int c = 0; c < 4; c++) v.a[COLOR + c] = std::fmin(std::fabs(v.a[COLOR + c]), 1.0f);
    return v;
}
void gs_emit(const Vec4 *a, const Vec4 *b, const Vec4 *c) {
    Vertex v0 = gs_vertex(a), v1 = gs_vertex(b), v2 = gs_vertex(c);
    gs_last_w = v2.a[POS + 3];
    emit_triangle(v0, v1, v2);
}

void draw(bool indexed) {
"""),
         ("""    if (n >= 32) {
        // big draws:""",
          """    if ((regs[0x229] & 3) == 2) {
        // geometry shader, point mode: the vertex shader's enabled outputs fill the GS input
        // buffer; each time it is full the GS runs
        const uint32_t gs_mode = regs[0x252] & 3; // 0 point, 1 variable primitive, 2 fixed primitive
        if (gs_mode != 0) {
            static bool told[4];
            if (!told[gs_mode]) LOG("pica: geometry shader in %s mode (not seen in a game before)",
                                    gs_mode == 1 ? "variable primitive" : gs_mode == 2 ? "fixed primitive" : "unknown");
            told[gs_mode] = true;
        }
        static Emitter emitter;
        emitter = Emitter{};
        emitter.emit = gs_emit;
        OutputMap gs_map(0x28D);
        gs_output_map = &gs_map;
        gs_last_w = 1.0f;
        const uint32_t gs_entry = regs[0x28A] & 0xFFFF;
        const uint32_t vs_mask = regs[VS_OUTPUT_MASK] & 0xFFFF;
        const uint32_t per_vertex = (regs[0x24A] & 0xF) + 1;
        const uint32_t gs_inputs = (regs[0x289] & 0xF) + 1;
        const uint64_t gs_input_map = regs[0x28B] | (uint64_t(regs[0x28C]) << 32);
        const uint32_t vs_inputs = (regs[VS_INPUT_CONFIG] & 0xF) + 1;
        const uint64_t vs_input_map = regs[VS_INPUT_MAP_LO] | (uint64_t(regs[VS_INPUT_MAP_HI]) << 32);
        const uint32_t fixed_start = (regs[0x252] >> 24) & 0x1F;
        const uint32_t fixed_end = fixed_start + per_vertex * (((regs[0x252] >> 8) & 0x1F) + 1);
        Vec4 buffer[16], gs_out[16] = {};
        const Vec4 no_input[16] = {};
        uint32_t filled = 0, uniform_at = fixed_start, main_left = 0, total_left = 0;
        bool need_count = gs_mode == 1;
        for (uint32_t i = 0; i < n; i++) {
            const uint32_t index = index_at(i);
            if (need_count) { // variable primitive: this index is the primitive's vertex count
                const float count = float(index);
                gs.f[0] = {{count, count, count, count}};
                total_left = index, main_left = (regs[0x254] & 0x1F) + 1, uniform_at = 1;
                need_count = index == 0;
                continue;
            }
            Vec4 attrs[16], in[16] = {}, out[16] = {}, vo[16];
            loader.read(index, attrs);
            for (uint32_t k = 0; k < vs_inputs; k++) in[(vs_input_map >> (4 * k)) & 0xF] = attrs[k];
            run_shader(vs, regs[VS_ENTRY] & 0xFFFF, in, out);
            uint32_t taken = 0;
            for (int r = 0; r < 16 && taken < per_vertex; r++)
                if ((vs_mask >> r) & 1) vo[taken++] = out[r];
            if (gs_mode == 0) {
                for (uint32_t k = 0; k < taken && filled < 16; k++) buffer[filled++] = vo[k];
                if (filled >= gs_inputs) {
                    Vec4 gin[16] = {};
                    for (uint32_t k = 0; k < gs_inputs; k++) gin[(gs_input_map >> (4 * k)) & 0xF] = buffer[k];
                    run_shader(gs, gs_entry, gin, gs_out, &emitter);
                    filled = 0;
                }
            } else if (gs_mode == 2) {
                for (uint32_t k = 0; k < taken; k++)
                    if (uniform_at < 96) gs.f[uniform_at++] = vo[k];
                if (uniform_at >= fixed_end) {
                    run_shader(gs, gs_entry, no_input, gs_out, &emitter);
                    uniform_at = fixed_start;
                }
            } else if (gs_mode == 1) {
                const uint32_t give = main_left ? taken : std::min<uint32_t>(taken, 1);
                if (main_left) main_left--;
                for (uint32_t k = 0; k < give; k++)
                    if (uniform_at < 96) gs.f[uniform_at++] = vo[k];
                if (--total_left == 0) {
                    run_shader(gs, gs_entry, no_input, gs_out, &emitter);
                    need_count = true;
                }
            }
        }
        gs_output_map = nullptr;
        w = gs_last_w;
    } else if (n >= 32) {
        // big draws:"""),
         ("""    case VS_FLOAT_INDEX: float_words = 0; break;
""",
          """    case VS_FLOAT_INDEX: float_words = 0; break;
    case 0x290: gs_float_words = 0; break; // geometry shader: float uniform index
    case 0x280: gs.b = uint16_t(value); break;
    case 0x281:
    case 0x282:
    case 0x283:
    case 0x284:
        for (int c = 0; c < 4; c++) gs.i[id - 0x281][c] = uint8_t(value >> (8 * c));
        break;
"""),
         ("""            if (vs.code[at & 4095] != value) vs.code[at & 4095] = value, shader_version++;
""",
          """            if (vs.code[at & 4095] != value) vs.code[at & 4095] = value, shader_version++;
            if (!(regs[0x244] & 1) && gs.code[at & 4095] != value) gs.code[at & 4095] = value, gs_shader_version++;
"""),
         ("""            if (vs.swizzle[at & 127] != value) vs.swizzle[at & 127] = value, shader_version++;
""",
          """            if (vs.swizzle[at & 127] != value) vs.swizzle[at & 127] = value, shader_version++;
            if (!(regs[0x244] & 1) && gs.swizzle[at & 127] != value) gs.swizzle[at & 127] = value, gs_shader_version++;
"""),
         ("""        if (id >= VS_FLOAT_DATA && id < VS_FLOAT_DATA + 8) {
            write_float_uniform(value);
""",
          """        if (id >= VS_FLOAT_DATA && id < VS_FLOAT_DATA + 8) {
            write_float_uniform(value);
        } else if (id >= 0x291 && id < 0x299) {
            write_gs_float_uniform(value);
        } else if (id >= 0x29C && id < 0x2A4) { // geometry shader code (index 0x29B)
            uint32_t &at = regs[0x29B];
            if (gs.code[at & 4095] != value) gs.code[at & 4095] = value, gs_shader_version++;
            at = (at & ~0xFFFu) | ((at + 1) & 0xFFF);
        } else if (id >= 0x2A6 && id < 0x2AE) { // geometry shader operand descriptors (index 0x2A5)
            uint32_t &at = regs[0x2A5];
            if (gs.swizzle[at & 127] != value) gs.swizzle[at & 127] = value, gs_shader_version++;
            at = (at & ~0x7Fu) | ((at + 1) & 0x7F);
"""))


def gpu_guards(edit):
    """Nothing of size zero or NaN reaches the GPU driver, and a GPU short of memory (other games on
    it) makes things slower, not a crash or a hang. With two windows loading Mario Kart 7, one
    once died of an integer division by zero inside the NVIDIA driver (nvoglv64.dll), just after the
    game started y2r: the runtime had passed it something degenerate. Textures are at least 1x1
    (logged once), a viewport that is NaN or empty is not drawn (`!(x1 > x0)` is also true for NaN),
    and uploads of no pixels are skipped."""
    edit("video/gpu/gpu.cpp",
         ("    info.width = w, info.height = h;\n",
          """    if (!w || !h) {
        static bool told;
        if (!told) LOG("gpu: a %ux%u texture was asked for; made 1x1 at least", w, h);
        told = true;
    }
    info.width = w ? w : 1, info.height = h ? h : 1;
"""),
         ("    if (x1 <= x0 || y1 <= y0) return false;\n",
          "    if (!(x1 > x0) || !(y1 > y0)) return false; // also when NaN\n"),
         ("        SDL_GPUTextureTransferInfo src{tb, uint32_t(it.offset), it.w, it.h};\n",
          "        if (!it.w || !it.h) continue;\n        SDL_GPUTextureTransferInfo src{tb, uint32_t(it.offset), it.w, it.h};\n"),
         # Under load (other games on the same GPU) video memory runs out and calls fail: slower, not
         # a crash. A texture that can't be made waits for the GPU to finish what it has (releases take
         # effect then) and is tried again for up to 2 s; only then is it fatal, as before.
         ("""    SDL_GPUTexture *t = SDL_CreateGPUTexture(dev, &info);
    if (!t) fatal("GPU texture %ux%u: %s", w, h, SDL_GetError());""",
          """    SDL_GPUTexture *t = SDL_CreateGPUTexture(dev, &info);
    for (int tries = 0; !t && tries < 40; tries++) {
        if (!tries) LOG("gpu: a %ux%u texture could not be made (%s): waiting for the GPU", w, h, SDL_GetError());
        SDL_WaitForGPUIdle(dev);
        if (tries) SDL_Delay(50);
        t = SDL_CreateGPUTexture(dev, &info);
    }
    if (!t) fatal("GPU texture %ux%u: %s", w, h, SDL_GetError());"""),
         # reading a surface back: anything missing leaves guest memory as it was
         ("""    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    SDL_WaitForGPUFences(dev, true, &fence, 1);
    SDL_ReleaseGPUFence(dev, fence);
    const auto *rgba = static_cast<const uint8_t *>(SDL_MapGPUTransferBuffer(dev, tb, false));
    if (uint8_t *guest = phys(s->addr, s->bytes())) {""",
          """    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(cmd);
    if (fence) {
        SDL_WaitForGPUFences(dev, true, &fence, 1);
        SDL_ReleaseGPUFence(dev, fence);
    } else {
        SDL_WaitForGPUIdle(dev);
    }
    const auto *rgba = tb ? static_cast<const uint8_t *>(SDL_MapGPUTransferBuffer(dev, tb, false)) : nullptr;
    if (!rgba) {
        static bool told;
        if (!told) LOG("gpu: a surface could not be read back (%s)", SDL_GetError());
        told = true;
    }
    if (uint8_t *guest = rgba ? phys(s->addr, s->bytes()) : nullptr) {"""),
         ("""    SDL_UnmapGPUTransferBuffer(dev, tb);
    SDL_ReleaseGPUTransferBuffer(dev, tb);
    SDL_ReleaseGPUTexture(dev, tmp);
    s->drawn = false;""",
          """    if (rgba) SDL_UnmapGPUTransferBuffer(dev, tb);
    if (tb) SDL_ReleaseGPUTransferBuffer(dev, tb);
    SDL_ReleaseGPUTexture(dev, tmp);
    s->drawn = false;"""),
         # uploads: a mapping that fails loses this batch's uploads, as a missing transfer buffer does
         ("""    auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(dev, tb, false));
    size_t at = 0;""",
          """    auto *map = static_cast<uint8_t *>(SDL_MapGPUTransferBuffer(dev, tb, false));
    if (!map) {
        SDL_ReleaseGPUTransferBuffer(dev, tb);
        for (auto &u : texture_uploads)
            for (auto &[key, c] : textures)
                if (c.tex == u.tex) c.hash = 0;
        for (auto &l : surface_loads) l.surface->reload = true;
        texture_uploads.clear(), surface_loads.clear();
        return;
    }
    size_t at = 0;"""),
         # a batch without a command buffer is dropped (its uploads stay for the next one)
         ("""    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUBuffer *vbuf = nullptr;
    clear_fresh(cmd);""",
          """    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) SDL_WaitForGPUIdle(dev), cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) {
        static bool told;
        if (!told) LOG("gpu: no command buffer (%s): a batch is dropped", SDL_GetError());
        told = true;
        batch.clear(), vertices.clear(), tri_ids.clear(), placed.clear();
        settle_candidates();
        return;
    }
    SDL_GPUBuffer *vbuf = nullptr;
    clear_fresh(cmd);"""),
         # the copy to the screen: without a command buffer this frame isn't shown
         ("""    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    static SDL_GPUTexture *part_texture = nullptr; // reused: one a frame would pile up""",
          """    SDL_GPUCommandBuffer *cmd = SDL_AcquireGPUCommandBuffer(dev);
    if (!cmd) {
        if (top) end_interp_frame();
        return false;
    }
    static SDL_GPUTexture *part_texture = nullptr; // reused: one a frame would pile up"""))


def hang_report(edit):
    """What home_menu/module.cpp's hang report reads: VBlanks so far (GSP), whether the kernel is
    paused, the timer thread's id, and the state of GSP's interrupt queues and events. A module that
    stopped getting VBlanks once stayed waiting for good ("gsp: thread 0's interrupt queue is full",
    its interrupt thread waiting on a clear event): the report says where each thread was."""
    edit("kernel/kernel.cpp",
         ("std::atomic<bool> guest_paused{false};\n",
          "std::atomic<bool> guest_paused{false};\nstd::atomic<unsigned long> timer_thread_id{0};\n"
          "extern \"C\" __declspec(dllimport) unsigned long __stdcall GetCurrentThreadId(void);\n"),
         ("void timer_loop() {\n    try {\n",
          "void timer_loop() {\n    timer_thread_id = GetCurrentThreadId();\n    try {\n"),
         ("void set_paused(bool paused) {\n",
          "bool paused() { return guest_paused.load(); }\n"
          "unsigned long timer_thread() { return timer_thread_id.load(); }\n\n"
          "void set_paused(bool paused) {\n"))
    edit("kernel/kernel.h",
         ("void dump_threads(std::FILE *to = stderr);\n",
          "void dump_threads(std::FILE *to = stderr);\n"
          "bool paused(); // set_paused (hang report, home_menu/module.cpp)\n"
          "unsigned long timer_thread(); // its Windows thread id\n"))
    edit("hle/gsp.cpp",
         ("namespace hle {\nnamespace {\n",
          "namespace hle {\nstd::atomic<uint64_t> gsp_vblanks{0}; // for the hang report (home_menu/module.cpp)\nnamespace {\n"),
         ("            pica::gpu::vblank();\n            apply_swaps();\n",
          "            gsp_vblanks++;\n            pica::gpu::vblank();\n            apply_swaps();\n"),
         ("} // namespace\n\nvoid register_gsp() { register_service({\"gsp::Gpu\"}, std::make_shared<Gsp>()); }\n",
          r"""Gsp *the_gsp = nullptr;
} // namespace

void register_gsp() {
    auto gsp = std::make_shared<Gsp>();
    the_gsp = gsp.get();
    register_service({"gsp::Gpu"}, gsp);
}

// for the hang report: each thread's interrupt queue (index, count, missed) and its event
void gsp_report(std::FILE *to) {
    Gsp *g = the_gsp;
    if (!g) return void(std::fprintf(to, "gsp: not registered\n"));
    std::fprintf(to, "gsp: %u threads, shared memory %s, VBlank %s, %llu VBlanks, %u command lists\n", g->threads,
                 g->shared->mapped ? "mapped" : "not mapped", g->vblank_started ? "started" : "not started",
                 (unsigned long long)gsp_vblanks.load(), g->command_lists);
    for (uint32_t t = 0; t < g->threads && g->shared->mapped; t++) {
        const uint32_t header = __atomic_load_n(reinterpret_cast<uint32_t *>(g->shm(t * 0x40)), __ATOMIC_SEQ_CST);
        kernel::Event *e = g->events[t].get();
        std::fprintf(to, "gsp: thread %u: queue index %u, count %u, missed %u; event %s, %zu waiting\n", t,
                     header & 0xFF, (header >> 8) & 0xFF, (header >> 16) & 0xFF,
                     e ? (e->signaled ? "signaled" : "clear") : "none", e ? e->waiters.size() : size_t(0));
        const uint32_t queue = __atomic_load_n(reinterpret_cast<uint32_t *>(g->shm(0x800 + t * 0x200)), __ATOMIC_SEQ_CST);
        std::fprintf(to, "gsp: thread %u: command queue index %u, count %u, flags %04x\n", t, queue & 0xFF,
                     (queue >> 8) & 0xFF, queue >> 16);
    }
    for (uint32_t i = g->last_count < 24 ? 0 : g->last_count - 24; i != g->last_count; i++) {
        const auto &l = g->last[i % 64];
        std::fprintf(to, "gsp: command %u (thread %u):", i, l.thread);
        for (uint32_t w : l.words) std::fprintf(to, " %08x", w);
        std::fprintf(to, "\n");
    }
}
""",
          ))
    # the last commands, for the report; and a thread that waits for the GPU gives up the CPU: the one
    # that has the GPU needs it back to finish (reacquire_cpu), and each waited for the other
    edit("hle/gsp.cpp",
         ("    std::mutex gx_lock;\n",
          "    std::mutex gx_lock;\n"
          "    struct Last { uint32_t thread; uint32_t words[8]; } last[64] = {};\n"
          "    uint32_t last_count = 0;\n"),
         ("        std::unique_lock gx(gx_lock, std::defer_lock);\n",
          "        kernel::Thread *caller = kernel::current_thread();\n"
          "        Last &noted = last[last_count++ % 64];\n"
          "        noted.thread = caller ? caller->id : 0;\n"
          "        std::memcpy(noted.words, c, sizeof noted.words);\n"
          "        std::unique_lock gx(gx_lock, std::defer_lock);\n"),
         ("""            lk.unlock();
            gx.lock();
            lk.lock();
""", """            kernel::release_cpu();
            lk.unlock();
            gx.lock();
            lk.lock();
            kernel::reacquire_cpu(lk, caller);
"""))


def console_details(edit):
    """Commands the installed programs contain and nothing answered (build/tmp/survey2.py: every IPC header
    compiled into them, against 3dbrew's tables)."""
    edit("hle/fs.cpp",
         ("        case 0x080D: // ControlArchive(archive, action",
          """        case 0x0870: { // CheckArchive(id, path type, size, path): whether it opens
            Archive a;
            const Path path = read_path(req.arg(1), req.arg(2), req.arg(4));
            const uint32_t result = open_archive(req.arg(0), path, &a);
            LOG("[fs] CheckArchive %#x (%s) -> %08x", req.arg(0), bytes_text(path).c_str(), result);
            req.reply(1, 0, result);
            break;
        }
        case 0x0854: { // GetExtDataBlockSize(ExtSaveDataInfo) -> blocks in all, free, block size
            std::error_code ec;
            const auto space = fs::space(platform::state_dir(), ec);
            constexpr uint64_t BLOCK = 0x1000; // 32-bit counts, for programs that multiply them
            auto r = req.reply(6, 0);
            r.push64(ec ? 0 : std::min<uint64_t>(space.capacity / BLOCK, 0x7FFFF));
            r.push64(ec ? 0 : std::min<uint64_t>(space.available / BLOCK, 0x7FFFF));
            r.push(uint32_t(BLOCK));
            break;
        }
        case 0x080D: // ControlArchive(archive, action"""),
         ("""            std::snprintf(code, sizeof code, "CTR-P-%04X", unsigned(id >> 8) & 0xFFFF);
""", """            std::snprintf(code, sizeof code, "CTR-P-%04X", unsigned(id >> 8) & 0xFFFF);
            // the title's own (what a game's login sends to its server)
            if (const titles::Title *t = titles::find(id); t && !t->product_code.empty()) {
                std::memset(code, 0, sizeof code);
                std::memcpy(code, t->product_code.data(), std::min<size_t>(t->product_code.size(), sizeof code));
            }
"""))
    edit("hle/srv.cpp",
         ("        case 0x000B: { // ReceiveNotification",
          """        case 0x000C: // PublishToSubscriber(notification, flags): no other process listens
            req.reply(1, 0);
            break;
        case 0x000D: { // PublishAndGetSubscriber(notification) -> count, 60 process ids: nobody
            auto r = req.reply(62, 0);
            for (int i = 0; i < 61; i++) r.push(0);
            break;
        }
        case 0x000E: { // IsServiceRegistered(name[8], length) -> bool: they all are, from the start
            auto r = req.reply(2, 0);
            r.push(1);
            break;
        }
        case 0x000B: { // ReceiveNotification"""))
    edit("hle/cfg.cpp",
         ('#include "dump.h"\n', '#include "dump.h"\n\n#include <string>\nnamespace act_server {\nstd::string console_serial(); // act_server.cpp\n}\n'),
         ("        case 0x0407: { // SecureInfoGetByte101",
          """        case 0x000B: { // IsFangateSupported (the NFC reader/writer accessory over infrared): no
            auto r = req.reply(2, 0);
            r.push(0);
            break;
        }
        // factory settings of a part, as the console's cfg module gives them: what System Settings
        // starts a calibration from, and what System Transfer keeps of the console it empties
        case 0x081A: // sound codec
        case 0x081B: // the two sticks
        case 0x0820: { // Super-Stable 3D (the face tracking)
            const uint32_t size = req.arg(0), at = req.in[3];
            std::vector<uint8_t> data = factory_settings(req.id());
            if (at && size) {
                data.resize(size, 0);
                std::memcpy(mem::ptr(at), data.data(), size);
            }
            auto r = req.reply(1, 2, 0);
            r.push(req.in[2]);
            r.push(at);
            break;
        }
        case 0x081D: // and putting them back
        case 0x081F: {
            const uint32_t id = req.id() == 0x081D ? 0x00040004 : 0x00180001;
            blocks[id] = written[id] = factory_settings(req.id() == 0x081D ? 0x081B : 0x0820);
            save_blocks();
            req.reply(1, 0);
            break;
        }
        case 0x0408: { // SecureInfoGetSerialNo(size; buffer): as on the console, without the check digit
            const uint32_t size = req.arg(0), at = req.in[3];
            const std::string serial = act_server::console_serial();
            if (at && size) {
                std::memset(mem::ptr(at), 0, size);
                std::memcpy(mem::ptr(at), serial.data(), std::min<size_t>(serial.size(), size - 1));
            }
            auto r = req.reply(1, 2, 0);
            r.push(req.in[2]);
            r.push(at);
            break;
        }
        case 0x040F: // ClearParentalControls
            blocks[0x000C0000].assign(0xC0, 0);
            written[0x000C0000] = blocks[0x000C0000];
            save_blocks();
            req.reply(1, 0);
            break;
        case 0x0407: { // SecureInfoGetByte101"""))


def gsp_queues(edit):
    """A program that goes to the background gives its interrupt queue back (UnregisterInterruptRelayQueue)
    and registers again when it returns. The console gives it the same thread index; here it got the next
    one, and only the first one's picture swaps were looked at: the screen kept showing one of the two
    buffers, so half of the pictures were lost (the HOME Menu over a suspended program, at 30 a second)."""
    edit("hle/gsp.cpp",
         ("""        for (uint32_t screen = 0; screen < 2; screen++) {
            uint8_t *u = shm(0x200 + screen * 0x40);
            if (!u[1]) continue;
""", """        for (uint32_t block = 0; block < threads * 2; block++) {
            const uint32_t screen = block & 1;
            uint8_t *u = shm(0x200 + block * 0x40);
            if (!u[1]) continue;
"""),
         ("        case 0x0014: // UnregisterInterruptRelayQueue\n", ""),
         ("        case 0x0005: // SetBufferSwap(screen, framebuffer info)\n",
          """        case 0x0014: // UnregisterInterruptRelayQueue: the last one registered is free again
            if (threads) {
                events[--threads] = nullptr;
                if (shared->mapped) std::memset(shm(threads * 0x40), 0, 0x40); // its interrupts
            }
            LOG("gsp: interrupt queue %u given back", threads);
            req.reply(1, 0);
            break;
        case 0x0005: // SetBufferSwap(screen, framebuffer info)
"""))


def player_choices(edit):
    """The port's options in Settings that are for one game too (host_main.cpp: use_settings_of): the picture's
    filter and what is behind the screens (split_view.h), how far a stick is pushed before it counts, the
    buttons. F11 keeps only the full screen: the buttons and the 3D picture in force may be this game's."""
    edit("frontend/sdl.cpp",
         ("    home::Backdrop backdrop;\n", "    home::Backdrop backdrop;\n    home::Picture picture;\n    int look = -1; // the filter and the backdrop of the last picture\n"),
         ("        moved |= screen_rects != rects;\n", "        moved |= screen_rects != rects || look != home::Picture::look();\n        look = home::Picture::look();\n"),
         ("        if (view.layout != view.STACKED) backdrop.draw(", "        backdrop.draw("),
         ("            if (view.rect[i].w > 0) SDL_RenderTexture(renderer, shown[i], nullptr, &view.rect[i]);\n",
          "            if (view.rect[i].w > 0) picture.draw(renderer, shown[i], i, view.rect[i]);\n"),
         ("    constexpr int DEADZONE = 6000;\n", "    const int DEADZONE = home::stick_zone();\n"),
         ("                    s.save();\n",
          "                    Settings kept;\n                    kept.load();\n                    kept.fullscreen = s.fullscreen;\n                    kept.save();\n"),
         ("    chosen.load();\n", "    chosen.load();\n    chosen.load_from(std::filesystem::u8path(SDL_GetStringProperty(SDL_GetGlobalProperties(), \"home.game_settings\", \"\")));\n"))
    edit("frontend/settings.h",
         ("    void load();\n", "    void load();\n    void load_from(const std::filesystem::path &file); // one game's own lines, over the others\n"),
         ("#include <map>\n", "#include <filesystem>\n#include <map>\n"))
    edit("frontend/settings.cpp",
         ("void Settings::load() {\n    std::ifstream f(file());\n",
          "void Settings::load() { load_from(file()); }\n\nvoid Settings::load_from(const std::filesystem::path &from) {\n    std::ifstream f(from);\n"),
         ('SDL_GetNumberProperty(SDL_GetGlobalProperties(), "home.stereo", stereo_mode)', "stereo_mode"))


def luma(edit):
    """What Luma3DS gives programs (home_menu/luma.cpp, hbldr.cpp): files over a game's RomFS
    (luma/titles/<id>/romfs) and its region and language (locale.txt), the homebrew loader's port, and its
    version (svcGetSystemInfo 0x10000). A port that doesn't exist is an answer, not the end."""
    # Rosalina's options (home_menu/rosalina_tools.cpp): where each screen is in the window, for its
    # filters; the depth of the 3D picture; the correction of the PC's clock (NTP)
    edit("frontend/sdl.cpp",
         ("        view.update(ow, oh, s.split_view, phone);\n",
          "        view.update(ow, oh, s.split_view, phone);\n"
          "        char rects[160];\n"
          "        std::snprintf(rects, sizeof rects, \"%.1f %.1f %.1f %.1f %.1f %.1f %.1f %.1f\", view.rect[0].x, view.rect[0].y, view.rect[0].w,\n"
          "                      view.rect[0].h, view.rect[1].x, view.rect[1].y, view.rect[1].w, view.rect[1].h);\n"
          "        moved |= screen_rects != rects;\n"
          "        screen_rects = rects;\n"
          "        SDL_SetStringProperty(SDL_GetGlobalProperties(), \"home.screen_rects\", rects);\n"),
         ("        if (!fresh && !always_present) continue;\n",
          "        if (!fresh && !moved && !always_present) continue;\n"
          "        moved = false;\n"
          "        if (screen_rects != SDL_GetStringProperty(SDL_GetGlobalProperties(), \"home.screen_rects\", \"\"))\n"
          "            SDL_SetStringProperty(SDL_GetGlobalProperties(), \"home.screen_rects\", screen_rects.c_str());\n"),
         ("    auto relayout = [&] {\n", "    bool moved = true; // the screens have another place\n    std::string screen_rects; // the property is the window's: another module may have set it since\n    auto relayout = [&] {\n"))
    edit("hle/gsp.cpp",
         ("const float slider = stereo || setup ? 1.0f : 0.0f;",
          "const float slider = setup ? 1.0f : stereo ? SDL_GetFloatProperty(SDL_GetGlobalProperties(), \"home.stereo_depth\", 1.0f) : 0.0f;"))
    offset = " + std::chrono::milliseconds(SDL_GetNumberProperty(SDL_GetGlobalProperties(), \"home.time_offset\", 0));"
    edit("kernel/kernel.cpp",
         ("        auto now = std::chrono::system_clock::now();\n        std::time_t t",
          "        auto now = std::chrono::system_clock::now()" + offset + "\n        std::time_t t"),
         ('#include "game_code.h"\n', '#include "game_code.h"\n#include <SDL3/SDL.h>\n'))
    edit("hle/ptm.cpp",
         ("                const auto now = std::chrono::system_clock::now();\n                const std::time_t t = ",
          "                const auto now = std::chrono::system_clock::now()" + offset + "\n                const std::time_t t = "))
    edit("dump.h",
         ("    uint64_t update_romfs_size() const;\n",
          "    uint64_t update_romfs_size() const;\n"
          "    void layer(const std::filesystem::path &folder); // luma.cpp: over the game's and its update's\n"),
         ("    uint64_t romfs_size() const { return romfs_size_; }\n",
          "    uint64_t romfs_size() const { return layer_ ? layer_->size() : romfs_size_; }\n"
          "    void replace_code(std::vector<uint8_t> code) { code_ = std::move(code); } // luma.cpp\n"),
         ("private:\n    struct Update;",
          "private:\n    std::shared_ptr<luma::Layer> layer_, update_layer_;\n"
          "    uint64_t read_original(uint64_t offset, void *out, uint64_t size);\n"
          "    uint64_t read_update_original(uint64_t offset, void *out, uint64_t size);\n    struct Update;"),
         ('#include "level5.h"\n', '#include "level5.h"\n#include "luma.h"\n'))
    edit("dump.cpp",
         ("uint64_t Dump::update_romfs_size() const { return update_ ? update_->romfs_size : 0; }\n",
          """uint64_t Dump::update_romfs_size() const { return update_layer_ ? update_layer_->size() : update_ ? update_->romfs_size : 0; }

uint64_t Dump::read_romfs(uint64_t offset, void *out, uint64_t size) {
    if (!layer_) return read_original(offset, out, size);
    return layer_->read([this](uint64_t o, void *p, uint64_t n) { return read_original(o, p, n); }, offset, out, size);
}
uint64_t Dump::read_update_romfs(uint64_t offset, void *out, uint64_t size) {
    if (!update_layer_) return read_update_original(offset, out, size);
    return update_layer_->read([this](uint64_t o, void *p, uint64_t n) { return read_update_original(o, p, n); }, offset, out, size);
}
void Dump::layer(const std::filesystem::path &folder) {
    layer_ = luma::Layer::make([this](uint64_t o, void *p, uint64_t n) { return read_original(o, p, n); }, romfs_size_, folder);
    if (update_ && update_->romfs_size)
        update_layer_ = luma::Layer::make([this](uint64_t o, void *p, uint64_t n) { return read_update_original(o, p, n); },
                                          update_->romfs_size, folder);
}
"""),
         ("uint64_t Dump::read_update_romfs(uint64_t offset, void *out, uint64_t size) {\n    if (!update_ ||",
          "uint64_t Dump::read_update_original(uint64_t offset, void *out, uint64_t size) {\n    if (!update_ ||"),
         ("uint64_t Dump::read_romfs(uint64_t offset, void *out, uint64_t size) {\n    if (offset >= romfs_size_)",
          "uint64_t Dump::read_original(uint64_t offset, void *out, uint64_t size) {\n    if (offset >= romfs_size_)"))
    # cheats.cpp: at each VBlank, with what is held and touched
    edit("hle/hid.cpp",
         ("void (*ir_rst_sample)(", "std::atomic<uint32_t> hid_held{0}, hid_touch{0}; // home_menu/cheats.cpp\nvoid (*ir_rst_sample)("),
         ("        write32(PAD + 0x1C, in.buttons);\n",
          "        write32(PAD + 0x1C, in.buttons);\n"
          "        hid_held = in.buttons, hid_touch = uint32_t(in.touch_x) | uint32_t(in.touch_y) << 16;\n"),
         ("#include <algorithm>\n#include <cmath>\n", "#include <algorithm>\n#include <atomic>\n#include <cmath>\n"))
    edit("hle/gsp.cpp",
         ("            gsp_vblanks++;\n", "            gsp_vblanks++;\n            cheats::frame();\n"),
         ("namespace hle {\n", "namespace cheats {\nvoid frame(); // home_menu/cheats.cpp\n}\nnamespace hle {\n"))
    edit("hle/service.cpp",
         ('    if (name == "err:f") {', '    if (name == "hb:ldr") return homebrew_loader(); // home_menu/hbldr.cpp\n    if (name == "plg:ldr") return plugin_loader(); // home_menu/plugins.cpp\n    if (name == "err:f") {'),
         ("std::shared_ptr<Service> find_port(", "std::shared_ptr<Service> homebrew_loader();\nstd::shared_ptr<Service> plugin_loader();\nstd::shared_ptr<Service> find_port("))
    edit("kernel/svc.cpp",
         ("        auto obj = get<WaitObject>(mem::read32(list + i * 4));\n        if (!obj) return RESULT_INVALID_HANDLE;\n",
          """        auto obj = get<WaitObject>(mem::read32(list + i * 4));
        if (!obj) {
            static std::atomic<uint32_t> told;
            if (told++ < 8) LOG("[svc] waiting on %u handles: %08x (the number %u) is none (lr=%08x)", count, mem::read32(list + i * 4), i, c->r[14]);
            return RESULT_INVALID_HANDLE;
        }
"""),
         ('        if (!service) fatal("ConnectToPort(\\"%s\\"): unknown port", name.c_str());\n',
          '        if (!service) {\n            LOG("ConnectToPort(\\"%s\\"): there is no such port", name.c_str());\n'
          '            c->r[1] = 0;\n            return 0xD88007FA;\n        }\n'),
         ("    case 0x3E: // ControlPerformanceCounter\n",
          """    case 0xB0: { // Luma3DS's ControlService(0: take a client's session with a service (out, name); 1: its name)
        if (c->r[0] == 0) {
            const std::string name = read_cstring(c->r[2], 12);
            auto service = hle::get_service(name);
            if (!service) return 0xD88007FA;
            mem::write32(c->r[1], add_handle(std::make_shared<Session>(service)));
            return RESULT_OK;
        }
        if (c->r[0] == 1) {
            auto s = get<Session>(c->r[2]);
            if (!s) return RESULT_INVALID_HANDLE;
            char name[12] = {};
            std::strncpy(name, s->service->name.c_str(), 11);
            std::memcpy(mem::ptr(c->r[1]), name, sizeof name);
            return RESULT_OK;
        }
        return 0xF8C007F4;
    }
    case 0x91: // Luma3DS's cache operations: memory is always coherent here
    case 0x92:
    case 0x93:
    case 0x94:
        return RESULT_OK;
    case 0x3E: // ControlPerformanceCounter
"""),
         ('        LOG_SVC("GetSystemInfo type %u param %u", c->r[1], c->r[2]);\n',
          '        LOG_SVC("GetSystemInfo type %u param %u", c->r[1], c->r[2]);\n'
          '        if (c->r[1] == 0x10000 && c->r[2] == 0) { // Luma3DS\'s version, whose files are followed: 13.5\n'
          '            c->r[1] = 13u << 24 | 5u << 16;\n            c->r[2] = 0;\n            return RESULT_OK;\n        }\n'))
    edit("hle/cfg.cpp",
         ("            refresh_blocks();\n            auto it = blocks.find(id);\n",
          """            refresh_blocks();
            if (const luma::Locale &l = luma::locale(); l.region >= 0 || l.language >= 0) { // locale.txt
                if (id == 0x000A0002 && l.language >= 0) blocks[id] = {uint8_t(l.language)};
                // the player's language, if consoles of that region have it (the first of theirs if not)
                static const uint16_t spoken[7] = {0x001, 0x226, 0x73E, 0x002, 0x040, 0x080, 0x800};
                const auto known = blocks.find(0x000A0002);
                int language = l.language >= 0 ? l.language : known != blocks.end() && !known->second.empty() ? known->second[0] : 1;
                if (l.language < 0 && l.region >= 0 && !(spoken[l.region] >> language & 1)) {
                    static const uint8_t first[7] = {0, 1, 1, 1, 6, 7, 11};
                    language = first[l.region];
                    if (id == 0x000A0002) blocks[id] = {uint8_t(language)};
                }
                if (id == 0x000B0000 && l.region >= 0 && l.region != console_identity().region) {
                    static const uint8_t country[7] = {1, 49, 110, 65, 160, 136, 128};
                    blocks[id] = {0, 0, 0, l.region == 2 ? european_country(uint8_t(language)) : country[l.region]};
                }
            }
            auto it = blocks.find(id);
"""),
         ("            r.push(console_identity().region);\n",
          "            r.push(luma::locale().region >= 0 ? uint8_t(luma::locale().region) : console_identity().region);\n"),
         ("            r.push(console_identity().region == REGION_USA ? 1 : 0);\n",
          "            r.push((luma::locale().region >= 0 ? luma::locale().region : console_identity().region) == REGION_USA ? 1 : 0);\n"),
         ('#include "log.h"\n', '#include "log.h"\n#include "luma.h"\n'))
    edit("hle/apt.cpp",
         ("            jump_title = uint64_t(req.arg(2)) << 32 | req.arg(1);\n",
          "            jump_title = uint64_t(req.arg(2)) << 32 | req.arg(1);\n"
          "            // itself: a homebrew that ends, back to the launcher whose title it runs under\n"
          "            if ((req.arg(0) & 0xFF) == 2)\n"
          "                jump_title = uint32_t(dump().program_id() >> 32) == 0x0004000F ? 0x000400000D921E00ULL : dump().program_id();\n"))
    edit("hle/fs.cpp",
         ("        case SHARED_EXT_SAVE_DATA: {\n",
          """        case 0x567890B2: { // another title's save (Checkpoint): media, title id low, high
            uint32_t w[3] = {};
            std::memcpy(w, path.data.data(), std::min<size_t>(path.data.size(), sizeof w));
            const uint64_t title = uint64_t(w[2]) << 32 | w[1];
            const fs::path root = platform::game_dir(title) / "save";
            if (!fs::exists(root)) return ERR_NOT_FORMATTED;
            *out = {id, root};
            return kernel::RESULT_OK;
        }
        case SHARED_EXT_SAVE_DATA: {
"""),
         ("        case 0x0852: { // DeleteExtSaveData(",
          """        case 0x0819:   // GetSdmcCid(size, buffer)
        case 0x081A: { // GetNandCid: the cards' numbers, made up (there are no cards)
            static const uint8_t cid[16] = {0x03, 'S', 'D', 'P', 'C', '3', 'D', 'S', 0x10, 0, 0, 0, uint8_t(req.id()), 0, 0, 1};
            std::memcpy(mem::ptr(req.arg(2)), cid, std::min<uint32_t>(req.arg(0), sizeof cid));
            req.reply(1, 0);
            break;
        }
        case 0x0830: { // CreateLegacyExtSaveData(media, id low, id high, icon size, dirs, files, icon)
            std::error_code ec;
            fs::create_directories(extdata_root(req.arg(1), req.arg(2)), ec);
            LOG("fs: created extra save data %08x%08x", req.arg(2), req.arg(1));
            req.reply(1, 0);
            break;
        }
        case 0x0852: { // DeleteExtSaveData("""))


def card_writes(edit):
    """What a game writes to its save data and extra data takes the time of a console's SD card (about 5 MB/s
    and half a millisecond per request); only the thread that asked waits. Swapdoodle shows each notice for at
    least 90 pictures and queues the next one meanwhile: with its files made at once, the order to close came
    before "Preparing..." was up, and nothing closed it after. HOME_CARD_SPEED=<KB/s> changes it (0: at once)."""
    edit("kernel/kernel.h",
         ("void block_current(std::unique_lock<std::mutex> &lk);\n",
          "void block_current(std::unique_lock<std::mutex> &lk);\n"
          "extern thread_local int64_t request_ns; // how long the request being answered takes on a console\n"))
    edit("kernel/svc.cpp",
         ("        hle::handle_request(lk, c, *s->service);\n",
          """        request_ns = 0;
        hle::handle_request(lk, c, *s->service);
        if (const int64_t ns = std::exchange(request_ns, 0); ns > 0) {
            Thread *t = current_thread();
            t->wait_id = k().next_wait_id++;
            arm_wait_timeout(t, ns);
            block_current(lk);
        }
"""))
    edit("kernel/kernel.cpp",
         ("void block_current(std::unique_lock<std::mutex> &lk) {\n",
          "thread_local int64_t request_ns = 0;\nvoid block_current(std::unique_lock<std::mutex> &lk) {\n"))
    edit("hle/fs.cpp",
         ("struct File : Service {\n",
          """void card_write(uint64_t bytes) {
    static const uint64_t speed = [] {
        const char *env = std::getenv("HOME_CARD_SPEED");
        return env ? std::strtoull(env, nullptr, 10) * 1000 : 5000000ull;
    }();
    if (speed && dump().program_id() >> 32 == 0x00040000) kernel::request_ns += int64_t(500000 + bytes * 1000000000 / speed);
}

struct File : Service {
    bool on_card = false; // of a save or extra data: card_write
"""),
         ("            if (req.arg(3) & 1) host.flush();\n",
          "            if (req.arg(3) & 1) host.flush();\n            if (on_card) card_write(len);\n"),
         ("std::shared_ptr<File> *out) {\n        auto f = std::make_shared<File>();\n",
          "std::shared_ptr<File> *out) {\n        auto f = std::make_shared<File>();\n"
          "        f->on_card = a.id == SAVE_DATA || a.id == EXT_SAVE_DATA;\n"),
         ("                fs::resize_file(*p, size);\n",
          "                fs::resize_file(*p, size);\n"
          "                if (a->id == SAVE_DATA || a->id == EXT_SAVE_DATA) card_write(size);\n"))


def new_threads(edit):
    """A new thread's first request to a service lets its creator run on. On a console the request goes to
    another process and its thread waits; here it is answered at once, and a thread with priority that only
    asks something of a service ended before svcCreateThread's caller had gone on: libctru's
    threadGetHandle then gives -1, and Checkpoint waited on that."""
    edit("kernel/kernel.h",
         ("    int32_t priority = 0;\n    int32_t core = 0;\n",
          "    int32_t priority = 0;\n    int32_t core = 0;\n    Thread *creator = nullptr; // until its first request\n"))
    edit("kernel/svc.cpp",
         ("        if (int32_t(c->r[4]) >= 1) other_core_created = true, set_core(",
          "        t->creator = current_thread();\n"
          "        if (int32_t(c->r[4]) >= 1) other_core_created = true, set_core("),
         ("        hle::current_session = s.get();\n        hle::handle_request(lk, c, *s->service);\n",
          """        if (Thread *t = current_thread(); t && t->creator) {
            Thread *creator = std::exchange(t->creator, nullptr);
            if (creator->state == ThreadState::Ready && creator->priority > t->priority) {
                t->wait_id = k().next_wait_id++;
                arm_wait_timeout(t, 500000);
                block_current(lk);
            }
        }
        hle::current_session = s.get();
        hle::handle_request(lk, c, *s->service);
"""),
         ('#include "kernel.h"\n', '#include "kernel.h"\n\n#include <utility>\n'))


def released_blocks(edit):
    """UnmapMemoryBlock (svc 0x20): the program gives the address back, and may map the block again somewhere
    else (the HOME Menu, waking up over a program it was told to start by Notifications: it ended with "aliasing
    not supported"). The block stays where it was, with its contents, until it is mapped elsewhere or
    something else takes its place; its contents go with it."""
    edit("kernel/svc.cpp",
         ("""        uint32_t at = c->r[1];
        if (sm->mapped) {
""", """        uint32_t at = c->r[1];
        if (!plugins::loaded) {
            auto &released = released_blocks();
            const auto leave = [](SharedMemory &b) { // its contents wait for its next place
                b.initial.assign(mem::ptr(b.address), mem::ptr(b.address) + b.size);
                k().regions.erase(b.address);
                b.mapped = false;
            };
            const auto own = std::find(released.begin(), released.end(), sm);
            if (own != released.end()) {
                released.erase(own);
                if (sm->mapped && at && at != sm->address) leave(*sm);
            }
            const uint32_t end = at + uint32_t(mem::page_up(sm->size));
            for (auto it = released.begin(); at && it != released.end();) {
                SharedMemory &b = **it;
                if (b.mapped && b.address < end && at < b.address + uint32_t(mem::page_up(b.size))) {
                    leave(b);
                    it = released.erase(it);
                } else {
                    ++it;
                }
            }
        }
        if (sm->mapped) {
"""),
         ("""    case 0x20: return RESULT_OK;
""", """    case 0x20: { // UnmapMemoryBlock(handle, address)
        auto sm = get<SharedMemory>(c->r[0]);
        auto &released = released_blocks();
        if (sm && sm->mapped && sm->name != "guest" && !plugins::loaded &&
            std::find(released.begin(), released.end(), sm) == released.end())
            released.push_back(sm);
        return RESULT_OK;
    }
"""))
    source = edit.read("kernel/svc.cpp")
    at = source.index("namespace kernel {\n") + len("namespace kernel {\n")
    line = source[at:source.index("\n", source.index("\n", at) + 1) + 1]
    edit("kernel/svc.cpp",
         ("namespace kernel {\n" + line, """namespace kernel {

// blocks the program unmapped, still where they were (UnmapMemoryBlock)
static std::vector<std::shared_ptr<SharedMemory>> &released_blocks() {
    static std::vector<std::shared_ptr<SharedMemory>> blocks;
    return blocks;
}
""" + line))


def prepare(upstream, output):
    for directory in ("src", "include"):
        shutil.copytree(upstream / directory, output / directory, dirs_exist_ok=True)
    edit = Editor(output / "src")
    frontend(edit)
    split_view(edit)
    gpu(edit)
    services(edit)
    network(edit)
    own_mii(edit)
    files(edit)
    config(edit)
    memory(edit)
    other_core(edit)
    file_paths(edit)
    no_romfs(edit)
    procedural_textures(edit)
    pause(edit)
    dsp_sleep(edit)
    ends(edit)
    fast_calls(edit)
    preemption(edit)
    gsp_command_queue(edit)
    picture_rate(edit, ("        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};\n",
                        "        for (int s = 0; s < 2; s++) // the picture's number, or its buffer if the CPU draws it\n"
                        "            if (const uint64_t n = pica::gpu::lcd_picture(lcd[s].addr); lcd[s].addr) picture_rate.seen(s, n ? n : lcd[s].addr);\n"
                        "        static const int widths[2] = {frontend::TOP_WIDTH, frontend::BOTTOM_WIDTH};\n"))
    gpu_keeps_priority(edit)
    country_codes(edit)
    lcd_crop(edit)
    strip_columns(edit)
    fast_shader(edit)
    parallel_vertices(edit)
    published_screens(edit)
    pc_keyboard(edit)
    missing_code(edit)
    import_veneers(edit)
    patch_titles(edit)
    gsp_queue(edit)
    scheduler_watchdog(edit)
    drag_command(edit)
    fcram_targets(edit)
    readback_log(edit)
    aliased_surfaces(edit)
    play_history(edit)
    ptm_shell(edit)
    home_jump(edit)
    application_jump(edit)
    library_applets(edit)
    shared_initial(edit)
    streetpass(edit)
    only_new_frames(edit)
    exclusive_monitor(edit)
    lcd_readback_hook(edit)
    one_eye(edit)
    stereo_mode(edit)
    phone_screen(edit)
    black_screens(edit)
    richer_thread_dump(edit)
    process_info(edit)
    kernel_completeness(edit)
    retail_unit(edit)
    geometry_shader(edit)
    gpu_guards(edit)
    hang_report(edit)
    application_library_messages(edit)
    console_model(edit)
    new_3ds_controls(edit)
    texture_mipmaps(edit)
    fast_textures(edit)
    surface_mipmaps(edit)
    reused_targets(edit)
    surface_hashes(edit)
    gpu_feature_notes(edit)
    shader_rules(edit)
    lighting_rules(edit)
    light_tables(edit)
    table_textures(edit)
    gsp_rules(edit)
    vertex_rules(edit)
    transfer_notes(edit)
    gsp_service_rules(edit)
    svc_rules(edit)
    fs_rules(edit)
    dsp_rules(edit)
    hid_rules(edit)
    motion_sensors(edit)
    motion_rate(edit)
    deadlock_dump(edit)
    daemon_service_rules(edit)
    apt_rules(edit)
    svc_complete(edit)
    y2r_rules(edit)
    keep_other_settings(edit)
    loop_preemption(edit)
    cro_overlays(edit)
    interpreted_code(edit)
    cores(edit)
    cpu_log(edit)
    memory_transfers(edit)
    call_log(edit)
    linear_base(edit)
    plugin_loader(edit)
    transition_lock(edit)
    file_errors(edit)
    service_sessions(edit)
    menu_boot_commands(edit)
    console_details(edit)
    gsp_queues(edit)
    luma(edit)
    new_threads(edit)
    card_writes(edit)
    steady_sound(edit)
    plugin_pause(edit)
    voice_reset(edit)
    surround_sound(edit)
    pica_effects(edit)
    more_services(edit)
    tall_screen(edit)
    fast_shaders(edit)
    vertex_batches(edit)
    phone_processor(edit)
    lcd_copies(edit)
    cropped_columns(edit)
    console_clock(edit)
    pedometer(edit)
    released_blocks(edit)
    player_choices(edit)
    source = edit.read("platform.cpp")
    edit("platform.cpp",
         ('#include "log.h"', '#include "log.h"\n#include <SDL3/SDL.h>'),
         (between(source, "        std::filesystem::path base;", "        std::filesystem::create_directories(d);"),
          '''        const char *override_path = std::getenv("HOME_DATA_DIR");
        const char *base = SDL_GetBasePath();
        auto d = override_path && *override_path
                     ? std::filesystem::path(override_path)
                     : std::filesystem::u8path(base ? base : ".") / "userdata" / "home-menu";
'''))
    for path in edit.src.rglob("*"):
        if path.suffix in (".h", ".cpp"):
            content = path.read_text(encoding="utf-8")
            if "YW2_" in content:
                path.write_text(content.replace("YW2_", "HOME_"), encoding="utf-8")
    compile_shaders(output / "src")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("upstream", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    # made aside, and only what changed written: a new date on recomp.h compiles every program again
    import tempfile
    sys.path.insert(0, str(Path(__file__).resolve().parent))  # the portable Python has no script folder in it
    from sync_tree import sync
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent) as made:
        prepare(args.upstream, Path(made) / "runtime")
        print("runtime: %d files, %d changed, %d removed" % sync(Path(made) / "runtime", args.output))
