"""Make a prepared Clockwork runtime fit to run as a module: the window work split into start, event
and frame (src/frontend_session.h), the host told of every end (src/host.h), and every thread and
resource it holds let go of when it stops, so that the module can be unloaded."""

from pathlib import Path


def once(source, old, new):
    if source.count(old) != 1:
        raise SystemExit(f'module runtime: expected exactly one match, found {source.count(old)}: {old[:80]!r}')
    return source.replace(old, new)


def exits(source):
    """Every end of the process goes through the host."""
    if 'std::_Exit(' not in source:
        raise SystemExit('module runtime: no process exit found')
    return '#include "host.h"\n' + source.replace('std::_Exit(', 'host::end(')


def fatal_log(source):
    source = once(source, '    // _Exit: other host threads may be blocked inside the kernel, so skip static destructors\n'
                          '    std::_Exit(1);', '    host::fail(message);')
    return '#include "host.h"\n' + source


def frontend_header(source):
    start = source.index('[[noreturn]] void run(')
    end = source.index(';', start) + 1
    return source[:start] + source[start:end] + '''

// The same in steps, for a host that has the window: begin() runs up to the first frame, event()
// queues an event, frame() takes them and does one frame: whether it drew anything. stop() drops it.
''' + source[start:end].replace('[[noreturn]] void run(', 'void begin(') + '''
void event(const SDL_Event &e);
bool frame();
void stop();''' + source[end:]


def frontend_event_type(source):
    return once(source, '#include <cstdint>\n', '#include <cstdint>\n\nunion SDL_Event;\n')


def frontend(source, loop, arguments='start, cli_dump'):
    """`loop`: the text that opens the window's endless loop, up to its event loop."""
    head = 'void run(void (*start)(const char *dump), const char *cli_dump'
    at = source.index(head)
    parameters = source[at + len('void run'):source.index(' {', at)]
    source = once(source, head, 'Session window_work(void (*start)(const char *dump), const char *cli_dump')
    source = once(source, loop, loop.replace('for (;;) {\n', '''bool drawn = false;
    for (;;) {
        co_yield std::exchange(drawn, false);
''', 1).replace('SDL_PollEvent(&e)', 'next_event(&e)'))
    end = source.rindex('} // namespace frontend')
    plain = parameters.replace('bool, bool', 'bool a, bool b')
    return '#include "frontend_session.h"\n' + source[:end] + f'''
namespace {{
Session session;
}}

void begin{plain} {{
    session = window_work({arguments});
    session.result();
}}

void event(const SDL_Event &e) {{ queued_events.push_back(e); }}

bool frame() {{
    session.resume();
    return session.result();
}}

void stop() {{
    session = Session();
    queued_events.clear();
}}

void run{plain} {{
    begin({arguments});
    for (;;) {{
        SDL_Event e;
        while (SDL_PollEvent(&e)) event(e);
        frame();
    }}
}}

''' + source[end:]


class Files:
    """Text changes to a runtime's sources, each to text found exactly once."""

    def __init__(self, src):
        self.src = Path(src)

    def read(self, name):
        return (self.src / name).read_text(encoding="utf-8")

    def __call__(self, name, *changes):
        text = self.read(name)
        for old, new in changes:
            text = once(text, old, new)
        (self.src / name).write_text(text, encoding="utf-8")


