"""CRO modules (code a program loads at run time with ldr:ro: the Internet Browser's webkit.cro and
oss.cro), recompiled into the program's own module (home_menu/build.ps1).

    python home_menu/cro.py prepare <module.cro> <mapping address> <out dir>
        What the recompiler reads, as if the module were a program at that address: exheader.bin
        (text and rodata where the module's segments are once mapped there) and code.bin (the file
        from its text on, with its own relocations applied, so that the pointers in it lead the
        discovery of functions), and entries.txt: its exports and every text address a relocation
        points to (function pointers: vtables, callbacks).
    python home_menu/cro.py exports <static.crs> <out.txt>
        The program's own exports (its CRS, whose segments are absolute): the text addresses the
        modules call into it through their import veneers (WebKit: 772), for the program's
        recompilation (RECOMP_EXTRA_ENTRIES). Nothing else calls some of them.
    python home_menu/cro.py find <title folder> <home_menu/cro_layout/<id>.txt> <out dir> <content.cxi> [update.cxi]
        Every CRO module in the title's RomFS (the update's over the game's), also compressed (zlib,
        Yaz0, LZ10/LZ11, behind a small header or not), into <out dir>, and layout.txt: each at every
        address modules were seen at (the title's cro_layout.txt, or a "* <address>" line of the
        layout), except those cro_layout.txt already has.
    python home_menu/cro.py recompile <list> <build dir> <program's generated dir>
        All of the above for a list of modules, several at a time: "name|address|file|learned entries"
        a line (home_menu/install_title.ps1).
    python home_menu/cro.py merge <module's generated dir> <program's generated dir> <name>
        Moves the module's recompiled C into the program's (renamed cro_<name>_*), and merges the
        lookup tables and funcs.h: one table, sorted, for kernel::lookup.

The module only runs if ldr:ro (home_menu/ldr_ro.cpp) maps it at that same address: it logs where
each module goes ("ldr:ro: webkit at ..."), and home_menu/cro_layout/<program>.txt keeps it
("<file in the RomFS> <mapping address>"). Its literal pools are read from memory at run time, where
ldr:ro has relocated and linked them, so only the address of its code is fixed here.

The format (3dbrew, CRO0): header at 0x80; offsets from the start of the file; a segment offset is
(offset << 4) | index in the segment table (offset, size, kind: 0 text, 1 rodata, 2 data, 3 bss);
relocations are 12 bytes: target (segment offset), type (2: absolute), source segment, 0, addend.
"""
import concurrent.futures
import os
import re
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

FIELDS = ['name', 'next', 'previous', 'file_size', 'bss_size', 'u98', 'u9c', 'control', 'on_load', 'on_exit',
          'on_unresolved', 'code', 'code_size', 'data', 'data_size', 'module_name', 'module_name_size', 'segments',
          'segment_count', 'named_exports', 'named_export_count', 'indexed_exports', 'indexed_export_count',
          'export_strings', 'export_strings_size', 'export_tree', 'export_tree_count', 'import_modules',
          'import_module_count', 'import_patches', 'import_patch_count', 'named_imports', 'named_import_count',
          'indexed_imports', 'indexed_import_count', 'anonymous_imports', 'anonymous_import_count',
          'import_strings', 'import_strings_size', 'static_anonymous', 'static_anonymous_count', 'relocations',
          'relocation_count']


def u32(b, o):
    return struct.unpack_from('<I', b, o)[0]


def header(b):
    if b[0x80:0x84] != b'CRO0':
        sys.exit('not a CRO module')
    return {n: u32(b, 0x84 + 4 * i) for i, n in enumerate(FIELDS)}


