"""Guest threads and host threads sharing memory, for the runtime (the HOME Menu's,
its applets' and the installed titles'): the exclusive monitor and GSP's command and interrupt queues.
The `edit` arguments are Editor (home_menu/prepare_runtime.py) or Files (module_runtime.py)."""

# emit.rs (tools/recomp): ldrex and strex as the console does them, see monitor_header
MONITOR_EMIT = (
         ("""            Op::Ldrex { size, rt, rn } => {
                let a = rd(*rn);
                match size {
                    MemSize::Dual => writeln!(o, "ctx->r[{rt}] = rd32({a}); ctx->r[{}] = rd32({a} + 4);", rt + 1).unwrap(),
                    _ => writeln!(o, "ctx->r[{rt}] = {}({a});", load_fn(*size)).unwrap(),
                }
            }
            Op::Strex { size, rd: d, rt, rn } => {
                let a = rd(*rn);
                match size {
                    MemSize::Dual => writeln!(o, "wr32({a}, {}); wr32({a} + 4, {});", rd(*rt), rd(rt + 1)).unwrap(),
                    _ => writeln!(o, "{}({a}, {});", store_fn(*size), rd(*rt)).unwrap(),
                }
                writeln!(o, "ctx->r[{d}] = 0;").unwrap();
            }""",
          """            Op::Ldrex { size, rt, rn } => {
                let a = rd(*rn);
                match size {
                    MemSize::Dual => writeln!(o, "{{ uint64_t v = recomp_ldrex64({a}); ctx->r[{rt}] = (uint32_t)v; ctx->r[{}] = (uint32_t)(v >> 32); }}", rt + 1).unwrap(),
                    MemSize::Byte | MemSize::SignedByte => writeln!(o, "ctx->r[{rt}] = recomp_ldrex8({a});").unwrap(),
                    MemSize::Half | MemSize::SignedHalf => writeln!(o, "ctx->r[{rt}] = recomp_ldrex16({a});").unwrap(),
                    _ => writeln!(o, "ctx->r[{rt}] = recomp_ldrex32({a});").unwrap(),
                }
            }
            Op::Strex { size, rd: d, rt, rn } => {
                let a = rd(*rn);
                match size {
                    MemSize::Dual => writeln!(o, "ctx->r[{d}] = recomp_strex64({a}, (uint64_t){} | ((uint64_t){} << 32));", rd(*rt), rd(rt + 1)).unwrap(),
                    MemSize::Byte | MemSize::SignedByte => writeln!(o, "ctx->r[{d}] = recomp_strex8({a}, {});", rd(*rt)).unwrap(),
                    MemSize::Half | MemSize::SignedHalf => writeln!(o, "ctx->r[{d}] = recomp_strex16({a}, {});", rd(*rt)).unwrap(),
                    _ => writeln!(o, "ctx->r[{d}] = recomp_strex32({a}, {});", rd(*rt)).unwrap(),
                }
            }
            Op::Clrex => writeln!(o, "recomp_clrex();").unwrap(),"""),
         ("            Op::Clrex | Op::Pld | Op::Hint(_) => {}", "            Op::Pld | Op::Hint(_) => {}"))