def stoppable(edit):
    """A module's threads can be ended and joined, and all it holds let go of, before it is unloaded.
    `edit`: Files (or the HOME Menu's editor)."""
    source = edit.read("kernel/kernel.cpp")
    at = source.index("void timer_loop() {\n")
    loop = source.index("    for (;;) {\n", at)
    source = (source[:at] + "void timer_work() {\n" + source[at + len("void timer_loop() {\n"):loop] +
              "    while (!stopping) {\n" + source[loop + len("    for (;;) {\n"):])
    (edit.src / "kernel/kernel.cpp").write_text(source, encoding="utf-8")
    edit("kernel/kernel.cpp",
         ("    t->cv.wait(lk, [t] { return k().current == t; });\n",
          "    t->cv.wait(lk, [t] { return stopping || k().current == t; });\n    if (stopping) throw host::Ended{};\n"),
         ("namespace {\nstruct Process : Object {", "namespace {\nbool stopping = false; // with the kernel's lock\n\nstruct Process : Object {"),
         ("void thread_main(std::shared_ptr<Thread> t) {\n",
          """void timer_loop() {
    try {
        timer_work();
    } catch (const host::Ended &) {
    }
}

void thread_work(std::shared_ptr<Thread> t) {
"""),
         ("    lk.lock();\n    exit_current_thread(lk);\n}\n} // namespace\n",
          """    lk.lock();
    exit_current_thread(lk);
}

void thread_main(std::shared_ptr<Thread> t) {
    try {
        thread_work(t);
    } catch (const host::Ended &) {
    }
}
} // namespace

void check_stopping() {
    if (stopping) throw host::Ended{};
}

void stop() {
    std::vector<std::shared_ptr<Thread>> threads;
    {
        std::lock_guard lk(k().lock);
        stopping = true;
        threads = k().threads;
        for (auto &t : threads) t->cv.notify_all();
        k().timer_cv.notify_all();
    }
    if (k().timer_thread.joinable()) k().timer_thread.join();
    for (auto &t : threads)
        if (t->host.joinable()) t->host.join();
    k().timers.clear();
    k().handles.clear();
    k().threads.clear();
}
"""),
         ("        t->host.detach();\n", ""),
         ("    k().timer_thread.detach();\n", ""),
         ("    for (;;) cur->cv.wait(lk);\n",
          "    for (;;) {\n        check_stopping();\n        cur->cv.wait(lk);\n    }\n"),
         ('#include "log.h"\n', '#include "host.h"\n#include "log.h"\n'))
    edit("kernel/kernel.h",
         ("uint64_t ticks();\n", """uint64_t ticks();
// ends every guest thread (at its next SVC) and the timers; the game's main thread is the frontend's
void stop();
// throws host::Ended while stopping (with the kernel's lock)
void check_stopping();
"""))
    edit("kernel/svc.cpp",
         ("    std::unique_lock lk(kernel::k().lock);\n    if (auto *t = kernel::current_thread()) {",
          "    std::unique_lock lk(kernel::k().lock);\n    kernel::check_stopping();\n"
          "    if (auto *t = kernel::current_thread()) {"))
    edit("frontend/sdl.cpp",
         ("    game_start(game_path.c_str());\n    return 0;",
          """    try {
        game_start(game_path.c_str());
    } catch (const host::Ended &) {
    }
    return 0;"""),
         ("int SDLCALL game_thread(void *) {", "SDL_Thread *game = nullptr;\nint SDLCALL game_thread(void *) {"),
         ("    if (!SDL_CreateThreadWithProperties(props)) fatal(",
          "    if (!(game = SDL_CreateThreadWithProperties(props))) fatal("),
         ("void play_audio(", """void join_game() { SDL_WaitThread(game, nullptr); }

void pause_audio(bool paused) {
    if (!audio_stream) return;
    if (paused) SDL_PauseAudioStreamDevice(audio_stream);
    else SDL_ResumeAudioStreamDevice(audio_stream);
}

void play_audio("""))
    edit("frontend/frontend.h",
         ("// queues `frames` stereo", "void pause_audio(bool paused);\n// waits for the game's main thread (kernel::stop)\n"
          "void join_game();\n\n// queues `frames` stereo"))
    # the worker pools
    workers = (
         ("                wake.wait(lk, [&] { return generation != seen; });\n",
          "                wake.wait(lk, [&] { return stopping || generation != seen; });\n                if (stopping) return;\n"),
         ("private:\n    int lanes = 1, pending = 0;",
          """    ~Workers() {
        for (auto &t : threads)
            if (t.joinable()) t.detach();
    }

    void stop() {
        {
            std::lock_guard lk(lock);
            stopping = true;
        }
        wake.notify_all();
        for (auto &t : threads) t.join();
        threads.clear();
    }

private:
    std::vector<std::thread> threads;
    bool stopping = false;
    int lanes = 1, pending = 0;"""),
    )
    edit("video/pica.cpp",
         ("std::thread([this, i] { loop(i); }).detach();", "threads.emplace_back([this, i] { loop(i); });"),
         *workers,
         ("Workers &workers() {\n    static Workers w;\n    return w;\n}\n",
          "Workers *started_workers = nullptr;\nWorkers &workers() {\n    static Workers w;\n    started_workers = &w;\n    return w;\n}\n"),
         ("namespace {\n\nvoid count_draw(bool is_3d);", "void stop_raster();\n\nnamespace {\n\nvoid count_draw(bool is_3d);"))
    source = edit.read("video/pica.cpp")
    at = source.rindex("} // namespace pica")
    (edit.src / "video/pica.cpp").write_text(source[:at] + """void stop_workers() {
    if (started_workers) started_workers->stop();
    stop_raster();
}

""" + source[at:], encoding="utf-8")
    edit("video/pica.h", ("SceneInfo scene_info();\n", "SceneInfo scene_info();\nvoid stop_workers(); // for good\n"))
    edit("video/raster.cpp",
         ("        for (auto &w : workers) w.detach();\n", ""),
         ("                wake.wait(lk, [&] { return generation != seen; });\n",
          "                wake.wait(lk, [&] { return stopping || generation != seen; });\n                if (stopping) return;\n"),
         ("    int lanes = 1;\n\n    Pool() {", "    int lanes = 1;\n    bool stopping = false;\n\n"
          "    ~Pool() {\n        for (auto &w : workers)\n            if (w.joinable()) w.detach();\n    }\n\n    Pool() {"),
         ("Pool &pool() {\n    static Pool p;\n    return p;\n}\n",
          "Pool *started_pool = nullptr;\nPool &pool() {\n    static Pool p;\n    started_pool = &p;\n    return p;\n}\n"))
    source = edit.read("video/raster.cpp")
    at = source.rindex("} // namespace pica")
    (edit.src / "video/raster.cpp").write_text(source[:at] + """void stop_raster() {
    if (!started_pool) return;
    {
        std::lock_guard lk(started_pool->lock);
        started_pool->stopping = true;
    }
    started_pool->wake.notify_all();
    for (auto &w : started_pool->workers) w.join();
    started_pool->workers.clear();
}

""" + source[at:], encoding="utf-8")
    # memory, the log's and the lock that marks this console as in use
    edit("memory.cpp", ("void commit(uint32_t addr, uint32_t size) {", """void release() {
#ifdef _WIN32
    if (recomp_mem) VirtualFree(recomp_mem, 0, MEM_RELEASE);
#else
    if (recomp_mem) munmap(recomp_mem, SPACE);
#endif
    recomp_mem = nullptr;
    committed.reset();
}

void commit(uint32_t addr, uint32_t size) {"""))
    edit("memory.h", ("void init();\n", "void init();\nvoid release();\n"))
    edit("log.cpp", ("void init() {\n", "void stop() {\n    recent = false;\n    delete[] lines;\n    lines = nullptr;\n}\n\nvoid init() {\n"))
    edit("log.h", ("void init();", "void init();\nvoid stop();"))
    edit("platform.cpp",
         ("            if (h != INVALID_HANDLE_VALUE) return n; // kept open until the process ends\n",
          "            if (h != INVALID_HANDLE_VALUE) {\n                held_lock = h; // until release_instance\n"
          "                return n;\n            }\n"),
         ("int instance_slot() {\n", """#if defined(_WIN32)
namespace {
HANDLE held_lock = INVALID_HANDLE_VALUE;
}

void release_instance() {
    if (held_lock != INVALID_HANDLE_VALUE) CloseHandle(held_lock);
    held_lock = INVALID_HANDLE_VALUE;
}
#endif

int instance_slot() {
"""))
    edit("platform.h", ("int instance_slot();", "int instance_slot();\nvoid release_instance();"))
