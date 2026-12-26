// An interpreter for the code the recompiler didn't find: ARMv6K (ARM and Thumb) with VFPv2, the
// console's ARM11. A program that jumps to a function only reached through a pointer the recompiler
// didn't take for one, or that loads a CRO module this title's DLL doesn't have yet, goes on instead of
// ending: recomp_call_indirect (prepare_runtime.py: interpreted_code) comes here when a target has no
// recompiled function. module.cpp still learns the address, and the next build has it recompiled.
//
// It keeps the recompiled code's conventions, so the two call each other freely:
//   - a guest call is a host call: `bl` runs the recompiled function, or this again, and goes on after it
//   - a return (bx lr, pop {.., pc}) returns from here, whatever the address popped
//   - a jump to a recompiled function is a tail call; to anything else, execution goes on there
//   - the guest's C++ exceptions reach a landing pad here through RecompGuestJump (exceptions.py)
// Semantics follow the recompiler's (arm.rs, thumb.rs, emit.rs): checked against it instruction by
// instruction with its own differential test (home_menu/test_interpreter.py).
#include "interpreter.h"

#include "log.h"
#include <utility>
#include <vector>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <iterator>
#include <cmath>
#include <csetjmp>

#pragma STDC FP_CONTRACT OFF

// exceptions.py's: the same type by name, so either side catches the other's
struct RecompGuestJump {
    uint32_t pc, sp;
};

namespace interpreter {

Hooks hooks;

namespace {

constexpr uint32_t bits(uint32_t w, int hi, int lo) { return (w >> lo) & ((1u << (hi - lo + 1)) - 1); }
constexpr bool bit(uint32_t w, int n) { return (w >> n) & 1; }
constexpr uint32_t sext(uint32_t v, int width) { return uint32_t(int32_t(v << (32 - width)) >> (32 - width)); }
constexpr uint32_t ror(uint32_t v, uint32_t n) { return n &= 31, n ? v >> n | v << (32 - n) : v; }

// armcc's __ARM_common_switch8 starts so: called with bl, it reads the table after the call and jumps
// into its caller instead of returning
constexpr uint32_t SWITCH8 = 0xE55EC001; // ldrb r12, [lr, #-1]
// the ARM C library's setjmp and longjmp (coroutines.py)
constexpr uint32_t SETJMP[3] = {0xE8A04F00, 0xE8A000F0, 0xE480D004}, LONGJMP[3] = {0xE280802C, 0xE1A04001, 0xECB88B06};

bool starts_with(uint32_t at, const uint32_t (&words)[3]) {
    if (at & 3 || !hooks.code_at(at) || !hooks.code_at(at + 8)) return false;
    return rd32(at) == words[0] && rd32(at + 4) == words[1] && rd32(at + 8) == words[2];
}

bool condition(const Ctx *c, uint32_t cond) {
    bool r;
    switch (cond >> 1) {
    case 0: r = c->z; break;
    case 1: r = c->c; break;
    case 2: r = c->n; break;
    case 3: r = c->v; break;
    case 4: r = c->c && !c->z; break;
    case 5: r = c->n == c->v; break;
    case 6: r = !c->z && c->n == c->v; break;
    default: return true;
    }
    return r != bool(cond & 1);
}

// What is at an address, remembered: every branch and call asks, and the lookup is a binary search
// among tens of thousands of functions. Forgotten when a CRO module comes or goes (hooks.generation).
struct Place {
    uint32_t at = 1, generation = 0;
    RecompFn fn = nullptr;
    bool code = false, switch8 = false, set_jump = false, long_jump = false;
    bool told = false; // called before through recomp_call_indirect, which reports what isn't recompiled
};

Place &place(uint32_t at) {
    static thread_local Place known[4096];
    Place &p = known[(at >> 1) & 4095];
    const uint32_t generation = hooks.generation ? hooks.generation->load(std::memory_order_acquire) : 0;
    if (p.at != at || p.generation != generation) {
        p = Place{at, generation, hooks.lookup(at), hooks.code_at(at)};
        p.switch8 = p.code && !(at & 3) && rd32(at) == SWITCH8;
        p.set_jump = hooks.setjmp_buffer && starts_with(at, SETJMP);
        p.long_jump = hooks.longjmp && starts_with(at, LONGJMP);
    }
    return p;
}

// the second views of memory (add_alias), and the MiB that have one
struct View { uint32_t from, size, to; };
View views[64];
std::atomic<int> view_count{0};
bool aliased[4096], screens[4096];
} // namespace
} // namespace interpreter
// the MiB that are seen in another way: these, the game's code (writes) and the physical addresses with bit 31
extern "C" uint8_t recomp_views[4096];
uint8_t recomp_views[4096];
namespace interpreter {
namespace {
const bool physical_views = [] { return std::fill(recomp_views + 0x800, recomp_views + 0xE00, 1), true; }();

uint32_t second_view(uint32_t a) {
    for (int i = view_count.load(std::memory_order_acquire); i-- > 0;)
        if (a - views[i].from < views[i].size) return a - views[i].from + views[i].to;
    return a;
}

// HOME_INTERPRET_TRACE=<address>,<address>...: the registers each time interpreted code is there (12 of each)
std::vector<std::pair<uint32_t, int>> traced = [] {
    std::vector<std::pair<uint32_t, int>> v;
    if (const char *s = std::getenv("HOME_INTERPRET_TRACE"))
        for (char *end; *s; s = *end ? end + 1 : end) {
            v.emplace_back(uint32_t(std::strtoul(s, &end, 16)), 12);
            if (end == s) break;
        }
    return v;
}();
const bool sampling = std::getenv("HOME_INTERPRET_SAMPLES") != nullptr; // where it is, every 4 million instructions
const bool tracing = !traced.empty() || sampling;

void trace(uint32_t pc, const Ctx *c) {
    static thread_local uint32_t steps = 0;
    if (sampling && !(++steps & 0x3FFFFF)) LOG("sample (thread %u): %08x lr %08x", hooks.thread_id ? hooks.thread_id() : 0, pc, c->r[14]);
    for (auto &[at, left] : traced)
        if (at == pc && left > 0) {
            left--;
            LOG("trace %08x (thread %u): r0 %08x r1 %08x r2 %08x r3 %08x r4 %08x r5 %08x r6 %08x r7 %08x sp %08x lr %08x", pc, hooks.thread_id ? hooks.thread_id() : 0, c->r[0], c->r[1], c->r[2],
                c->r[3], c->r[4], c->r[5], c->r[6], c->r[7], c->r[13], c->r[14]);
        }
}


struct Machine {
    Ctx *c;
    uint32_t pc;    // of the instruction being executed
    uint32_t next;  // of the following one
    bool thumb;
    const uint32_t ret, entry_sp;
    bool done = false; // the function returned

