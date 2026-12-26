"""Makes <to> a copy of <from>, writing only the files whose contents differ: the others keep their
dates, and ninja doesn't compile again what hasn't changed. Files not in <from> are removed from <to>.

    python home_menu/sync_tree.py <from> <to> [--own-declarations]

--own-declarations, for a recompiled program (home_menu/install_title.ps1): each file declares the
functions it calls itself, instead of including funcs.h, which declares them all. A function learned at
run time changes funcs.h, and with it every file was compiled again: minutes, instead of one file.
"""
import re
import shutil
import sys
from pathlib import Path


def sync(source, target):
    source, target = Path(source), Path(target)
    target.mkdir(parents=True, exist_ok=True)
    wanted = {p.relative_to(source) for p in source.rglob('*') if p.is_file()}
    changed = removed = 0
    for old in [p for p in target.rglob('*') if p.is_file()]:
        if old.relative_to(target) not in wanted:
            old.unlink()
            removed += 1
    for name in wanted:
        a, b = source / name, target / name
        if b.exists() and b.stat().st_size == a.stat().st_size and b.read_bytes() == a.read_bytes():
            continue
        b.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(a, b)
        changed += 1
    return len(wanted), changed, removed


def own_declarations(folder):
    folder = Path(folder)
    header = folder / 'funcs.h'
    declaration = re.compile(r'^void (f_\w+)\(Ctx \*RECOMP_RESTRICT ctx\);$', re.M)
    declared = set(declaration.findall(header.read_text()))
    for source in [p for p in folder.iterdir() if p.suffix in ('.c', '.cpp')]:
        text = source.read_text()
        if '#include "funcs.h"' not in text:
            continue
        used = sorted(set(re.findall(r'\bf_\w+', text)) & declared)
        lines = ['#include "recomp.h"', '#ifdef __cplusplus', 'extern "C" {', '#endif']
        lines += [f'void {f}(Ctx *RECOMP_RESTRICT ctx);' for f in used]
        lines += ['#ifdef __cplusplus', '}', '#endif']
        source.write_bytes(text.replace('#include "funcs.h"', '\n'.join(lines), 1).encode())
    header.unlink()


if __name__ == '__main__':
    if sys.argv[3:] == ['--own-declarations']:
        own_declarations(sys.argv[1])
    elif len(sys.argv) != 3:
        sys.exit(__doc__)
    print('%s: %d files, %d changed, %d removed' % ((sys.argv[2],) + sync(sys.argv[1], sys.argv[2])))