def monitor_header(edit):
    """recomp_ldrex*/recomp_strex*/recomp_clrex for the recompiled code: a per-thread monitor, the
    address and the value read."""
    edit("../include/recomp.h",
         ("static inline void wr8(uint32_t a, uint32_t v) { recomp_mem[a] = (uint8_t)v; }\n",
          """static inline void wr8(uint32_t a, uint32_t v) { recomp_mem[a] = (uint8_t)v; }

/* exclusive monitor (exclusive_monitor in home_menu/prepare_runtime.py): strex stores only if the
 * memory still holds what ldrex read, with a compare-and-swap against host threads; 0 = stored */
#ifdef __cplusplus
extern "C" thread_local uint32_t recomp_excl_addr;
extern "C" thread_local uint64_t recomp_excl_value;
#else
extern _Thread_local uint32_t recomp_excl_addr;
extern _Thread_local uint64_t recomp_excl_value;
#endif
#define RECOMP_LDREX(T, a) \\
    T v = __atomic_load_n((T *)(recomp_mem + (a)), __ATOMIC_SEQ_CST); \\
    recomp_excl_addr = (a), recomp_excl_value = v; \\
    return v;
#define RECOMP_STREX(T, a, v) \\
    if (recomp_excl_addr != (a)) return 1; \\
    recomp_excl_addr = 0xFFFFFFFFu; \\
    T expected = (T)recomp_excl_value; \\
    return __atomic_compare_exchange_n((T *)(recomp_mem + (a)), &expected, (T)(v), 0, __ATOMIC_SEQ_CST, \\
                                       __ATOMIC_SEQ_CST) ? 0 : 1;
static inline uint32_t recomp_ldrex8(uint32_t a) { RECOMP_LDREX(uint8_t, a) }
static inline uint32_t recomp_ldrex16(uint32_t a) { RECOMP_LDREX(uint16_t, a) }
static inline uint32_t recomp_ldrex32(uint32_t a) { RECOMP_LDREX(uint32_t, a) }
static inline uint64_t recomp_ldrex64(uint32_t a) { RECOMP_LDREX(uint64_t, a) }
static inline uint32_t recomp_strex8(uint32_t a, uint32_t v) { RECOMP_STREX(uint8_t, a, v) }
static inline uint32_t recomp_strex16(uint32_t a, uint32_t v) { RECOMP_STREX(uint16_t, a, v) }
static inline uint32_t recomp_strex32(uint32_t a, uint32_t v) { RECOMP_STREX(uint32_t, a, v) }
static inline uint32_t recomp_strex64(uint32_t a, uint64_t v) { RECOMP_STREX(uint64_t, a, v) }
static inline void recomp_clrex(void) { recomp_excl_addr = 0xFFFFFFFFu; }
"""))
    log = edit.read("log.cpp")
    first = log.index("namespace")
    edit("log.cpp", (log[:first], log[:first] +
         '// the exclusive monitor (recomp.h)\n'
         'extern "C" thread_local uint32_t recomp_excl_addr = 0xFFFFFFFFu;\n'
         'extern "C" thread_local uint64_t recomp_excl_value = 0;\n\n'))


def picture_rate(edit, per_refresh=None):
    """The program's own pictures per second (the property home.game_fps, for the host's counter), not
    the window's: a picture counts once, when a screen first shows it. A screen that shows another
    buffer has a new one; with per_refresh (the home runtime: its GPU numbers the pictures), looked at
    at each refresh instead, so a program that keeps drawing in the same buffer counts too."""
    edit("hle/gsp.cpp",
         ("    void set_buffer(uint32_t screen, const uint32_t *info) {\n        if (screen > 1) return;\n",
          """    struct PictureRate {
        uint64_t last[2] = {}, since = 0;
        int count[2] = {};
        void seen(int screen, uint64_t picture) {
            if (picture != last[screen]) last[screen] = picture, count[screen]++;
            const uint64_t now = SDL_GetTicksNS(), past = now - since;
            if (past < 1000000000) return;
            if (since && past < 2000000000) // otherwise it was paused
                SDL_SetNumberProperty(SDL_GetGlobalProperties(), "home.game_fps",
                                      Sint64((uint64_t(std::max(count[0], count[1])) * 1000000000 + past / 2) / past));
            since = now, count[0] = count[1] = 0;
        }
    } picture_rate;

    void set_buffer(uint32_t screen, const uint32_t *info) {
        if (screen > 1) return;
""" + ("" if per_refresh else "        picture_rate.seen(int(screen), info[1]);\n")),
         ('#include "log.h"\n', '#include "log.h"\n#include <SDL3/SDL.h> // the counter\n'),
         *([per_refresh] if per_refresh else []))


def gsp_command_queue(edit):
    """GSP took the commands that were in a thread's queue when TriggerCmdReqQueue came, ran them and
    then set the queue's count to 0. A command list lets the other guest threads run while the GPU
    works (release_cpu), and the program adds commands meanwhile without triggering again (it only
    does when the count goes from 0 to 1): those were lost. The eShop queued DMAs while a list was
    drawn and waited for them for ever (nn::gx's busy flag, 0x43d3b8+0x11, black screen). Now each
    command is taken off the queue on its own (index + 1, count - 1, in one atomic step on the word
    the program changes with ldrex/strex) until the queue is empty."""
    edit("hle/gsp.cpp",
         ("""        uint8_t index = q[0], count = q[1];
        for (uint8_t i = 0; i < count; i++) {
            uint32_t c[8];
            std::memcpy(c, q + 0x20 + ((index + i) % 15) * 0x20, sizeof c);
            run_command(c, lk);
        }
        q[0] = uint8_t((index + count) % 15);
        q[1] = 0;""",
          """        uint32_t *header = reinterpret_cast<uint32_t *>(q);
        for (;;) {
            uint32_t old = __atomic_load_n(header, __ATOMIC_SEQ_CST);
            const uint8_t index = uint8_t(old), count = uint8_t(old >> 8);
            if (!count) break;
            uint32_t c[8];
            std::memcpy(c, q + 0x20 + (index % 15) * 0x20, sizeof c);
            const uint32_t now = (old & ~0xFFFFu) | uint32_t(count - 1) << 8 | uint32_t((index + 1) % 15);
            if (!__atomic_compare_exchange_n(header, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) continue;
            run_command(c, lk);
        }"""))