    uint32_t reg(int n) const { return n == 15 ? pc + (thumb ? 4 : 8) : c->r[n]; }

    [[noreturn]] void undefined(uint32_t w) {
        recomp_unhandled(c, pc, thumb ? "an instruction the interpreter doesn't know (Thumb)"
                                      : "an instruction the interpreter doesn't know (ARM)");
        (void)w;
        throw w; // recomp_unhandled doesn't return
    }

    // ---- control flow ----

    void go(uint32_t target, bool to_thumb) {
        if (target <= pc && recomp_stop_flag) recomp_trace_enter(c, target); // a loop: preemption, stopping
        next = target, thumb = to_thumb;
    }

    // the target with its Thumb bit: a function called, after which execution goes on at `next`
    void call(uint32_t target) {
        const uint32_t at = target & ~1u;
        if (recomp_stop_flag) recomp_trace_enter(c, at);
        Place &p = place(at);
        if (!(target & 1) && p.switch8) { // it jumps back into this function
            go(at, false);
            return;
        }
        if (p.set_jump) {
            jmp_buf *host = hooks.setjmp_buffer(c);
            if (p.fn) p.fn(c);
            else run(c, target);
            returned_twice(host);
            return;
        }
        if (p.long_jump && p.fn) {
            hooks.longjmp(c, p.fn);
            return;
        }
        const uint32_t sp = c->r[13];
        try {
            if (p.fn) p.fn(c);
            else if (p.code && p.told) run(c, target);
            else p.told = true, recomp_call_indirect(c, target);
        } catch (const RecompGuestJump &j) {
            // a landing pad of this function: its frame is the one execution was in at the call
            if (j.sp < sp || j.sp >= entry_sp || hooks.lookup(j.pc)) throw;
            next = j.pc & ~1u; // the pads of a function have its instruction set
        }
    }
    // kept out of call(): the frame of a host setjmp is the interpreter's own (step's caller)
    jmp_buf *pending_setjmp = nullptr;
    void returned_twice(jmp_buf *host) { pending_setjmp = host; }

    // bx, ldr pc, mov pc, an indirect jump: `returns` when the instruction is one a return is made with
    void jump(uint32_t target, bool returns) {
        const uint32_t at = target & ~1u;
        if (at == (ret & ~1u) || (returns && c->r[13] >= entry_sp)) {
            done = true;
            return;
        }
        // mov lr, pc before it: a call through a pointer
        if ((c->r[14] & ~1u) == next && !returns) {
            call(target);
            return;
        }
        const Place &p = place(at);
        if (!p.fn && !p.code) {
            if (c->r[13] > entry_sp) done = true; // a return address popped into another register
            else recomp_call_indirect(c, target), done = true;
            return;
        }
        if (p.fn) {
            p.fn(c);
            done = true;
            return;
        }
        go(at, target & 1);
    }

    void branch(uint32_t target) { // b: in this function, or a tail call
        if (RecompFn fn = place(target).fn) {
            fn(c);
            done = true;
        } else {
            go(target, thumb);
        }
    }

    // ---- data processing ----

    void nz(uint32_t r) { c->n = r >> 31, c->z = r == 0; }

    void write(int rd, uint32_t v, bool returns = false) {
        if (rd == 15) jump(v & ~1u, returns); // ARMv6: writes of PC by data processing don't interwork
        else c->r[rd] = v;
    }

    // op as in ARM's encoding; the shifter's carry in `sc`
    void data(uint32_t op, bool s, int rd, uint32_t a, uint32_t b, uint32_t sc, bool returns = false) {
        uint32_t r, cf = c->c, vf = c->v;
        switch (op) {
        case 0: case 8: r = a & b, cf = sc; break;
        case 1: case 9: r = a ^ b, cf = sc; break;
        case 2: case 10: r = add_cv(a, ~b, 1, &cf, &vf); break;
        case 3: r = add_cv(b, ~a, 1, &cf, &vf); break;
        case 4: case 11: r = add_cv(a, b, 0, &cf, &vf); break;
        case 5: r = add_cv(a, b, c->c, &cf, &vf); break;
        case 6: r = add_cv(a, ~b, c->c, &cf, &vf); break;
        case 7: r = add_cv(b, ~a, c->c, &cf, &vf); break;
        case 12: r = a | b, cf = sc; break;
        case 13: r = b, cf = sc; break;
        case 14: r = a & ~b, cf = sc; break;
        default: r = ~b, cf = sc; break;
        }
        if (s && (rd != 15 || (op & 12) == 8)) nz(r), c->c = cf, c->v = vf;
        if ((op & 12) != 8) write(rd, r, returns);
    }

    // a register shifted by an immediate (bits 11-4 of an ARM instruction)
    uint32_t shift_imm(uint32_t v, uint32_t kind, uint32_t n, uint32_t *carry) const {
        switch (kind) {
        case 0: return lsl_rc(v, n, carry);
        case 1: return lsr_rc(v, n ? n : 32, carry);
        case 2: return asr_rc(v, n ? n : 32, carry);
        default:
            if (n) return ror_rc(v, n, carry);
            const uint32_t in = c->c; // rrx
            *carry = v & 1;
            return in << 31 | v >> 1;
        }
    }
    uint32_t shift_reg(uint32_t v, uint32_t kind, uint32_t n, uint32_t *carry) const {
        switch (kind) {
        case 0: return lsl_rc(v, n, carry);
        case 1: return lsr_rc(v, n, carry);
        case 2: return asr_rc(v, n, carry);
        default: return ror_rc(v, n, carry);
        }
    }

    // ---- memory ----

