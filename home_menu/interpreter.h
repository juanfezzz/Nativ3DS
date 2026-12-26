#pragma once
// The interpreter for code that wasn't recompiled (interpreter.cpp).
#include "recomp.h"

#include <atomic>
#include <csetjmp>

namespace interpreter {

// what it needs of the runtime (kernel.cpp: interpreted_code in prepare_runtime.py; the test has its own)
struct Hooks {
    RecompFn (*lookup)(uint32_t addr) = nullptr; // the recompiled function there, or null
    bool (*code_at)(uint32_t addr) = nullptr;    // the program can execute it (its text or a loaded module)
    std::atomic<uint32_t> *generation = nullptr; // changes when what `lookup` answers may have changed
    uint32_t (*io_read)(uint32_t address) = nullptr; // the console's registers, for a plugin (plugins.cpp)
    void (*io_write)(uint32_t address, uint32_t value) = nullptr;
    uint32_t (*thread_id)() = nullptr;
    void (*screen_access)(uint32_t address) = nullptr; // memory marked with watch_screen
    uint32_t text_from = 0, text_size = 0; // the program's code: told when interpreted code writes there
    void (*text_written)(uint32_t address, uint32_t bytes) = nullptr;
    uint32_t (*linear_base)() = [] { return 0x14000000u; }; // where the program's linear memory is
    // coroutines.cpp, in the programs that have it
    jmp_buf *(*setjmp_buffer)(Ctx *ctx) = nullptr;
    void (*longjmp)(Ctx *ctx, RecompFn restore) = nullptr;
};
extern Hooks hooks;

// the function at `target` (bit 0: Thumb), until it returns
// Interpreted code sees at `from` the memory at `to`: a plugin maps again what the game has elsewhere
void add_alias(uint32_t from, uint32_t size, uint32_t to);

// `screen_access` is told of interpreted code's reads and writes in these MiB, before they happen
void watch_screen(uint32_t from, uint32_t size);

// `text_written` is told of what is written there
void watch_text(uint32_t from, uint32_t size);

void run(Ctx *ctx, uint32_t target);
void run_one(Ctx *ctx, uint32_t word);

} // namespace interpreter
