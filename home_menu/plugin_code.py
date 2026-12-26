"""A game plugin's code (.3gx, home_menu/plugins.cpp), recompiled into its game's module as CRO modules
are (home_menu/cro.py), instead of being interpreted.

    python home_menu/plugin_code.py <title's generated dir> <build dir> <plugin.3gx> [<image>] [--learned <file>]

The module has a table of its own, "plugin_<crc32 of the image>", which plugins.cpp turns on when it loads
those same bytes. Its C is built with RECOMP_CHECKED_MEMORY (recomp.h): a plugin also reaches the
console's registers, the screens and the game's own code, which a game doesn't.
<image>: the code as it is in memory, for a plugin that prepares it itself (plugins.cpp leaves it there).
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))  # the portable Python has no script folder there
import cro

BASE = 0x07000100


def image_of(b):
    """(the bytes at BASE, the size of its code or None)"""
    if b[:7] != b'3GX$000':
        raise SystemExit('plugin: not a 3GX file')
    word = lambda at: struct.unpack_from('<I', b, at)[0]
    if b[7:8] == b'1':  # code, constants and data together
        size, at = word(0x0C), word(0x10)
        return b[at:at + size], None
    # its load function (flag 1) is usually only a checksum; if it does change the code, the table's name
    # isn't the one plugins.cpp looks for, and it leaves the image here for the next build
    at, code, rodata, data = word(0x58), word(0x64), word(0x68), word(0x6C)
    return b[at:at + code + rodata + data], code


def returns(w):  # bx lr; pop {.., pc}; b
    return w == 0xE12FFF1E or w & 0xFFFF8000 == 0xE8BD8000 or w & 0xFF000000 == 0xEA000000 or w == 0xE49DF004


def main():
    args = sys.argv[1:]
    learned = None
    if '--learned' in args:
        i = args.index('--learned')
        learned = Path(args[i + 1])
        del args[i:i + 2]
    program, build, plugin = Path(args[0]), Path(args[1]), Path(args[2])
    raw = plugin.read_bytes()
    if len(args) > 3:
        image, code = Path(args[3]).read_bytes(), None
    else:
        image, code = image_of(raw)
    name = f'plugin_{zlib.crc32(image):08x}'
    words = struct.unpack(f'<{len(image) // 4}I', image[:len(image) & ~3])
    if code is None:  # up to the last function's end
        code = 4 * (1 + max(i for i, w in enumerate(words) if w == 0xE12FFF1E or w & 0xFFFF8000 == 0xE8BD8000))
    end = BASE + code
    entries = {BASE}
    for w in words:  # pointers to functions: in tables and in literals
        if BASE <= w < end and not w & 3:
            i = (w - BASE) // 4
            if words[i] & 0xFFFF4000 == 0xE92D4000 or words[i] == 0xE12FFF1E or i and returns(words[i - 1]) and words[i] >> 28 == 0xE:
                entries.add(w)
    work = build / name
    if work.exists():
        shutil.rmtree(work)
    x, out = work / 'x', work / 'generated'
    x.mkdir(parents=True)
    out.mkdir()
    exheader = bytearray(0x800)
    struct.pack_into('<III', exheader, 0x10, BASE, (code + 0xFFF) // 0x1000, code)
    struct.pack_into('<III', exheader, 0x20, end, (len(image) - code + 0xFFF) // 0x1000, len(image) - code)
    struct.pack_into('<III', exheader, 0x30, BASE + len(image), 0, 0)
    (x / 'exheader.bin').write_bytes(exheader)
    (x / 'code.bin').write_bytes(image)
    (x / 'entries.txt').write_text(''.join(f'{a:08x}\n' for a in sorted(entries)))
    (x / 'module.txt').write_text(f'{name} {BASE & ~0xFFF:08x} {BASE:08x} {end:08x}\n')
    extra = [x / 'entries.txt'] + ([learned] if learned and learned.exists() else [])
    recomp = Path(__file__).parent.parent / 'build' / 'tools' / 'recomp-titles.exe'
    env = {**os.environ, 'RECOMP_RETURNING': '', 'RECOMP_EXTRA_ENTRIES': ';'.join(str(e.resolve()) for e in extra)}
    done = subprocess.run([str(recomp), 'emit', str(x), str(out)], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if done.returncode:
        raise SystemExit(f'plugin: the recompiler could not do it\n{done.stdout[-3000:]}')
    print('\n'.join(l for l in done.stdout.splitlines() if 'coverage' in l or 'functions' in l or 'ndecod' in l))
    for source in out.glob('*.c'):
        if source.name != 'lookup.c':
            text = re.sub(r'recomp_unhandled\(ctx, 0x[0-9a-f]{8}u, "cps"\);', '/* interrupts */', source.read_text())
            source.write_text('#define RECOMP_CHECKED_MEMORY 1\n' + text)
    cro.merge(out, program, name)
    print(f'plugin: {plugin.name}: {name}, code {BASE:08x}-{end:08x}, {len(entries)} entry points')


main()