    enum Size { WORD, BYTE, HALF, SBYTE, SHALF };
    // Physical addresses with bit 31 set: Luma3DS gives every process a view of all the memory there,
    // and plugins (plugins.cpp: `physical`) write through it. VRAM, linear memory, and the rest
    static uint32_t alias(uint32_t a) {
        if (!recomp_views[a >> 20]) [[likely]] return a;
        if (aliased[a >> 20]) [[unlikely]] return second_view(a);
        if (a >= 0x80000000 && a < 0xE0000000) [[unlikely]] {
            if (a < 0x90200000) a -= 0x80000000;
            else if (a < 0x98000000) return a; // the registers
            else if (a < 0x98600000) a = a - 0x98000000 + 0x1F000000;
            else if (a >= 0x9F000000 && a < 0x9F400000) a = a - 0x9F000000 + 0x05000000; // a New 3DS's extra memory (plugins.cpp)
            else if (a >= 0xA0000000 && a < 0xB0000000) a = a - 0xA0000000 + hooks.linear_base();
        }
        if (screens[a >> 20]) [[unlikely]] hooks.screen_access(a);
        return a;
    }
    static bool is_io(uint32_t a) { return a >= 0x90000000 && a < 0x98000000 && hooks.io_read; }
    static uint32_t load(uint32_t a, Size s) {
        a = alias(a);
        if (is_io(a)) [[unlikely]] return hooks.io_read(a & ~3u) >> 8 * (a & 3) & (s == WORD ? ~0u : s == BYTE ? 0xFF : 0xFFFF);
        switch (s) {
        case WORD: return rd32(a);
        case BYTE: return rd8(a);
        case HALF: return rd16(a);
        case SBYTE: return rds8(a);
        default: return rds16(a);
        }
    }
    static void store(uint32_t a, Size s, uint32_t v) {
        a = alias(a);
        if (is_io(a)) [[unlikely]] return hooks.io_write(a, v);
        if (s == WORD) wr32(a, v);
        else if (s == BYTE) wr8(a, v);
        else wr16(a, v);
        if (a - hooks.text_from < hooks.text_size) [[unlikely]] hooks.text_written(a, 1);
    }

    void multi(uint32_t w, bool is_load, int rn, uint32_t regs, bool before, bool up, bool writeback) {
        if (!regs) undefined(w);
        const uint32_t base = reg(rn), bytes = 4 * uint32_t(__builtin_popcount(regs));
        uint32_t a = up ? base + (before ? 4 : 0) : base - bytes + (before ? 0 : 4);
        const uint32_t after = up ? base + bytes : base - bytes;
        a = alias(a);
        if (is_load) {
            uint32_t v[16];
            for (int i = 0; i < 16; i++)
                if (regs >> i & 1) v[i] = rd32(a), a += 4;
            if (writeback) c->r[rn] = after;
            for (int i = 0; i < 15; i++)
                if (regs >> i & 1) c->r[i] = v[i];
            if (regs >> 15) jump(v[15], rn == 13);
        } else {
            for (int i = 0; i < 16; i++)
                if (regs >> i & 1) wr32(a, reg(i)), a += 4;
            if (a - bytes - hooks.text_from < hooks.text_size) [[unlikely]] hooks.text_written(a - bytes, bytes);
            if (writeback) c->r[rn] = after;
        }
    }

    // ---- ARM ----

    void arm(uint32_t w) {
        const uint32_t cond = w >> 28;
        if (cond == 15) {
            if (bits(w, 27, 25) == 5) { // blx <label>
                c->r[14] = next;
                call((pc + 8 + (sext(bits(w, 23, 0), 24) << 2) + (uint32_t(bit(w, 24)) << 1)) | 1);
            } else if (w == 0xF57FF01F) {
                recomp_clrex();
            } else if ((w & 0xFFF1FE20) == 0xF1000000) { // cps: interrupts on or off, in a plugin's kernel functions
            } else if (!(bits(w, 27, 26) == 1 && bits(w, 22, 20) == 5 && bits(w, 15, 12) == 15)) { // pld
                undefined(w);
            }
            return;
        }
        if (cond != 14 && !condition(c, cond)) return;
        switch (bits(w, 27, 25)) {
        case 0: arm_000(w); break;
        case 1: arm_001(w); break;
        case 2: word_byte(w, bits(w, 11, 0)); break;
        case 3:
            if (bit(w, 4)) {
                media(w);
            } else {
                uint32_t carry;
                word_byte(w, shift_imm(reg(bits(w, 3, 0)), bits(w, 6, 5), bits(w, 11, 7), &carry));
            }
            break;
        case 4: multi(w, bit(w, 20), bits(w, 19, 16), bits(w, 15, 0), bit(w, 24), bit(w, 23), bit(w, 21)); break;
        case 5: {
            const uint32_t target = pc + 8 + (sext(bits(w, 23, 0), 24) << 2);
            if (bit(w, 24)) c->r[14] = next, call(target);
            else branch(target);
            break;
        }
        case 6: vfp_memory(w); break;
        default:
            if (bit(w, 24)) recomp_svc(c, bits(w, 23, 0), pc);
            else coprocessor(w);
        }
    }

    void arm_000(uint32_t w) {
        const uint32_t op = bits(w, 24, 21);
        const bool s = bit(w, 20);
        if (bit(w, 7) && bit(w, 4)) {
            if (bits(w, 6, 5) == 0) multiply(w);
            else extra_memory(w);
            return;
        }
        if ((op & 12) == 8 && !s) {
            misc(w);
            return;
        }
        uint32_t carry = c->c;
        const uint32_t kind = bits(w, 6, 5), rm = bits(w, 3, 0);
        // by a register: PC reads as +12 in an operand (nothing real does), as the recompiler's +8
        const uint32_t b = bit(w, 4) ? shift_reg(reg(rm), kind, reg(bits(w, 11, 8)) & 0xFF, &carry)
                                     : shift_imm(reg(rm), kind, bits(w, 11, 7), &carry);
        const bool returns = op == 13 && rm == 14 && bits(w, 11, 4) == 0; // mov pc, lr
        data(op, s, bits(w, 15, 12), reg(bits(w, 19, 16)), b, carry, returns);
    }

    void arm_001(uint32_t w) {
        const uint32_t op = bits(w, 24, 21), rot = bits(w, 11, 8) * 2, v = ror(bits(w, 7, 0), rot);
        if ((op & 12) == 8 && !bit(w, 20)) {
            if (!bit(w, 21)) undefined(w);
            if (bits(w, 19, 16) == 0 && !bit(w, 22)) return; // nop, yield, wfe, wfi, sev
            if (bit(w, 22)) undefined(w);
            status(v, bits(w, 19, 16));
            return;
        }
        data(op, bit(w, 20), bits(w, 15, 12), reg(bits(w, 19, 16)), v, rot ? v >> 31 : c->c);
    }