def gpu_keeps_priority(edit):
    """While GSP draws a command list, the thread that asked for it lets the others run
    (release_cpu), as the GPU works on its own on a 3DS. But on the console the call returns at once
    and the thread goes on: a thread of lower priority only runs when it blocks. Here any thread ran
    for as long as the drawing took. The eShop broke on it: its loader thread (0x31) added DMAs to
    nn::gx's command list between the main thread (0x30) emptying it and setting it up again, so
    the first request was left empty, the SDK never sent it and waited for its interrupt for ever
    (black screen). Now only threads with priority over the one that draws run meanwhile (interrupt
    threads, timers); the rest wait until it has the CPU back and blocks, as on the console."""
    edit("kernel/kernel.cpp",
         ("""Thread *pick_next() {
    Thread *best = nullptr;
    for (auto &t : k().threads)
        if (t->state == ThreadState::Ready && (!best || t->priority < best->priority)) best = t.get();
    return best;
}""",
          """// while a thread draws (release_cpu_to_higher), only threads with priority over it run
int32_t cpu_floor = INT32_MAX;

Thread *pick_next() {
    Thread *best = nullptr;
    for (auto &t : k().threads)
        if (t->state == ThreadState::Ready && t->priority < cpu_floor && (!best || t->priority < best->priority))
            best = t.get();
    return best;
}"""),
         ("""void reacquire_cpu(std::unique_lock<std::mutex> &lk, Thread *t) {
    t->state = ThreadState::Ready;""",
          """void release_cpu_to_higher() {
    Thread *cur = k().current;
    if (!cur) return;
    cpu_floor = cur->priority;
    release_cpu();
}

void reacquire_cpu(std::unique_lock<std::mutex> &lk, Thread *t) {
    cpu_floor = INT32_MAX;
    t->state = ThreadState::Ready;"""))
    edit("kernel/kernel.h",
         ("void release_cpu();",
          "void release_cpu();\n// the same, but only threads with priority over this one run until it reacquires the CPU\nvoid release_cpu_to_higher();"))
    edit("hle/gsp.cpp",
         ("""                kernel::Thread *self = kernel::current_thread();
                kernel::release_cpu();""",
          """                kernel::Thread *self = kernel::current_thread();
                kernel::release_cpu_to_higher();"""))


def dsp_sleep(edit):
    # a firmware going to sleep still answers: the sound thread waits for that last interrupt, and the
    # menu for the sound thread, before it yields to an application
    edit("hle/dsp.cpp",
         ("        } else if (state == 1 || state == 3) {\n            running = false;\n",
          "        } else if (state == 1 || state == 3) {\n            running = false;\n"
          "            signal(2, PIPE_AUDIO);\n"
          "            asleep_at = kernel::ticks() + kernel::ns_to_ticks(8000000);\n"),
         ("    bool running = false, clock_started = false;\n",
          "    bool running = false, clock_started = false;\n"
          "    uint64_t asleep_at = 0; // when the firmware tells it has stopped\n"),
         # The firmware tells it has stopped (RecvData) once its current frames are out, not at once. New
         # Super Mario Bros. 2 closes the audio events on that answer: its sound thread, on another core,
         # was still at work and then waited on a closed handle (fatal error on HOME). On a console it is
         # already waiting for a frame that doesn't come, and steps aside.
         ("        case 0x0002:   // RecvDataIsReady\n",
          "        case 0x0002:   // RecvDataIsReady\n"
          "            if (kernel::ticks() < asleep_at) {\n"
          "                auto r = req.reply(2, 0);\n"
          "                r.push(0);\n"
          "                break;\n"
          "            }\n"
          "            [[fallthrough]];\n"))


