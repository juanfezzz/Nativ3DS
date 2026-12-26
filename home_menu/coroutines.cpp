// setjmp and longjmp of a recompiled title as coroutines (home_menu/coroutines.py rewrites the calls to
// them). A game that runs its tasks as coroutines longjmps into a jmp_buf whose lr and sp it rewrote
// (a task's entry and its own stack) and later between the tasks and its scheduler. In C the guest's
// longjmp only sets the registers: here each such task runs on a fiber of its own, on the same host
// thread (it is the same guest thread, with the same Ctx), and the jumps are host longjmps to the
// host setjmp taken in the caller's frame when the guest took its own:
//   - a jmp_buf last written by a setjmp on this fiber: longjmp to it
//   - by a setjmp on another fiber (parked in its own longjmp): that fiber goes on, and longjmps there
//   - one whose lr or sp changed since (a new task, or one sent to another function): a new fiber
//     that calls lr with the registers of the jmp_buf
// Only titles get this (it is in their modules alone).
#include <windows.h>

#include <csetjmp>
#include <exception>
#include <memory>
#include <unordered_map>
#include <vector>

#include "interpreter.h"
#include "log.h"
#include "recomp.h"

namespace {

struct Entry;

struct Fiber {
    void *handle = nullptr;
    Ctx *ctx = nullptr;
    uint32_t entry = 0;      // a task's: the function it calls
    Entry *pending = nullptr; // where to go on when it is switched to
};

struct Entry {
    jmp_buf host;
    Fiber *owner = nullptr; // the fiber the setjmp was taken on
    uint32_t lr = 0, sp = 0; // as the guest's setjmp saved them
    bool live = false;
};

struct State {
    Fiber main;
    Fiber *current = nullptr;
    std::unordered_map<uint32_t, Entry> entries; // by the guest jmp_buf's address
    std::vector<std::unique_ptr<Fiber>> fibers;
    std::exception_ptr failure; // thrown on a task's fiber (the module stopping): rethrown on the main one
    ~State() {
        for (auto &f : fibers)
            if (f->handle) DeleteFiber(f->handle);
    }
};

thread_local State state;

void ensure() {
    if (state.current) return;
    state.main.handle = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiber(nullptr);
    state.current = &state.main;
}

// back on this fiber: a jmp_buf to go on from, or the failure of a task (on the main fiber)
void resumed() {
    if (state.current == &state.main && state.failure) {
        std::exception_ptr failure = state.failure;
        state.failure = nullptr;
        std::rethrow_exception(failure);
    }
    if (Entry *e = state.current->pending) {
        state.current->pending = nullptr;
        longjmp(e->host, 1);
    }
}

void switch_to(Fiber *f) {
    state.current = f;
    SwitchToFiber(f->handle);
    resumed();
}

void WINAPI run(void *param) {
    Fiber *f = static_cast<Fiber *>(param);
    try {
        resumed();
        for (;;) { // the function's return goes to lr, which is the function itself
            f->ctx->r[14] = f->entry;
            recomp_call_indirect(f->ctx, f->entry);
            LOG("coroutines: the task at %#x returned: it starts again", f->entry);
        }
    } catch (...) {
        state.failure = std::current_exception();
    }
    state.current = &state.main;
    SwitchToFiber(state.main.handle); // never comes back
}

} // namespace

extern "C" void recomp_longjmp(Ctx *ctx, RecompFn restore);
extern "C" jmp_buf *recomp_setjmp_buffer(Ctx *ctx);
// calls to them from interpreted code (interpreter.cpp)
static const bool interpreter_told = [] {
    interpreter::hooks.setjmp_buffer = recomp_setjmp_buffer;
    interpreter::hooks.longjmp = recomp_longjmp;
    return true;
}();

extern "C" jmp_buf *recomp_setjmp_buffer(Ctx *ctx) {
    ensure();
    Entry &e = state.entries[ctx->r[0]];
    e.owner = state.current, e.lr = ctx->r[14], e.sp = ctx->r[13], e.live = true;
    return &e.host;
}

extern "C" void recomp_longjmp(Ctx *ctx, RecompFn restore) {
    ensure();
    const uint32_t buf = ctx->r[0];
    const uint32_t lr = rd32(buf + 16), sp = rd32(buf + 36); // the ARM C library's jmp_buf
    restore(ctx);                                             // the registers, r0 = the value
    auto it = state.entries.find(buf);
    if (it != state.entries.end() && it->second.live && it->second.lr == lr && it->second.sp == sp) {
        Entry &e = it->second;
        if (e.owner == state.current) longjmp(e.host, 1);
        e.owner->pending = &e;
        switch_to(e.owner);
    } else {
        if (it != state.entries.end()) it->second.live = false;
        auto f = std::make_unique<Fiber>();
        f->ctx = ctx, f->entry = lr;
        f->handle = CreateFiberEx(64 * 1024, 16 * 1024 * 1024, FIBER_FLAG_FLOAT_SWITCH, run, f.get());
        if (!f->handle) {
            LOG("coroutines: no fiber for the task at %#x (error %lu)", lr, GetLastError());
            return;
        }
        Fiber *raw = f.get();
        state.fibers.push_back(std::move(f));
        switch_to(raw);
    }
    LOG("coroutines: back in longjmp(%#x) with nowhere to go", buf); // not expected
}