    void status(uint32_t psr, uint32_t mask) {
        if (mask & 8)
            c->n = psr >> 31, c->z = psr >> 30 & 1, c->c = psr >> 29 & 1, c->v = psr >> 28 & 1, c->q = psr >> 27 & 1;
        if (mask & 4) c->ge = psr >> 16 & 15;
    }

    void misc(uint32_t w) {
        const uint32_t op = bits(w, 22, 21);
        const int rd = bits(w, 15, 12), rm = bits(w, 3, 0);
        switch (bits(w, 7, 4)) {
        case 0:
            if (op & 2) undefined(w); // spsr
            if (op & 1) status(reg(rm), bits(w, 19, 16));
            else c->r[rd] = c->n << 31 | c->z << 30 | c->c << 29 | c->v << 28 | c->q << 27 | c->ge << 16 | 0x10;
            return;
        case 1:
            if (op == 1) jump(reg(rm), rm == 14);
            else if (op == 3) c->r[rd] = clz32(reg(rm));
            else undefined(w);
            return;
        case 3: {
            if (op != 1) undefined(w);
            const uint32_t target = reg(rm);
            c->r[14] = next;
            call(target);
            return;
        }
        case 5: {
            const int64_t m = int32_t(reg(rm));
            int64_t n = int32_t(reg(bits(w, 19, 16)));
            if (op & 2) n = int32_t(sat_s32(2 * n, &c->q));
            c->r[rd] = sat_s32(op & 1 ? m - n : m + n, &c->q);
            return;
        }
        default: break;
        }
        if ((bits(w, 7, 4) & 9) != 8) undefined(w);
        // signed halfword multiplies
        const auto half = [](uint32_t v, bool top) { return int32_t(int16_t(top ? v >> 16 : v)); };
        const int d = bits(w, 19, 16), ra = rd;
        const uint32_t m = reg(rm), rs = reg(bits(w, 11, 8));
        const bool x = bit(w, 5), y = bit(w, 6);
        const auto accumulate = [&](int32_t p) {
            const int64_t sum = int64_t(p) + int32_t(reg(ra));
            if (sum != int32_t(sum)) c->q = 1;
            c->r[d] = uint32_t(sum);
        };
        switch (op) {
        case 0: accumulate(half(m, x) * half(rs, y)); break;
        case 1: {
            const int32_t p = int32_t((int64_t(int32_t(m)) * half(rs, y)) >> 16);
            if (x) c->r[d] = uint32_t(p);
            else accumulate(p);
            break;
        }
        case 2: {
            const uint64_t sum = (uint64_t(reg(d)) << 32 | reg(ra)) + uint64_t(int64_t(half(m, x) * half(rs, y)));
            c->r[ra] = uint32_t(sum), c->r[d] = uint32_t(sum >> 32);
            break;
        }
        default: c->r[d] = uint32_t(half(m, x) * half(rs, y));
        }
    }

    void multiply(uint32_t w) {
        const int hi = bits(w, 19, 16), lo = bits(w, 15, 12);
        const uint32_t s = reg(bits(w, 11, 8)), m = reg(bits(w, 3, 0));
        if (bit(w, 24)) {
            exclusive(w);
            return;
        }
        const uint32_t op = bits(w, 23, 21);
        if (op < 2) {
            const uint32_t r = m * s + (op ? reg(lo) : 0);
            c->r[hi] = r;
            if (bit(w, 20)) nz(r);
            return;
        }
        uint64_t r;
        const uint64_t acc = uint64_t(reg(hi)) << 32 | reg(lo);
        switch (op) {
        case 2: r = uint64_t(m) * s + reg(lo) + reg(hi); break;
        case 4: r = uint64_t(m) * s; break;
        case 5: r = uint64_t(m) * s + acc; break;
        case 6: r = uint64_t(int64_t(int32_t(m)) * int32_t(s)); break;
        case 7: r = uint64_t(int64_t(int32_t(m)) * int32_t(s)) + acc; break;
        default: undefined(w);
        }
        c->r[lo] = uint32_t(r), c->r[hi] = uint32_t(r >> 32);
        if (op != 2 && bit(w, 20)) c->n = uint32_t(r >> 63), c->z = r == 0;
    }

    void exclusive(uint32_t w) {
        const uint32_t a = alias(reg(bits(w, 19, 16)));
        const int rd = bits(w, 15, 12), rm = bits(w, 3, 0);
        if (!bit(w, 23)) { // swp, swpb
            const uint32_t v = reg(rm);
            if (bit(w, 22)) c->r[rd] = __atomic_exchange_n(recomp_mem + a, uint8_t(v), __ATOMIC_SEQ_CST);
            else c->r[rd] = __atomic_exchange_n(reinterpret_cast<uint32_t *>(recomp_mem + a), v, __ATOMIC_SEQ_CST);
            return;
        }
        const uint32_t size = bits(w, 22, 21);
        if (bit(w, 20)) {
            switch (size) {
            case 0: c->r[rd] = recomp_ldrex32(a); break;
            case 1: {
                const uint64_t v = recomp_ldrex64(a);
                c->r[rd] = uint32_t(v), c->r[rd + 1] = uint32_t(v >> 32);
                break;
            }
            case 2: c->r[rd] = recomp_ldrex8(a); break;
            default: c->r[rd] = recomp_ldrex16(a);
            }
        } else {
            switch (size) {
            case 0: c->r[rd] = recomp_strex32(a, reg(rm)); break;
            case 1: c->r[rd] = recomp_strex64(a, uint64_t(reg(rm + 1)) << 32 | reg(rm)); break;
            case 2: c->r[rd] = recomp_strex8(a, reg(rm)); break;
            default: c->r[rd] = recomp_strex16(a, reg(rm));
            }
        }
    }

    void extra_memory(uint32_t w) {
        const uint32_t kind = bits(w, 6, 5), rn = bits(w, 19, 16), base = reg(rn);
        const int rt = bits(w, 15, 12);
        const uint32_t offset = bit(w, 22) ? bits(w, 11, 8) << 4 | bits(w, 3, 0) : reg(bits(w, 3, 0));
        const uint32_t moved = bit(w, 23) ? base + offset : base - offset;
        const bool pre = bit(w, 24), writeback = !pre || bit(w, 21);
        const uint32_t a = pre ? moved : base;
        if (bit(w, 20)) {
            const uint32_t v = load(a, kind == 1 ? HALF : kind == 2 ? SBYTE : SHALF);
            if (writeback) c->r[rn] = moved;
            c->r[rt] = v;
        } else if (kind == 1) {
            store(a, HALF, reg(rt));
            if (writeback) c->r[rn] = moved;
        } else if (kind == 2) { // ldrd
            const uint32_t v0 = load(a, WORD), v1 = load(a + 4, WORD);
            if (rt & 1) undefined(w);
            if (writeback) c->r[rn] = moved;
            c->r[rt] = v0, c->r[rt + 1] = v1;
        } else { // strd
            if (rt & 1) undefined(w);
            store(a, WORD, reg(rt)), store(a + 4, WORD, reg(rt + 1));
            if (writeback) c->r[rn] = moved;
        }
    }