def steady_sound(edit):
    """The sound around HOME: the DSP's clock is the timer thread, and a late one empties the queue (heard
    as broken sound). That thread goes before the others of the PC, a paused module neither queues nor
    starts the device again, and the log says when the sound ran dry. HOME_AUDIO_LOG=1: each late timer
    and each picture that took more than two frames; HOME_AUDIO_PLAIN=1: without the priority, to compare."""
    start = "    timer_thread_id = GetCurrentThreadId();\n"
    raise_it = ("    if (!std::getenv(\"HOME_AUDIO_PLAIN\")) "
                "SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL);\n")
    edit("kernel/kernel.cpp",
         (start, start + raise_it),
         ("""        auto fn = std::move(timers.begin()->second);
        timers.erase(timers.begin());
""", """        static const bool log_late = std::getenv("HOME_AUDIO_LOG") != nullptr;
        if (log_late && ticks_to_ns(now - due) > 8000000) {
            const Thread *cur = k().current;
            LOG("timer: %.1f ms late at %.3f s (thread %d, svc %02x at %08x, lr %08x)", double(ticks_to_ns(now - due)) / 1e6,
                double(ticks_to_ns(now)) / 1e9, cur ? int(cur->id) : -1, cur ? cur->last_svc : 0, cur ? cur->last_svc_addr : 0, cur ? cur->last_svc_lr : 0);
        }
        auto fn = std::move(timers.begin()->second);
        timers.erase(timers.begin());
"""))
    # A console's sound thread always has the next frame ready. Here a late clock made two or more frames in
    # a row, with no turn for the program in between: the same effects frame (the aux buses go through the
    # program) was heard twice and the voices missed their next buffer. Each frame now waits for the
    # program's answer to the one before (it writes the frame counter last), up to six frames; the queue
    # of 50 ms covers it
    edit("hle/dsp.cpp",
         ("                audio::tick();\n                signal(2, PIPE_AUDIO); // \"pipe\" interrupt on the audio pipe each frame\n",
          "                owed++;\n                make_owed();\n"),
         ("            }\n        });\n    }\n\n    void write_audio_pipe(", """            } else owed = 0;
        });
    }

    int owed = 0; // frames the clock asked for and that aren't made yet
    bool looking = false;
    uint32_t answered_at = ~0u; // the program's frame counters when the last one was made
    static uint32_t frame_counters() {
        uint16_t a, b;
        std::memcpy(&a, mem::ptr(0x1FF50000 + 0x7FFE), 2), std::memcpy(&b, mem::ptr(0x1FF70000 + 0x7FFE), 2);
        return uint32_t(a) << 16 | b;
    }
    void make_owed() {
        static const bool plain = std::getenv("HOME_AUDIO_PLAIN") != nullptr, log = std::getenv("HOME_AUDIO_LOG") != nullptr;
        static int made = 0, unanswered = 0, behind = 0;
        while (running && owed > 0) {
            const uint32_t now = frame_counters();
            behind = std::max(behind, owed);
            if (now == answered_at) {
                if (!plain && owed <= 6) {
                    if (!looking) {
                        looking = true;
                        kernel::schedule_timer(500000, [this] { looking = false, make_owed(); });
                    }
                    return;
                }
                unanswered++;
            }
            answered_at = now;
            audio::tick();
            signal(2, PIPE_AUDIO); // "pipe" interrupt on the audio pipe each frame
            owed--;
            if (++made == 400) {
                if (log) LOG("audio: %d of %d frames made without the program's answer (at most %d owed)", unanswered, made, behind);
                made = unanswered = behind = 0;
            }
        }
    }

    void write_audio_pipe("""))
    # the menu and the program over it each write a file of their own: <name>.<when it started, ms>.wav
    edit("frontend/sdl.cpp",
         ("        if (!path || !*path || !(f = std::fopen(path, \"wb\"))) return;\n",
          "        if (!path || !*path) return;\n"
          "        char name[1024];\n"
          "        std::snprintf(name, sizeof name, \"%s.%llx.wav\", path, (unsigned long long)SDL_GetTicks());\n"
          "        if (!(f = std::fopen(name, \"wb\"))) return;\n"))
    edit("frontend/sdl.cpp",
         ("    wav_dump.write(samples, frames);\n    if (!audio_stream) return;\n", "    if (!audio_stream) return;\n"),  # as it is heard
         ("bool audio_playing = false;\n", """bool audio_playing = false;
bool audio_held = false; // the module stands still
// What was queued last (200 ms), to end it softly: the queue of the device can't be changed
std::vector<int16_t> audio_recent;
int audio_fade_in = 0; // samples of the ramp still to come
constexpr int AUDIO_FADE = AUDIO_RATE / 100; // 10 ms
"""),
         ("""    if (!audio_stream) return;
    if (paused) SDL_PauseAudioStreamDevice(audio_stream);
    else SDL_ResumeAudioStreamDevice(audio_stream);
""", """    if (!audio_stream) return;
    std::lock_guard lk(audio_lock);
    if (audio_held == paused) return;
    audio_held = paused;
    if (paused) {
        // what is left fades out in 10 ms, and nothing of it is heard when the module goes on
        const int left = std::min<int>(SDL_GetAudioStreamQueued(audio_stream) / 4, int(audio_recent.size() / 2));
        SDL_ClearAudioStream(audio_stream);
        const int frames = std::min(left, AUDIO_FADE);
        if (audio_playing && frames > 0) {
            std::vector<int16_t> end(audio_recent.end() - left * 2, audio_recent.end() - (left - frames) * 2);
            for (int i = 0; i < frames * 2; i++) end[i] = int16_t(end[i] * (frames - i / 2) / frames);
            wav_dump.write(end.data(), frames);
            SDL_PutAudioStreamData(audio_stream, end.data(), frames * 4);
            SDL_FlushAudioStream(audio_stream);
        }
        audio_playing = false; // the device goes on, silent
    } else {
        SDL_PauseAudioStreamDevice(audio_stream); // until there is enough queued again
        SDL_ClearAudioStream(audio_stream);
        audio_recent.clear();
        audio_fade_in = AUDIO_FADE;
    }
"""),
         ("    std::lock_guard lk(audio_lock);\n    int queued = SDL_GetAudioStreamQueued(audio_stream);\n",
          """    std::lock_guard lk(audio_lock);
    if (audio_held) return;
    int queued = SDL_GetAudioStreamQueued(audio_stream);
    static uint64_t last_frame = 0, said = 0;
    static int dry = 0, worst = 0;
    const uint64_t now = SDL_GetTicks();
    if (audio_playing && queued == 0) dry++, worst = std::max(worst, int(now - last_frame));
    if (dry && now - said >= 2000) {
        LOG("audio: the sound ran dry %d times (longest wait for a frame: %d ms)", dry, worst);
        dry = worst = 0, said = now;
    }
    last_frame = now;
"""),
         ("        audio_playing = false;\n    }\n    SDL_PutAudioStreamData(audio_stream, samples, frames * 4);\n",
          """        audio_playing = false;
        audio_fade_in = AUDIO_FADE;
    }
    if (audio_fade_in > 0) {
        if (mixed.empty()) mixed.assign(samples, samples + frames * 2), samples = mixed.data();
        for (int i = 0; i < frames && audio_fade_in > 0; i++, audio_fade_in--)
            for (int c = 0; c < 2; c++) mixed[i * 2 + c] = int16_t(mixed[i * 2 + c] * (AUDIO_FADE - audio_fade_in) / AUDIO_FADE);
    }
    audio_recent.insert(audio_recent.end(), samples, samples + frames * 2);
    if (audio_recent.size() > size_t(AUDIO_RATE / 5 * 2)) audio_recent.erase(audio_recent.begin(), audio_recent.end() - AUDIO_RATE / 5 * 2);
    wav_dump.write(samples, frames);
    SDL_PutAudioStreamData(audio_stream, samples, frames * 4);
"""),
         ("    if (!audio_playing && queued + frames * 4 >= start_queued_bytes) {", "    if (!audio_playing && !audio_held && queued + frames * 4 >= start_queued_bytes) {"),
         ("""void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height) {
""", """void present_gpu(int screen, SDL_GPUTexture *texture, int width, int height) {
    static const bool log_slow = std::getenv("HOME_AUDIO_LOG") != nullptr;
    static uint64_t last_picture = 0;
    if (log_slow && screen == 0) {
        const uint64_t at = SDL_GetTicks();
        static uint64_t first = 0;
        static int count = 0, late = 0, worst = 0;
        const int gap = last_picture ? int(at - last_picture) : 0;
        if (gap > 40) LOG("picture: %d ms after the one before", gap);
        if (!last_picture || gap > 1000) first = at, count = late = worst = 0; // the module goes on
        else {
            count++, late += gap > 25, worst = std::max(worst, gap);
            if (count == 60) {
                LOG("picture: 60 in %d ms (a console: 1003), %d of them late, the worst after %d ms", int(at - first), late, worst);
                first = at, count = late = worst = 0;
            }
        }
        last_picture = at;
    }
"""))
