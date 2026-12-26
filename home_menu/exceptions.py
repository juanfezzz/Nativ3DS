"""C++ exceptions in a recompiled title or applet (home_menu/install_title.ps1, home_menu/build.ps1).

ARM programs unwind with the EHABI tables (.ARM.exidx/.ARM.extab, inside code.bin): when an exception
is thrown, the guest's own unwinder finds the frame that handles it and jumps to a landing pad (a
cleanup or a catch) with restore_core_regs, which loads every register from a block and ends with
`pop {lr, pc}`, like longjmp. Recompiled to C, that `pop` became a return to whoever called it, and
the program went on running whatever followed (Miiverse: straight into nn::ro::Initialize with an
exception object for its arguments).

    python home_menu/exceptions.py pads <extracted dir> <out.txt>
        Writes the landing pads, one hex address a line, for the recompiler to take as entry points
        (RECOMP_EXTRA_ENTRIES), and next to it <out>-returning.txt: the functions they belong to,
        which return through them though every path of theirs may throw (RECOMP_RETURNING). Before
        `recomp emit`. Empty files without EHABI tables.
    python home_menu/exceptions.py wrap <extracted dir> <generated dir>
        After `recomp emit`: restore_core_regs throws a host exception (RecompGuestJump: the guest's
        pc and sp), and each function with landing pads is wrapped in C++ (exceptions.cpp): its
        recompiled body becomes f_X_body; the wrapper catches a jump to one of its pads whose sp is
        below the one it was called with (its own frame, not a deeper call of the same function) and
        goes on from the pad, which returns for the function as its body would have. Other jumps go
        on up. Native frames between unwind as the guest's do. Again: nothing changes.

The tables: an index of 8-byte entries (the function, prel31; then EXIDX_CANTUNWIND, inline unwind
opcodes, or a prel31 to its .ARM.extab entry), sorted, found by its shape. In the extab entry, after
the unwind opcodes of the ARM compact personalities (pr0: 16-bit scopes, in the same word; pr1: 16-bit,
pr2: 32-bit, after byte 2's extra words), descriptors up to a zero: cleanup (a landing pad), catch (a
landing pad and a type), function exception specification (types, then a landing pad if bit 31).
Generic personalities (GCC's LSDA) aren't read: they're counted and reported.
"""
import collections
import re
import struct
import sys
from pathlib import Path

BASE = 0x00100000
# restore_core_regs (libgcc/libunwind.S and armcc's runtime alike, ARM), with either ending: `ldm sp!,
# {lr, pc}` or `ldr lr, [sp], #4; ldr pc, [sp], #4`. A program may have both (the Internet Browser:
# 0x130efc and 0x130f40, the one its unwinder uses), and each must become the jump to a landing pad
RESTORE_CORE_REGS = struct.pack('<6I', 0xE590E034, 0xE2801038, 0xE891000C, 0xE92E000C, 0xE8901FFF, 0xE1A0D00E)
RESTORE_ENDINGS = (struct.pack('<I', 0xE8BDC000), struct.pack('<2I', 0xE49DE004, 0xE49DF004))


def find_restores(code, text_end):
    found, o = [], 0
    while (o := code.find(RESTORE_CORE_REGS, o)) >= 0:
        rest = code[o + len(RESTORE_CORE_REGS):]
        if BASE + o < text_end and any(rest.startswith(e) for e in RESTORE_ENDINGS):
            found.append(BASE + o)
        o += 4
    return found


def load(extracted):
    """code.bin, where its text ends; BASE becomes the image's (a CRO module's isn't 0x00100000)"""
    global BASE
    extracted = Path(extracted)
    code = (extracted / 'code.bin').read_bytes()
    exheader = (extracted / 'exheader.bin').read_bytes()
    BASE = struct.unpack_from('<I', exheader, 0x10)[0]
    return code, BASE + struct.unpack_from('<I', exheader, 0x18)[0]