    void word_byte(uint32_t w, uint32_t offset) {
        const uint32_t rn = bits(w, 19, 16), base = reg(rn), moved = bit(w, 23) ? base + offset : base - offset;
        const int rt = bits(w, 15, 12);
        const bool pre = bit(w, 24), writeback = !pre || bit(w, 21);
        const uint32_t a = pre ? moved : base;
        const Size size = bit(w, 22) ? BYTE : WORD;
        if (bit(w, 20)) {
            const uint32_t v = load(a, size);
            if (writeback) c->r[rn] = moved;
            if (rt == 15) jump(v, rn == 13 && !pre && bit(w, 23));
            else c->r[rt] = v;
        } else {
            store(a, size, reg(rt));
            if (writeback) c->r[rn] = moved;
        }
    }

    void media(uint32_t w) {
        const int rn = bits(w, 19, 16), rd = bits(w, 15, 12), rm = bits(w, 3, 0);
        const uint32_t op1 = bits(w, 22, 20), op2 = bits(w, 7, 5);
        switch (bits(w, 24, 23)) {
        case 0: {
            static constexpr int prefix[8] = {-1, 0, 1, 2, -1, 3, 4, 5}, op[8] = {0, 1, 2, 3, 4, -1, -1, 5};
            if (prefix[op1] < 0 || op[op2] < 0) undefined(w);
            c->r[rd] = recomp_parallel(c, prefix[op1], op[op2], reg(rn), reg(rm));
            return;
        }
        case 1: pack_extend(w, op1, op2, rn, rd, rm); return;
        case 2: dual_multiply(w, op1, op2); return;
        default:
            if (op1 || op2) undefined(w);
            // usad8, usada8: rd in 19-16, the accumulator in 15-12, rm in 11-8
            c->r[rn] = recomp_usad8(reg(rm), reg(bits(w, 11, 8))) + (rd != 15 ? reg(rd) : 0);
        }
    }

    void pack_extend(uint32_t w, uint32_t op1, uint32_t op2, int rn, int rd, int rm) {
        const uint32_t m = reg(rm);
        if (!(op2 & 1)) {
            const uint32_t n = bits(w, 11, 7);
            const uint32_t shifted = bit(w, 6) ? uint32_t(int32_t(m) >> (n ? n : 31)) : m << n;
            if (op1 == 0) {
                c->r[rd] = bit(w, 6) ? (reg(rn) & 0xFFFF0000u) | (shifted & 0xFFFF)
                                     : (reg(rn) & 0xFFFF) | (shifted & 0xFFFF0000u);
            } else if ((op1 & 6) == 2) {
                c->r[rd] = ssat(int32_t(shifted), bits(w, 20, 16) + 1, &c->q);
            } else if ((op1 & 6) == 6) {
                c->r[rd] = usat(int32_t(shifted), bits(w, 20, 16), &c->q);
            } else {
                undefined(w);
            }
            return;
        }
        if (op2 == 3) {
            const uint32_t x = ror(m, bits(w, 11, 10) * 8);
            const uint32_t add = rn != 15 ? reg(rn) : 0;
            const auto two = [&](uint32_t lo, uint32_t hi) {
                return ((add + lo) & 0xFFFF) | (((add >> 16) + hi) & 0xFFFF) << 16;
            };
            switch (op1) {
            case 0: c->r[rd] = two(uint32_t(int32_t(int8_t(x))), uint32_t(int32_t(int8_t(x >> 16)))); return;
            case 2: c->r[rd] = add + uint32_t(int32_t(int8_t(x))); return;
            case 3: c->r[rd] = add + uint32_t(int32_t(int16_t(x))); return;
            case 4: c->r[rd] = two(x & 0xFF, x >> 16 & 0xFF); return;
            case 6: c->r[rd] = add + (x & 0xFF); return;
            case 7: c->r[rd] = add + (x & 0xFFFF); return;
            default: undefined(w);
            }
        }
        if (op2 == 5 && op1 == 0) c->r[rd] = sel(c->ge, reg(rn), m);
        else if (op2 == 1 && op1 == 2)
            c->r[rd] = (ssat(int16_t(m), bits(w, 19, 16) + 1, &c->q) & 0xFFFF) |
                       ssat(int32_t(m) >> 16, bits(w, 19, 16) + 1, &c->q) << 16;
        else if (op2 == 1 && op1 == 6)
            c->r[rd] = usat(int16_t(m), bits(w, 19, 16), &c->q) | usat(int32_t(m) >> 16, bits(w, 19, 16), &c->q) << 16;
        else if (op2 == 1 && op1 == 3) c->r[rd] = rev32(m);
        else if (op2 == 5 && op1 == 3) c->r[rd] = (m >> 8 & 0x00FF00FF) | (m & 0x00FF00FF) << 8;
        else if (op2 == 5 && op1 == 7) c->r[rd] = uint32_t(int32_t(int16_t((m >> 8 & 0xFF) | (m & 0xFF) << 8)));
        else undefined(w);
    }

