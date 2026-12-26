"""Checks home_menu/interpreter.cpp against the recompiler, instruction by instruction: recomp's own
differential test (difftest.rs) samples a title's register-only instructions with random states, and here
each runs both as the C the recompiler emits and in the interpreter, which must leave the same state.

    python home_menu/test_interpreter.py <extracted dir (build/titles/<id>/x)> [instructions] [states] [seed] [another interpreter.cpp]
"""
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main():
    extracted = sys.argv[1]
    count, states, seed = (sys.argv[2:] + ['4000', '6', '1'][len(sys.argv) - 2:])[:3]
    out = ROOT / 'build' / 'tmp' / 'interpreter-test' / f'{Path(extracted).parent.name}-{seed}'  # several can run at once
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run([str(ROOT / 'build/tools/recomp-titles.exe'), 'difftest', extracted, str(out), count, states, seed],
                   check=True)
    text = (out / 'native.c').read_text()
    raws = [line.split('\t')[2] for line in (out / 'tests.tsv').read_text().splitlines()]
    text = text.replace('int main(void) {', 'static const uint32_t raws[] = {' + ','.join('0x' + r + 'u' for r in raws) +
                        '};\nvoid interpret(Ctx *ctx, uint32_t word);\nint main(void) {\n    size_t bad = 0;')
    text = text.replace('        tests[i](&c);\n',
                        '        Ctx d = c, was = c;\n        tests[i](&c);\n        interpret(&d, raws[i]);\n'
                        '        if (memcmp(&c, &d, sizeof c)) {\n'
                        '            /* NaN results: any payload will do */\n'
                        '            int same = 1; uint32_t *x = (uint32_t *)&c, *y = (uint32_t *)&d, *z = (uint32_t *)&was;\n'
                        '            for (size_t k = 0; k < sizeof c / 4; k++) if (x[k] != y[k] &&\n'
                        '                !((x[k] & 0x7F800000) == 0x7F800000 && (y[k] & 0x7F800000) == 0x7F800000 && k >= 22 && k < 54)) {\n'
                        '                if (same && bad < 40) printf("%zu %08x word %zu: %08x -> recompiled %08x, interpreted %08x\\n", i, raws[i], k, z[k], x[k], y[k]);\n'
                        '                same = 0; }\n'
                        '            bad += !same;\n        }\n')
    text = re.sub(r'        fwrite\(o, 4.*\n', '        (void)o;\n', text)
    text = text.replace('    return 0;\n}', '    printf("%zu tests, %zu different\\n", sizeof tests / sizeof tests[0], bad);\n    return bad != 0;\n}')
    (out / 'native.c').write_text(text)
    (out / 'glue.cpp').write_text(
        '#include "interpreter.h"\n#include <cstdio>\n#include <cstdlib>\n'
        'extern "C" {\nvolatile int recomp_stop_flag = 0;\nvoid recomp_trace_enter(const Ctx *, uint32_t) {}\n'
        'void recomp_svc(Ctx *, uint32_t, uint32_t) {}\nvoid recomp_call_indirect(Ctx *, uint32_t) {}\n'
        'void recomp_coproc(Ctx *, uint32_t, uint32_t) {}\n'
        'thread_local uint32_t recomp_excl_addr; thread_local uint64_t recomp_excl_value;\n'
        'static uint32_t word;\n'
        'void recomp_unhandled(Ctx *, uint32_t, const char *what) { std::printf("%08x: %s\\n", word, what); std::exit(2); }\n'
        'void interpret(Ctx *ctx, uint32_t w) { word = w; interpreter::run_one(ctx, w); }\n}\n')
    runtime = ROOT / 'build/home-menu/home_menu/runtime'
    clang = ROOT / 'build/p/llvm/bin'
    flags = ['-O1', '-ffp-contract=off', '-fwrapv', '-w', f'-I{runtime / "include"}', f'-I{ROOT / "home_menu"}']
    subprocess.run([str(clang / 'clang.exe'), *flags, '-c', str(out / 'native.c'), '-o', str(out / 'native.o')], check=True)
    subprocess.run([str(clang / 'clang.exe'), *flags, '-c', str(runtime / 'src/arm_ops.c'), '-o', str(out / 'arm_ops.o')], check=True)
    subprocess.run([str(clang / 'clang++.exe'), '-std=c++20', *flags, '-static', str(out / 'glue.cpp'),
                    str(Path(sys.argv[5]) if len(sys.argv) > 5 else ROOT / 'home_menu/interpreter.cpp'), str(out / 'native.o'), str(out / 'arm_ops.o'),
                    '-o', str(out / 'test.exe')], check=True)
    sys.exit(subprocess.run([str(out / 'test.exe')]).returncode)


if __name__ == '__main__':
    main()