def find_pads(code, text_end):
    """{function: [landing pads]} and the kinds counted."""
    end = BASE + len(code)

    def u32(a):
        return struct.unpack_from('<I', code, a - BASE)[0]

    def u16(a):
        return struct.unpack_from('<H', code, a - BASE)[0]

    def prel31(a):
        w = u32(a) & 0x7FFFFFFF
        if w & 0x40000000:
            w -= 0x80000000
        return (a + w) & 0xFFFFFFFF

    # the index: the longest run of entries in its shape (functions in .text, in order)
    best_n, best_at = 0, 0
    at = BASE + (text_end - BASE) // 4 * 4
    while at < end - 8:
        n, last, p = 0, 0, at
        while p < end - 8:
            w0, w1 = struct.unpack_from('<II', code, p - BASE)
            if w0 & 0x80000000:
                break
            f = prel31(p)
            if not BASE <= f < text_end or f < last:
                break
            if not (w1 == 1 or w1 & 0x80000000 or BASE <= prel31(p + 4) < end):
                break
            last, n, p = f, n + 1, p + 8
        if n > best_n:
            best_n, best_at = n, at
        at = p + 4 if n else at + 4
    pads = collections.defaultdict(set)
    kinds = collections.Counter()
    if best_n < 16:
        return pads, kinds
    kinds['functions'] = best_n
    for i in range(best_n):
        p = best_at + 8 * i
        w1 = u32(p + 4)
        if w1 == 1 or w1 & 0x80000000:
            continue
        fn, t = prel31(p), prel31(p + 4)
        if not BASE <= t < end - 8:  # not an extab entry: the index's shape fooled the search
            kinds['bad entry'] += 1
            continue
        h = u32(t)
        if not h & 0x80000000:
            kinds['generic personality'] += 1
            continue
        pr = (h >> 24) & 15
        d = t + 4 if pr == 0 else t + 4 + 4 * ((h >> 16) & 0xFF)
        for _ in range(4096):
            if not BASE <= d < end - 16:
                kinds['bad entry'] += 1
                break
            if pr == 2:
                length, offset = u32(d), u32(d + 4)
                d += 8
            else:
                length, offset = u16(d), u16(d + 2)
                d += 4
            if length == 0 and offset == 0:
                break
            kind = (length & 1, offset & 1)
            if kind == (0, 0):
                pads[fn].add(prel31(d) & ~1)
                d += 4
                kinds['cleanup'] += 1
            elif kind == (1, 0):
                pads[fn].add(prel31(d) & ~1)
                d += 8
                kinds['catch'] += 1
            elif kind == (0, 1):
                count = u32(d)
                d += 4 + 4 * (count & 0x7FFFFFFF)
                if not BASE <= d < end - 4:
                    kinds['bad entry'] += 1
                    break
                if count & 0x80000000:
                    pads[fn].add(prel31(d) & ~1)
                    d += 4
                kinds['exception specification'] += 1
            else:
                kinds['unknown descriptor'] += 1
                break
    # entries that don't read as EHABI: not the index after all (Nintendo 3DS Sound: 37 "functions"
    # with 21 bad entries); its "pads" would be random entry points
    if kinds['bad entry'] + kinds['unknown descriptor'] > best_n // 10:
        return collections.defaultdict(set), collections.Counter({'not an EHABI index': best_n})
    # only pads in the code (a table entry read wrong points anywhere)
    for fn in list(pads):
        pads[fn] = {p for p in pads[fn] if BASE <= p < text_end}
        if not pads[fn]:
            del pads[fn]
    return pads, kinds