    void dual_multiply(uint32_t w, uint32_t op1, uint32_t op2) {
        const int rd = bits(w, 19, 16), ra = bits(w, 15, 12);
        const uint32_t n = reg(bits(w, 3, 0));
        uint32_t m = reg(bits(w, 11, 8));
        const bool sub = op2 & 2, swap = bit(w, 5);
        if (op1 == 5) { // smmul, smmla, smmls
            int64_t r = int64_t(int32_t(n)) * int32_t(m);
            if (ra != 15 || sub) {
                const int64_t a = int64_t(uint64_t(reg(ra)) << 32);
                r = int64_t(sub ? uint64_t(a) - uint64_t(r) : uint64_t(a) + uint64_t(r));
            }
            if (swap) r = int64_t(uint64_t(r) + 0x80000000u);
            c->r[rd] = uint32_t(uint64_t(r) >> 32);
            return;
        }
        if (swap) m = m >> 16 | m << 16;
        const int64_t p1 = int32_t(int16_t(n)) * int32_t(int16_t(m)), p2 = (int32_t(n) >> 16) * (int32_t(m) >> 16);
        const int64_t p = sub ? p1 - p2 : p1 + p2;
        if (op1 == 0) {
            const int64_t r = p + (ra != 15 ? int64_t(int32_t(reg(ra))) : 0);
            if (r != int32_t(r)) c->q = 1;
            c->r[rd] = uint32_t(r);
        } else if (op1 == 4) {
            const uint64_t r = (uint64_t(reg(rd)) << 32 | reg(ra)) + uint64_t(p);
            c->r[ra] = uint32_t(r), c->r[rd] = uint32_t(r >> 32);
        } else {
            undefined(w);
        }
    }

    // ---- VFP ----

    static int sreg(uint32_t four, bool one) { return int(four << 1 | uint32_t(one)); }

    void vfp_memory(uint32_t w) {
        const uint32_t cp = bits(w, 11, 8);
        if (cp != 10 && cp != 11) undefined(w);
        const bool dbl = cp == 11, p = bit(w, 24), u = bit(w, 23), wb = bit(w, 21), is_load = bit(w, 20);
        const int rn = bits(w, 19, 16);
        if (!p && !u && !wb) { // two core registers
            const int m = dbl ? 2 * int(bits(w, 3, 0)) : sreg(bits(w, 3, 0), bit(w, 5));
            if (!bit(w, 22) || m > 30) undefined(w);
            const int rt = bits(w, 15, 12);
            if (is_load) c->r[rt] = c->s[m], c->r[rn] = c->s[m + 1];
            else c->s[m] = reg(rt), c->s[m + 1] = reg(rn);
            return;
        }
        if (dbl && bit(w, 22)) undefined(w); // d16-d31
        const int first = dbl ? 2 * int(bits(w, 15, 12)) : sreg(bits(w, 15, 12), bit(w, 22));
        const uint32_t imm = bits(w, 7, 0);
        const uint32_t base = rn == 15 ? (pc + (thumb ? 4 : 8)) & ~3u : c->r[rn];
        uint32_t a;
        int words;
        if (p && !wb) {
            a = u ? base + imm * 4 : base - imm * 4, words = dbl ? 2 : 1;
        } else {
            words = int(dbl ? imm & ~1u : imm);
            if (p == u || !words || first + words > 32) undefined(w);
            a = u ? base : base - uint32_t(words) * 4;
            if (wb) c->r[rn] = u ? base + uint32_t(words) * 4 : base - uint32_t(words) * 4;
        }
        for (int i = 0; i < words; i++, a += 4)
            if (is_load) c->s[first + i] = load(a, WORD);
            else store(a, WORD, c->s[first + i]);
    }

    template <class T> T get(int n) const {
        if constexpr (sizeof(T) == 4) return get_f32(c, n);
        else return get_f64(c, n);
    }
    void set(int n, float v) { set_f32(c, n, v); }
    void set(int n, double v) { set_f64(c, n, v); }

    template <class T> void arithmetic(uint32_t w, uint32_t op, int d, int n, int m) {
        const T a = get<T>(n), b = get<T>(m), old = get<T>(d);
        // the product rounds on its own
        const T product = a * b;
        switch (op) {
        case 0: set(d, old + product); break;
        case 1: set(d, old - product); break;
        case 2: set(d, product - old); break;
        case 3: set(d, -old - product); break;
        case 4: set(d, product); break;
        case 5: set(d, -product); break;
        case 6: set(d, a + b); break;
        case 7: set(d, a - b); break;
        case 8: set(d, a / b); break;
        default: undefined(w);
        }
    }

    void coprocessor(uint32_t w) {
        const uint32_t cp = bits(w, 11, 8);
        const int rt = bits(w, 15, 12);
        if (cp != 10 && cp != 11) {
            if (!bit(w, 4)) undefined(w);
            const uint32_t crn = bits(w, 19, 16), crm = bits(w, 3, 0), opc1 = bits(w, 23, 21), opc2 = bits(w, 7, 5);
            if (cp == 15 && opc1 == 0) {
                if (bit(w, 20) && crn == 13 && crm == 0 && opc2 == 3) {
                    c->r[rt] = c->tls;
                    return;
                }
                if (!bit(w, 20) && crn == 7 && ((crm == 10 && (opc2 == 4 || opc2 == 5)) || (crm == 5 && opc2 == 4)))
                    return; // barriers
            }
            recomp_coproc(c, pc, w);
            return;
        }
        const bool dbl = cp == 11;
        if (bit(w, 4)) { // register transfers
            const bool to_core = bit(w, 20);
            const uint32_t op = bits(w, 23, 21);
            if (op == 7 && !dbl) {
                const uint32_t system = bits(w, 19, 16);
                if (!to_core) {
                    if (system == 1) c->fpscr = reg(rt);
                } else if (rt == 15) {
                    const uint32_t f = c->fpscr;
                    c->n = f >> 31, c->z = f >> 30 & 1, c->c = f >> 29 & 1, c->v = f >> 28 & 1;
                } else {
                    c->r[rt] = system == 1 ? c->fpscr : system == 0 ? 0x410120B4u : 0x40000000u;
                }
                return;
            }
            if (op > 1 || (op == 1 && !dbl) || (dbl && bit(w, 7))) undefined(w);
            const int s = dbl ? 2 * int(bits(w, 19, 16)) + int(op) : sreg(bits(w, 19, 16), bit(w, 7));
            if (to_core) c->r[rt] = c->s[s];
            else c->s[s] = reg(rt);
            return;
        }
        const uint32_t vd = bits(w, 15, 12), vn = bits(w, 19, 16), vm = bits(w, 3, 0);
        const auto single = [](uint32_t four, bool one) { return sreg(four, one); };
        const auto both = [&](uint32_t four, bool one) {
            if (dbl && one) undefined(w);
            return dbl ? int(four) : sreg(four, one);
        };
        const uint32_t op = uint32_t(bit(w, 23)) << 3 | uint32_t(bit(w, 21)) << 2 | uint32_t(bit(w, 20)) << 1 | bit(w, 6);
        if (op != 15) {
            const int d = both(vd, bit(w, 22)), n = both(vn, bit(w, 7)), m = both(vm, bit(w, 5));
            if (dbl) arithmetic<double>(w, op, d, n, m);
            else arithmetic<float>(w, op, d, n, m);
            return;
        }
        const bool e = bit(w, 7);
        switch (vn) {
        case 0: case 1: {
            const int d = both(vd, bit(w, 22)), m = both(vm, bit(w, 5));
            if (vn == 1 && e) {
                if (dbl) set(d, std::sqrt(get_f64(c, m)));
                else set(d, sqrtf(get_f32(c, m)));
                return;
            }
            const int top_d = dbl ? 2 * d + 1 : d, top_m = dbl ? 2 * m + 1 : m; // the word with the sign
            const uint32_t v = c->s[top_m];
            if (dbl) c->s[2 * d] = c->s[2 * m];
            c->s[top_d] = vn ? v ^ 0x80000000u : e ? v & 0x7FFFFFFFu : v;
            return;
        }
        case 4: case 5: {
            const int d = both(vd, bit(w, 22)), m = vn == 4 ? both(vm, bit(w, 5)) : 0;
            const double a = dbl ? get_f64(c, d) : double(get_f32(c, d));
            vfp_cmp(c, a, vn == 5 ? 0.0 : dbl ? get_f64(c, m) : double(get_f32(c, m)));
            return;
        }
        case 7:
            if (!e) undefined(w);
            if (dbl) set(single(vd, bit(w, 22)), float(get_f64(c, both(vm, bit(w, 5)))));
            else if (bit(w, 22)) undefined(w);
            else set(int(vd), double(get_f32(c, single(vm, bit(w, 5)))));
            return;
        case 8: {
            const uint32_t v = c->s[single(vm, bit(w, 5))];
            const int d = both(vd, bit(w, 22));
            if (dbl) set(d, e ? double(int32_t(v)) : double(v));
            else set(d, e ? float(int32_t(v)) : float(v));
            return;
        }
        case 12: case 13: {
            const int m = both(vm, bit(w, 5));
            const double v = dbl ? get_f64(c, m) : double(get_f32(c, m));
            c->s[single(vd, bit(w, 22))] = vn == 12 ? vfp_to_u32(v, e) : vfp_to_s32(v, e);
            return;
        }
        default: undefined(w);
        }
    }