def prepare(cro, mapping, out):
    b = bytearray(Path(cro).read_bytes())
    h = header(b)
    segments = [struct.unpack_from('<III', b, h['segments'] + 12 * i) for i in range(h['segment_count'])]
    text = next((o, s) for o, s, kind in segments if kind == 0 and s)
    rodata = next(((o, s) for o, s, kind in segments if kind == 1 and s), (text[0] + text[1], 0))
    # where each segment is: text and rodata in the mapped file; data and bss elsewhere (not needed:
    # pointers into them stay unrelocated here, ldr:ro writes them at run time)
    start = [mapping + o if kind in (0, 1) else None for o, s, kind in segments]

    def address(segment_offset):
        i = segment_offset & 15
        return start[i] + (segment_offset >> 4) if i < len(start) and start[i] is not None else None

    entries = set()
    in_text = lambda a: a is not None and mapping + text[0] <= a & ~1 < mapping + text[0] + text[1]
    for i in range(h['relocation_count']):
        tag, kind, source, _, addend = struct.unpack_from('<IBBHI', b, h['relocations'] + 12 * i)
        if kind != 2 or source >= len(start) or start[source] is None:
            continue
        value = (start[source] + addend) & 0xFFFFFFFF
        # a pointer to a function is an entry point wherever it is kept: also in .data (oss.cro's
        # method tables: 0x8773fc, which the function before it falls into, was not one)
        if segments[source][2] == 0 and in_text(value):
            entries.add(value & ~1)
        target = address(tag)
        if target is not None:
            struct.pack_into('<I', b, target - mapping, value)
    for i in range(h['named_export_count']):
        a = address(u32(b, h['named_exports'] + 8 * i + 4))
        if in_text(a):
            entries.add(a & ~1)
    for i in range(h['indexed_export_count']):
        a = address(u32(b, h['indexed_exports'] + 4 * i))
        if in_text(a):
            entries.add(a & ~1)
    for f in ('control', 'on_load', 'on_exit', 'on_unresolved'):
        a = address(h[f]) if h[f] != 0xFFFFFFFF else None
        if in_text(a):
            entries.add(a & ~1)

    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    base = mapping + text[0]
    end = mapping + (rodata[0] + rodata[1] if rodata[1] else text[0] + text[1])
    exheader = bytearray(0x800)
    struct.pack_into('<III', exheader, 0x10, base, (text[1] + 0xFFF) // 0x1000, text[1])
    struct.pack_into('<III', exheader, 0x20, mapping + rodata[0], (rodata[1] + 0xFFF) // 0x1000, rodata[1])
    struct.pack_into('<III', exheader, 0x30, end, 0, 0)
    (out / 'exheader.bin').write_bytes(exheader)
    (out / 'code.bin').write_bytes(bytes(b[text[0]:end - mapping]))
    (out / 'entries.txt').write_text(''.join(f'{a:08x}\n' for a in sorted(entries)))
    name = b[h['module_name']:h['module_name'] + h['module_name_size']].split(b'\0')[0].decode()
    # for merge: the name ldr:ro knows it by, where it is mapped and its code
    (out / 'module.txt').write_text(f'{name} {mapping:08x} {base:08x} {base + text[1]:08x}\n')
    print(f'cro: {name} at {mapping:08x}: text {base:08x}-{base + text[1]:08x}, {len(entries)} entry points')


# Where a movable module is recompiled: no program maps anything here, and no ARM immediate (8 bits,
# rotated by an even count) falls in 0x5a5b0000-0x5affffff, so every such number in the module's C is an
# address of its own, which merge writes as "its base now + offset"
MOVABLE = 0x5A5B0000


def movable(text, tag, size):
    """The module's C, valid wherever ldr:ro maps it: Super Smash Bros. has a module per fighter, stage
    and item (189) and maps them where there is room, so one build per address isn't possible."""
    if re.search(r'\bcase 0x5a[0-9a-f]{6}u?\s*:', text):
        raise ValueError(f'{tag}: an address of its own as a case label: it cannot be made movable')

    def own(m):
        at = int(m[1], 16) - MOVABLE
        return f'(cro_base_{tag} + 0x{at:x}u)' if 0 <= at <= size else m[0]

    text = re.sub(r'\b0x(5a[0-9a-f]{6})u\b', own, text)
    last = [m.end() for m in re.finditer(r'^#include .*$', text, re.M)][-1]
    return text[:last] + f'\nextern uint32_t cro_base_{tag};' + text[last:]


def merge(module_dir, program_dir, name):
    """The module's C into the program's. Its functions are renamed f_<address>_<module> and get a table
    of their own (cro_<module>_overlay.c), which the runtime looks in while ldr:ro has that module
    loaded at that address: a game can load several modules one after another at the same address
    (Mario Party: The Top 100, mod_boot and then mod_menu at 0x87d000), and their functions would
    otherwise have the same names and the same place in the program's table."""
    module_dir, program_dir = Path(module_dir), Path(program_dir)
    for old in program_dir.glob(f'cro_{name}_*'):
        old.unlink()
    tag = re.sub(r'[^0-9A-Za-z_]', '_', name)
    module_name, mapping, start, end = (module_dir.parent / 'x' / 'module.txt').read_text().split()
    moves = int(mapping, 16) == MOVABLE
    size = int(start, 16) - MOVABLE + (module_dir.parent / 'x' / 'code.bin').stat().st_size
    entry = re.compile(r'^\s*\{0x([0-9a-f]{8})u, (f_[0-9a-f]{8})\},$', re.M)
    added = dict(entry.findall((module_dir / 'lookup.c').read_text()))
    sources = [src for src in module_dir.iterdir() if src.suffix in ('.c', '.cpp') and src.name != 'lookup.c']
    defined = set(added)
    for src in sources:
        defined.update(re.findall(r'^void f_([0-9a-f]{8})(?:_body)?\(', src.read_text(), re.M))
    rename = lambda text: re.sub(r'\bf_([0-9a-f]{8})(_body)?\b',
                                 lambda m: f'f_{m[1]}_{tag}{m[2] or ""}' if m[1] in defined else m[0], text)
    # funcs.h: the module's declarations, renamed, before the program's closing lines
    declaration = re.compile(r'^void f_[0-9a-f]{8}(?:_body)?\(Ctx \*RECOMP_RESTRICT ctx\);$', re.M)
    funcs = (program_dir / 'funcs.h').read_text()
    have = set(re.findall(r'^void f_\w+\(Ctx \*RECOMP_RESTRICT ctx\);$', funcs, re.M))
    new = [rename(d) for d in declaration.findall((module_dir / 'funcs.h').read_text())]
    new = [d for d in dict.fromkeys(new) if d not in have]
    at = funcs.rindex('#ifdef __cplusplus')
    funcs = funcs[:at] + ''.join(d + '\n' for d in new) + funcs[at:]
    (program_dir / 'funcs.h').write_text(funcs)
    for src in sources:
        text = rename(src.read_text())
        if moves:
            text = movable(text, tag, size)
        (program_dir / f'cro_{name}_{src.name}').write_text(text)
    # its table, registered with the runtime when the module loads (recomp_register_overlay)
    lines = ['/* generated by home_menu/cro.py: the functions of the CRO module ' + module_name + ' */',
             '#include "funcs.h"', '#include <stddef.h>', '', 'static const RecompEntry entries[] = {']
    lines += [f'    {{0x{a}u, f_{a}_{tag}}},' for a in sorted(added)]
    if moves:
        lines[-1:] = [lines[-1], '};', '', f'uint32_t cro_base_{tag}; /* where ldr:ro has it now */', '',
                      '__attribute__((constructor)) static void register_overlay(void) {',
                      f'    recomp_register_movable("{module_name}", &cro_base_{tag}, 0x{mapping}u, 0x{start}u, 0x{end}u, entries,',
                      '                            sizeof entries / sizeof entries[0]);', '}', '']
    else:
        lines += ['};', '',
              '__attribute__((constructor)) static void register_overlay(void) {',
              f'    recomp_register_overlay("{module_name}", 0x{mapping}u, 0x{start}u, 0x{end}u, entries,',
              '                            sizeof entries / sizeof entries[0]);', '}', '']
    (program_dir / f'cro_{name}_overlay.c').write_text('\n'.join(lines))
    print(f'cro: {name}: {len(added)} functions, {len(sources)} files into {program_dir} (table of their own)')


class RomFS:
    """The files of a decrypted NCCH's RomFS: {path: (offset, size)}."""

    def __init__(self, path):
        self.f, self.files = open(path, 'rb'), {}
        self.f.seek(0x100)
        offset, size = struct.unpack_from('<II', self.f.read(0x100), 0xB0)
        if not size:
            return
        self.f.seek(offset * 0x200)
        ivfc = self.f.read(0x60)
        if ivfc[:4] != b'IVFC':
            return
        block = 1 << u32(ivfc, 0x4C)  # level 3 comes after the header and the master hash
        level3 = offset * 0x200 + (0x60 + u32(ivfc, 8) + block - 1) // block * block
        self.f.seek(level3)
        h = struct.unpack('<10I', self.f.read(40))
        self.f.seek(level3 + h[3])
        dirs = self.f.read(h[4])
        self.f.seek(level3 + h[7])
        names = self.f.read(h[8])
        waiting = [(0, '')]
        while waiting:
            at, path = waiting.pop()
            _, _, child, file, _, n = struct.unpack_from('<6I', dirs, at)
            path += dirs[at + 24:at + 24 + n].decode('utf-16le') + ('/' if n else '')
            while file != 0xFFFFFFFF:
                _, sibling, start, length, _, n = struct.unpack_from('<IIQQII', names, file)
                self.files[path + names[file + 32:file + 32 + n].decode('utf-16le')] = (level3 + h[9] + start, length)
                file = sibling
            while child != 0xFFFFFFFF:
                waiting.append((child, path))
                child = u32(dirs, child + 4)

    def read(self, path, limit=None):
        offset, size = self.files[path]
        self.f.seek(offset)
        return self.f.read(size if limit is None else min(size, limit))


def unlz(b, at, size, limit):
    """LZ10 (0x10) or LZ11 (0x11) and Yaz0, up to `limit` bytes; None if it isn't valid."""
    kind = 'yaz' if b[at:at + 4] == b'Yaz0' else b[at]
    p, out = at + (16 if kind == 'yaz' else 4), bytearray()
    limit = min(limit, size)
    try:
        while len(out) < limit:
            flags = b[p]
            p += 1
            for i in range(8):
                if len(out) >= limit:
                    break
                packed = bool(flags >> (7 - i) & 1) != (kind == 'yaz')
                if not packed:
                    out.append(b[p])
                    p += 1
                    continue
                n, back = b[p] >> 4, (b[p] & 15) << 8 | b[p + 1]
                if kind == 0x10:
                    n, p = n + 3, p + 2
                elif kind == 'yaz':
                    p += 2
                    if n:
                        n += 2
                    else:
                        n, p = b[p] + 0x12, p + 1
                elif n > 1:
                    n, p = n + 1, p + 2
                elif n == 0:
                    n, back, p = (b[p] << 4 | b[p + 1] >> 4) + 0x11, (b[p + 1] & 15) << 8 | b[p + 2], p + 3
                else:
                    n = ((b[p] & 15) << 12 | b[p + 1] << 4 | b[p + 2] >> 4) + 0x111
                    back, p = (b[p + 2] & 15) << 8 | b[p + 3], p + 4
                if back >= len(out):
                    return None
                for _ in range(n):
                    out.append(out[-back - 1])
    except IndexError:
        return None
    return bytes(out)


def module_in(b, whole):
    """The CRO module in a file's bytes (its start is enough when not `whole`), or None."""
    limit = 1 << 26 if whole else 0x180
    if b[0x80:0x84] == b'CRO0':
        return b
    for at in (0, 4, 8, 12, 16, 32):
        tried = []
        if b[at:at + 1] == b'\x78' and len(b) > at + 2 and (b[at] << 8 | b[at + 1]) % 31 == 0:
            try:
                tried.append(zlib.decompressobj().decompress(b[at:], limit))
            except zlib.error:
                pass
        elif b[at:at + 4] == b'Yaz0':
            tried.append(unlz(b, at, struct.unpack_from('>I', b, at + 4)[0], limit))
        elif b[at:at + 1] in (b'\x10', b'\x11') and len(b) >= at + 4:
            size = u32(b, at) >> 8
            if size > 0x180:
                tried.append(unlz(b, at, size, limit))
        for t in tried:
            if t and t[0x80:0x84] == b'CRO0':
                return t
    return None


def archived(b):
    """The files of a SARC archive: Nintendo's (SFAT), or the one of Super Smash Bros. (cro.sarc: an
    entry has its name's CRC-32, offset, size and size compressed)."""
    if b[:4] != b'SARC':
        return
    if b[8:11] == b'CRC':
        for i in range(u32(b, 4)):
            _, at, _, packed = struct.unpack_from('<4I', b, 16 + 16 * i)
            yield b[at:at + packed]
    elif b[6:8] == b'\xff\xfe':
        head, data = struct.unpack_from('<H', b, 4)[0], u32(b, 12)
        if b[head:head + 4] == b'SFAT':
            for i in range(struct.unpack_from('<H', b, head + 6)[0]):
                _, _, start, end = struct.unpack_from('<4I', b, head + 12 + 16 * i)
                yield b[data + start:data + end]


def find(folder, layout, out, dumps):
    folder, out = Path(folder), Path(out)
    out.mkdir(parents=True, exist_ok=True)
    (out / 'layout.txt').write_text('')
    line = re.compile(r'^\s*(\S+)\s+(?:0x)?([0-9a-fA-F]+)\s*$', re.M)
    learned = folder / 'cro_layout.txt'
    known = line.findall(learned.read_text()) if learned.exists() else []
    # home_menu/cro_layout's own modules have their addresses there; only its "*" lines are for all
    given = [a for f, a in line.findall(Path(layout).read_text()) if f == '*'] if Path(layout).exists() else []
    addresses = sorted({f'{int(a, 16):08x}' for a in [a for _, a in known] + given})
    have = {Path(f).stem for f, _ in known}
    modules, moving = {}, False

    def add(b):
        if b is None or b[0x80:0x84] != b'CRO0':
            return False
        h = header(b)
        name = b[h['module_name']:h['module_name'] + h['module_name_size']].split(b'\0')[0].decode('latin-1')
        modules[re.sub(r'[^0-9A-Za-z]', '_', name) or 'module'] = b  # as module.cpp names them
        return True

    for dump in dumps:
        romfs = RomFS(dump)
        for path in romfs.files:
            start = romfs.read(path, 0x1000)
            if start[:4] == b'SARC':
                for file in archived(romfs.read(path)):
                    if module_in(file[:0x1000], False) is not None:
                        moving |= add(module_in(file, True))
            elif not path.endswith('.crs') and module_in(start, False) is not None:
                add(module_in(romfs.read(path), True))
    # many modules in an archive, or already seen at several addresses: the game maps them where there is
    # room. Each is recompiled once, for any address (movable)
    if modules and (moving or len(addresses) > 1):
        for name, b in sorted(modules.items()):
            stem = f'{name}_{MOVABLE:08x}'
            (out / f'{stem}.cro').write_bytes(b)
            entries = set()  # learned at run time (module.cpp), at the address it had then
            for file in (folder / 'cro').glob(f'{name}_*.entries.txt'):
                at = file.name[len(name) + 1:-len('.entries.txt')]
                if re.fullmatch(r'[0-9a-f]{8}', at):
                    entries |= {int(e, 16) - int(at, 16) + MOVABLE for e in file.read_text().split()}
            (out / f'{stem}.entries.txt').write_text(''.join(f'{e:08x}\n' for e in sorted(entries)))
        (out / 'layout.txt').write_text(''.join(f'{name}_{MOVABLE:08x}.cro {MOVABLE:08x}\n' for name in sorted(modules)))
        print(f'cro: {len(modules)} modules in the RomFS, each recompiled for any address')
        return
    lines = []
    for name, b in sorted(modules.items()):
        for address in addresses:
            if f'{name}_{address}' in have:
                continue
            (out / f'{name}_{address}.cro').write_bytes(b)
            lines.append(f'{name}_{address}.cro {address}\n')
    (out / 'layout.txt').write_text(''.join(lines))
    if modules:
        print(f'cro: {len(modules)} modules in the RomFS, at {", ".join(addresses) or "addresses not known until it runs"}; '
              f'{len(lines)} to add')


def recompile(listing, build, program_dir):
    """Each module by itself (prepare, landing pads, recomp, exceptions) in parallel; merge, which
    writes the program's funcs.h, one after another."""
    here = Path(__file__).parent
    recomp = here.parent / 'build' / 'tools' / 'recomp-titles.exe'
    modules = [line.split('|') for line in Path(listing).read_text(encoding='utf-8-sig').splitlines() if line.strip()]

    def one(module):
        name, address, source, learned = module
        work = Path(build) / name
        if work.exists():
            shutil.rmtree(work)
        (work / 'generated').mkdir(parents=True)
        x = work / 'x'
        log = ''

        def run(*command, **more):
            nonlocal log
            done = subprocess.run([str(c) for c in command], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **more)
            log += done.stdout
            if done.returncode:
                raise RuntimeError(f'{name}: {Path(str(command[1])).name} failed\n{log}')

        run(sys.executable, here / 'cro.py', 'prepare', source, address, x)
        run(sys.executable, here / 'exceptions.py', 'pads', x, x / 'pads.txt')
        entries = [x / 'entries.txt', x / 'pads.txt'] + ([Path(learned)] if Path(learned).exists() else [])
        run(recomp, 'emit', x, work / 'generated', env={**os.environ, 'RECOMP_RETURNING': str((x / 'pads-returning.txt').resolve()),
                                                        'RECOMP_EXTRA_ENTRIES': ';'.join(str(e.resolve()) for e in entries)})
        run(sys.executable, here / 'exceptions.py', 'wrap-module', x, work / 'generated')
        return log

    with concurrent.futures.ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2)) as pool:
        for module, log in zip(modules, pool.map(one, modules)):
            if len(modules) < 8:
                print(log, end='')
            merge(Path(build) / module[0] / 'generated', program_dir, module[0])


