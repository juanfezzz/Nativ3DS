"""Instruction patches for a recompiled program (home_menu/build.ps1), before it is recompiled.

    python home_menu/patch_code.py <code.bin> <patches.txt>

patches.txt: "of <SHA-256>", the whole code.bin they are for, and then "<address> <new word>" a line (hex, '#'
starts a comment): nothing of the program itself is in it. Another version of the program is left alone and that is an
error; one already patched stays as it is. Only the recompiler's copy (extracted/...) is patched: the program's
own files stay as they are.
"""
import hashlib
import struct
import sys
from pathlib import Path


def main(code, patches):
    b = bytearray(Path(code).read_bytes())
    base = 0x100000
    changes, of = [], None
    for line in Path(patches).read_text(encoding='utf-8').splitlines():
        words = line.split('#')[0].split()
        if words[:1] == ['of']:
            of = words[1]
        elif words:
            changes.append(tuple(int(x, 16) for x in words))
    if hashlib.sha256(b).hexdigest() != of:
        if all(address - base + 4 <= len(b) and struct.unpack_from('<I', b, address - base)[0] == new for address, new in changes):
            return
        sys.exit(f'patch_code: {code} is not the version that {patches} is for')
    for address, new in changes:
        struct.pack_into('<I', b, address - base, new)
    Path(code).write_bytes(b)
    print(f'patch_code: {len(changes)} instructions patched in {code}')


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