    // ---- Thumb ----

    void thumb_step(uint32_t w) {
        const auto r3 = [&](int lo) { return int(bits(w, lo + 2, lo)); };
        uint32_t carry = c->c;
        switch (bits(w, 15, 11)) {
        case 0: case 1: case 2: {
            const uint32_t v = shift_imm(c->r[r3(3)], bits(w, 12, 11), bits(w, 10, 6), &carry);
            data(13, true, r3(0), 0, v, carry);
            return;
        }
        case 3: data(bit(w, 9) ? 2 : 4, true, r3(0), c->r[r3(3)], bit(w, 10) ? bits(w, 8, 6) : c->r[r3(6)], 0); return;
        case 4: data(13, true, r3(8), 0, bits(w, 7, 0), carry); return;
        case 5: data(10, true, r3(8), c->r[r3(8)], bits(w, 7, 0), 0); return;
        case 6: data(4, true, r3(8), c->r[r3(8)], bits(w, 7, 0), 0); return;
        case 7: data(2, true, r3(8), c->r[r3(8)], bits(w, 7, 0), 0); return;
        case 8:
            if (bit(w, 10)) thumb_high(w);
            else thumb_alu(w, r3(0), r3(3));
            return;
        case 9: c->r[r3(8)] = rd32(((pc + 4) & ~3u) + bits(w, 7, 0) * 4); return;
        case 10: case 11: {
            const uint32_t a = c->r[r3(3)] + c->r[r3(6)], op = bits(w, 11, 9);
            static constexpr Size size[8] = {WORD, HALF, BYTE, SBYTE, WORD, HALF, BYTE, SHALF};
            if (op < 3) store(a, size[op], c->r[r3(0)]);
            else c->r[r3(0)] = load(a, size[op]);
            return;
        }
        case 12: case 13: case 14: case 15: {
            const bool byte = bit(w, 12);
            const uint32_t a = c->r[r3(3)] + bits(w, 10, 6) * (byte ? 1 : 4);
            if (bit(w, 11)) c->r[r3(0)] = load(a, byte ? BYTE : WORD);
            else store(a, byte ? BYTE : WORD, c->r[r3(0)]);
            return;
        }
        case 16: wr16(c->r[r3(3)] + bits(w, 10, 6) * 2, c->r[r3(0)]); return;
        case 17: c->r[r3(0)] = load(c->r[r3(3)] + bits(w, 10, 6) * 2, HALF); return;
        case 18: wr32(c->r[13] + bits(w, 7, 0) * 4, c->r[r3(8)]); return;
        case 19: c->r[r3(8)] = rd32(c->r[13] + bits(w, 7, 0) * 4); return;
        case 20: c->r[r3(8)] = ((pc + 4) & ~3u) + bits(w, 7, 0) * 4; return;
        case 21: c->r[r3(8)] = c->r[13] + bits(w, 7, 0) * 4; return;
        case 22: case 23: thumb_misc(w); return;
        case 24: multi(w, false, r3(8), bits(w, 7, 0), false, true, true); return;
        case 25: multi(w, true, r3(8), bits(w, 7, 0), false, true, !(w >> r3(8) & 1)); return;
        case 26: case 27: {
            const uint32_t cond = bits(w, 11, 8);
            if (cond == 15) recomp_svc(c, bits(w, 7, 0), pc);
            else if (cond == 14) undefined(w);
            else if (condition(c, cond)) branch(pc + 4 + (sext(bits(w, 7, 0), 8) << 1));
            return;
        }
        case 28: branch(pc + 4 + (sext(bits(w, 10, 0), 11) << 1)); return;
        case 30: {
            const uint32_t suffix = rd16(pc + 2), kind = bits(suffix, 15, 11);
            if (kind != 31 && kind != 29) undefined(w);
            const uint32_t target = pc + 4 + (sext(bits(w, 10, 0), 11) << 12) + (bits(suffix, 10, 0) << 1);
            next = pc + 4;
            c->r[14] = next | 1;
            // armcc's bl as a far jump (prepare_recomp.py) is still a bl here: what it jumps to returns for
            // this function too, with the return address the bl itself wrote: seen as a call, all the same
            call(kind == 31 ? target | 1 : target & ~3u);
            return;
        }
        default: undefined(w);
        }
    }