def exports(crs, out):
    b = Path(crs).read_bytes()
    h = header(b)
    segments = [struct.unpack_from('<III', b, h['segments'] + 12 * i) for i in range(h['segment_count'])]
    found = set()
    words = [u32(b, h['named_exports'] + 8 * i + 4) for i in range(h['named_export_count'])]
    words += [u32(b, h['indexed_exports'] + 4 * i) for i in range(h['indexed_export_count'])]
    for w in words:
        start, size, kind = segments[w & 15] if (w & 15) < len(segments) else (0, 0, -1)
        if kind == 0 and size:  # text: functions (the others are data)
            found.add(start + (w >> 4))
    Path(out).write_text(''.join(f'{a:08x}\n' for a in sorted(found)))
    print(f'cro: {len(found)} functions exported by {crs}')


if __name__ == '__main__':
    if len(sys.argv) == 5 and sys.argv[1] == 'prepare':
        prepare(sys.argv[2], int(sys.argv[3], 16), sys.argv[4])
    elif len(sys.argv) == 5 and sys.argv[1] == 'recompile':
        recompile(*sys.argv[2:])
    elif len(sys.argv) >= 6 and sys.argv[1] == 'find':
        find(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5:])
    elif len(sys.argv) == 4 and sys.argv[1] == 'exports':
        exports(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 5 and sys.argv[1] == 'merge':
        merge(sys.argv[2], sys.argv[3], sys.argv[4])
    else:
        sys.exit(__doc__)