def pads_command(extracted, out):
    code, text_end = load(extracted)
    pads, kinds = find_pads(code, text_end)
    every = sorted(set().union(*pads.values())) if pads else []
    # the functions with landing pads return through them, even when every path of theirs throws
    # (RECOMP_RETURNING; the ARM runtime throws a bad_alloc of its own at startup and catches it)
    # and so do the import veneers of a program with CRO modules: `ldr pc, [pc, #-4]` and a word
    # that ldr:ro writes when it links a module (0 in the file): a jump to the import, which returns
    # to the veneer's caller. Taken for a jump to 0, the code after every call to one was cut off (the
    # Internet Browser: a constructor returned without popping its frame)
    veneers = {BASE + o for o in range(0, text_end - BASE - 4, 4)
               if struct.unpack_from('<I', code, o)[0] == 0xE51FF004}
    # and a `b <veneer>` (or to one of those): the recompiler takes the veneer into that function
    # (WebKit's 0x9f9f7c), which then seemed to end in a jump to 0
    for _ in range(4):
        more = set()
        for o in range(0, text_end - BASE, 4):
            w = struct.unpack_from('<I', code, o)[0]
            if w >> 24 == 0xEA:
                at = BASE + o
                target = (at + 8 + (((w & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4) & 0xFFFFFFFF
                if target in veneers and at not in veneers:
                    more.add(at)
        if not more:
            break
        veneers |= more
    returning = set(pads) | veneers
    # the veneers are entry points too: a `b <veneer>` at the end of a function is then a tail call
    # to a function that returns, not the veneer's code taken in (0x11b80c, which set up WebKit's
    # views, seemed to end in a jump to 0, and its caller stopped before creating them)
    every = sorted(set(every) | {v for v in veneers if struct.unpack_from('<I', code, v - BASE)[0] == 0xE51FF004})
    Path(out).write_text(''.join(f'{p:08x}\n' for p in every))
    Path(out).with_name(Path(out).stem + '-returning.txt').write_text(''.join(f'{f:08x}\n' for f in sorted(returning)))
    print(f'exceptions: {len(every)} landing pads in {len(pads)} functions ({dict(kinds)}), '
          f'{len(veneers)} import veneers')


def wrap_command(extracted, generated, module=False):
    code, text_end = load(extracted)
    generated = Path(generated)
    pads, kinds = find_pads(code, text_end)
    out = generated / 'exceptions.cpp'
    restores = find_restores(code, text_end)
    if not pads or (not restores and not module):
        if out.exists():
            out.unlink()
        print('exceptions: no EHABI landing pads' if not pads else 'exceptions: no restore_core_regs')
        return
    sources = sorted(generated.glob('recomp_*.c'))
    defined = set()
    for src in sources:
        defined.update(int(m, 16) for m in re.findall(r'^void f_([0-9a-f]{8})(?:_body)?\(Ctx', src.read_text(), re.M))
    wrapped, missing_pads = {}, 0
    for fn, ps in sorted(pads.items()):
        have = sorted(p for p in ps if p in defined)
        missing_pads += len(ps) - len(have)
        if fn in defined and have:
            wrapped[fn] = have
    for restore in restores:
        if restore not in defined:
            print(f'exceptions: restore_core_regs {restore:08x} was not recompiled as a function')
            sys.exit(1)
    # the bodies: f_X -> f_X_body (and restore_core_regs's goes away)
    rename = set(wrapped) | set(restores)
    pattern = re.compile(r'^void f_([0-9a-f]{8})\(Ctx \*RECOMP_RESTRICT ctx\) \{', re.M)
    # a tail branch from another function to one of these (`b f`, emitted as a goto to the recompiler's
    # copy of f inside the caller) would skip f's try and its landing pads: it becomes a call to f and a
    # return, which is the same in ARM (f starts with the caller's lr). NNID Settings' 0x1e0728 ends with
    # `b 0x1e06b8`: the exception 0x1e06b8 throws found no frame and the app closed
    jump = re.compile(r'goto L_([0-9a-f]{8});')
    for src in sources:
        text = src.read_text()
        new = pattern.sub(lambda m: (f'void f_{m.group(1)}_body(Ctx *RECOMP_RESTRICT ctx) {{'
                                     if int(m.group(1), 16) in rename else m.group(0)), text)
        out_lines, current = [], None
        for line in new.split('\n'):
            m = re.match(r'void f_([0-9a-f]{8})(?:_body)?\(Ctx', line)
            if m:
                current = int(m.group(1), 16)
            elif line.startswith('static __attribute__((noinline)) void shared_'):
                current = None  # a body several functions share (prepare_recomp.py shared_bodies): none with pads
            if 'goto L_' in line and not line.startswith('    case 0x'):
                line = jump.sub(lambda g: (f'{{ f_{g.group(1)}(ctx); return; }}'
                                           if int(g.group(1), 16) in rename and int(g.group(1), 16) != current
                                           else g.group(0)), line)
            out_lines.append(line)
        new = '\n'.join(out_lines)
        if new != text:
            src.write_text(new)
    lines = [
        '/* generated by home_menu/exceptions.py: the guest\'s C++ exceptions (landing pads) */',
        '#include "funcs.h"',
        '#include <cstdint>',
        '#include <cstdio>',
        '#define WIN32_LEAN_AND_MEAN',
        '#include <windows.h>',
        '',
        '// each guest exception in the log (where its handler is): if one finds no frame to land in, the',
        '// thread ends with an uncaught host exception and this says which landing pad was missed',
        'static void recomp_note_jump(uint32_t pc, uint32_t sp, uint32_t lr) {',
        '    char line[96];',
        '    const int n = std::snprintf(line, sizeof line, "guest exception: to landing pad %08x, sp %08x (lr %08x)\\n", pc, sp, lr);',
        '    DWORD written = 0;',
        '    if (n > 0) WriteFile(GetStdHandle(STD_ERROR_HANDLE), line, DWORD(n), &written, nullptr);',
        '}',
        '',
        '// a jump to a landing pad: the registers are in the Ctx already',
        'struct RecompGuestJump {',
        '    uint32_t pc, sp;',
        '};',
        '',
        'extern "C" {',
    ]
    for restore in restores:
        lines += [
            f'void f_{restore:08x}_body(Ctx *RECOMP_RESTRICT ctx);',
            '',
            '// restore_core_regs: r0..r12, then sp, lr and pc from the block in r0',
            f'void f_{restore:08x}(Ctx *RECOMP_RESTRICT ctx) {{',
            '    const uint32_t a = ctx->r[0];',
            '    for (int i = 0; i < 13; i++) ctx->r[i] = rd32(a + 4 * i);',
            '    ctx->r[13] = rd32(a + 0x34), ctx->r[14] = rd32(a + 0x38), ctx->r[15] = rd32(a + 0x3c);',
            '    recomp_note_jump(ctx->r[15] & ~1u, ctx->r[13], ctx->r[14]);',
            '    throw RecompGuestJump{ctx->r[15] & ~1u, ctx->r[13]};',
            '}',
            '',
        ]
    for fn, ps in wrapped.items():
        cases = ' '.join(f'case 0x{p:08x}u: next = f_{p:08x}; break;' for p in ps)
        lines += [
            f'void f_{fn:08x}_body(Ctx *RECOMP_RESTRICT ctx);',
            f'void f_{fn:08x}(Ctx *RECOMP_RESTRICT ctx) {{',
            '    const uint32_t entry_sp = ctx->r[13];',
            f'    void (*next)(Ctx *) = f_{fn:08x}_body;',
            '    for (;;) {',
            '        try {',
            '            next(ctx);',
            '            return;',
            '        } catch (const RecompGuestJump &j) {',
            '            if (j.sp >= entry_sp) throw;',
            '            switch (j.pc) {',
            f'            {cases}',
            '            default: throw;',
            '            }',
            '        }',
            '    }',
            '}',
        ]
    lines.append('}')
    out.write_text('\n'.join(lines) + '\n')
    print(f'exceptions: {len(wrapped)} functions wrapped, '
          f'{"restore_core_regs at " + ", ".join(f"{r:08x}" for r in restores) if restores else "the program has restore_core_regs"}'
          f'{f", {missing_pads} landing pads not recompiled" if missing_pads else ""} ({dict(kinds)})')


if __name__ == '__main__':
    if len(sys.argv) not in (4, 5) or sys.argv[1] not in ('pads', 'wrap', 'wrap-module'):
        sys.exit(__doc__)
    if sys.argv[1] == 'pads':
        pads_command(sys.argv[2], sys.argv[3])
    else:
        wrap_command(sys.argv[2], sys.argv[3], module=sys.argv[1] == 'wrap-module')
