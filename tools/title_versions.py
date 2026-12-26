"""Writes version.txt (the title's version, decimal, from its TMD) into each folder of <dist>/system-apps,
from the user's own NAND (the emulator's). am reports it in GetProgramInfos, as the console does: the
HOME Menu compares it with the version list it downloads through SpotPass (tagaya, task mmVerDl) and,
with 0, takes the Internet Browser for out of date and asks for a system update instead of opening it.

    python tools/title_versions.py <dist> [--nand DIR]
"""
import argparse
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from extract_system_apps import TITLES  # noqa: E402

SIGNATURE = {0x10003: 0x240, 0x10004: 0x140, 0x10005: 0x80}


def version(tmd):
    d = tmd.read_bytes()
    body = SIGNATURE[struct.unpack_from('>I', d, 0)[0]]
    return struct.unpack_from('>H', d, body + 0x9C)[0]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('dist', type=Path)
    ap.add_argument('--nand', type=Path, default=TITLES, help="the NAND's title folder")
    a = ap.parse_args()
    written = 0
    for folder in sorted((a.dist / 'system-apps').glob('*')):
        tid = folder.name.lower()
        content = a.nand / tid[:8] / tid[8:] / 'content'
        tmd = next(content.glob('*.tmd'), None) if content.is_dir() else None
        if not tmd:
            continue
        (folder / 'version.txt').write_text(f'{version(tmd)}\n', encoding='ascii')
        written += 1
    print(f'title versions: {written}')


if __name__ == '__main__':
    main()