    void thumb_alu(uint32_t w, int d, int m) {
        const uint32_t a = c->r[d], b = c->r[m];
        uint32_t carry = c->c;
        const uint32_t op = bits(w, 9, 6);
        switch (op) {
        case 2: case 3: case 4: case 7: {
            const uint32_t v = shift_reg(a, op == 7 ? 3 : op - 2, b & 0xFF, &carry);
            data(13, true, d, 0, v, carry);
            return;
        }
        case 9: data(3, true, d, b, 0, 0); return; // neg
        case 13: c->r[d] = a * b, nz(c->r[d]); return;
        default: break;
        }
        static constexpr uint32_t same[16] = {0, 1, 0, 0, 0, 5, 6, 0, 8, 0, 10, 11, 12, 0, 14, 15};
        data(same[op], true, d, a, b, carry);
    }

    void thumb_high(uint32_t w) {
        const int d = int(bits(w, 2, 0) | uint32_t(bit(w, 7)) << 3), m = bits(w, 6, 3);
        switch (bits(w, 9, 8)) {
        case 0: write_thumb(d, reg(d) + reg(m), false); return;
        case 1: data(10, true, 0, reg(d), reg(m), 0); return;
        case 2: write_thumb(d, reg(m), m == 14); return;
        default: {
            const uint32_t target = m == 15 ? (pc + 4) & ~3u : c->r[m];
            if (bit(w, 7)) c->r[14] = next | 1, call(target);
            else jump(target, m == 14);
        }
        }
    }
    void write_thumb(int d, uint32_t v, bool returns) {
        if (d == 15) jump(v | 1, returns); // stays in Thumb
        else c->r[d] = v;
    }

    void thumb_misc(uint32_t w) {
        const int d = bits(w, 2, 0), m = bits(w, 5, 3);
        switch (bits(w, 11, 8)) {
        case 0: c->r[13] += bit(w, 7) ? 0u - bits(w, 6, 0) * 4 : bits(w, 6, 0) * 4; return;
        case 2:
            switch (bits(w, 7, 6)) {
            case 0: c->r[d] = uint32_t(int32_t(int16_t(c->r[m]))); return;
            case 1: c->r[d] = uint32_t(int32_t(int8_t(c->r[m]))); return;
            case 2: c->r[d] = c->r[m] & 0xFFFF; return;
            default: c->r[d] = c->r[m] & 0xFF; return;
            }
        case 4: case 5: multi(w, false, 13, bits(w, 7, 0) | uint32_t(bit(w, 8)) << 14, true, false, true); return;
        case 12: case 13: multi(w, true, 13, bits(w, 7, 0) | uint32_t(bit(w, 8)) << 15, false, true, true); return;
        case 10: {
            const uint32_t v = c->r[m];
            switch (bits(w, 7, 6)) {
            case 0: c->r[d] = rev32(v); return;
            case 1: c->r[d] = (v >> 8 & 0x00FF00FF) | (v & 0x00FF00FF) << 8; return;
            case 3: c->r[d] = uint32_t(int32_t(int16_t((v >> 8 & 0xFF) | (v & 0xFF) << 8))); return;
            default: undefined(w);
            }
        }
        default: undefined(w);
        }
    }

    void step() {
        if (tracing) [[unlikely]] trace(pc, c);
        const uint32_t at = aliased[pc >> 20] ? second_view(pc) : pc;
        if (thumb) next = pc + 2, thumb_step(rd16(at));
        else next = pc + 4, arm(rd32(at));
    }
};

} // namespace

void add_alias(uint32_t from, uint32_t size, uint32_t to) {
    static std::mutex lock;
    std::lock_guard lk(lock);
    const int n = view_count.load();
    for (int i = 0; i < n; i++) {
        if (views[i].to - from < size) views[i].to += to - from; // it was a view of what is now one itself
        if (views[i].from == from && views[i].size == size) return void(views[i].to = to);
    }
    if (!size || n == int(std::size(views))) return;
    views[n] = {from, size, to};
    view_count.store(n + 1, std::memory_order_release);
    for (uint32_t m = from >> 20; m <= (from + size - 1) >> 20; m++) aliased[m] = true, recomp_views[m] = 1;
}

void watch_screen(uint32_t from, uint32_t size) {
    for (uint32_t m = from >> 20; m <= (from + size - 1) >> 20; m++) screens[m] = true, recomp_views[m] = 1;
}

void watch_text(uint32_t from, uint32_t size) {
    hooks.text_from = from, hooks.text_size = size;
    for (uint32_t m = from >> 20; m <= (from + size - 1) >> 20; m++) recomp_views[m] = 1;
}

void run_one(Ctx *ctx, uint32_t word) { // test_interpreter.py: a register-only ARM instruction
    Machine m{ctx, 0x100000, 0x100004, false, 0, 0};
    m.arm(word);
}

void run(Ctx *ctx, uint32_t target) {
    Machine m{ctx, target & ~1u, 0, bool(target & 1), ctx->r[14], ctx->r[13]};
    for (;;) {
        m.step();
        if (m.done) return;
        if (jmp_buf *host = m.pending_setjmp) {
            m.pending_setjmp = nullptr;
            // a longjmp comes back here with the registers setjmp saved: lr is after the call
            if (setjmp(*host)) m.done = false, m.pending_setjmp = nullptr, m.thumb = ctx->r[14] & 1,
                               m.next = ctx->r[14] & ~1u;
        }
        m.pc = m.next;
        if (m.pc < 0x1000) recomp_call_indirect(ctx, m.pc); // a null pointer: the runtime reports it
    }
}

} // namespace interpreter

// a plugin's recompiled code (recomp.h: RECOMP_CHECKED_MEMORY)
extern "C" uint32_t recomp_checked_read(uint32_t a, uint32_t bytes) {
    using interpreter::Machine;
    return Machine::load(a, bytes == 4 ? Machine::WORD : bytes == 2 ? Machine::HALF : Machine::BYTE);
}
extern "C" void recomp_checked_write(uint32_t a, uint32_t v, uint32_t bytes) {
    using interpreter::Machine;
    Machine::store(a, bytes == 4 ? Machine::WORD : bytes == 2 ? Machine::HALF : Machine::BYTE, v);
}
extern "C" uint32_t recomp_checked_address(uint32_t a) { return interpreter::Machine::alias(a); }
