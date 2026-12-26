"""Extracts the 3DS's built-in applications (title IDs 00040010xxxxxxxx) from the user's own NAND, as an
emulator keeps it, into system_dumps/system_apps/<title id>/: exheader.bin, exefs.bin,
romfs.bin, exefs/ (with icon = SMDH and banner = CBMD), romfs/; and writes
system_dumps/system_apps/index.json with what each title is and whether it could be extracted.

A NAND kept by an emulator holds its NCCHs encrypted, as the console does: they are decrypted first (tools/ncch_crypto.py, Windows' own AES) with the user's
own keys, the emulator's aes_keys.txt (--keys; by default AzaharPlus's). Nothing is downloaded. Or
give --decrypted a folder with decrypted copies of their main content, named with the title ID
(e.g. 0004001000021000.cxi).

    python tools/extract_system_apps.py [--nand DIR] [--keys FILE] [--decrypted DIR]
                                        [--out DIR]
"""
import argparse
import json
import os
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ncch_crypto import DEFAULT_KEYS, Keys, decrypt_ncch  # noqa: E402
from unpack import decompress, exefs_files, regions, romfs_files  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
TITLES = Path(os.environ.get('APPDATA', '')) / 'AzaharPlus/nand/00000000000000000000000000000000/title'
NAND = TITLES / '00040010'

# What the USA (and New 3DS) title IDs are, as the title databases list them
NAMES = {
    '00021000': 'System Settings', '00021100': 'Download Play', '00021200': 'Activity Log',
    '00021300': 'Health and Safety Information', '00021400': 'Nintendo 3DS Camera',
    '00021500': 'Nintendo 3DS Sound', '00021700': 'Mii Maker', '00021800': 'StreetPass Mii Plaza',
    '00021900': 'Nintendo eShop', '00021a00': 'System Transfer', '00021b00': 'Nintendo Zone',
    '00021d00': 'Face Raiders', '00021e00': 'AR Games', '00021f00': 'System Updater',
    '0002c000': 'Nintendo Network ID Settings',
    '20021300': 'Health and Safety Information (New 3DS)', '20021d00': 'Face Raiders (New 3DS)',
}


def tmd_contents(path):
    """(content id, index, type, size) of each content, from a TMD signed with RSA-2048 (the NAND's)."""
    d = path.read_bytes()
    sig = struct.unpack_from('>I', d, 0)[0]
    header = {0x10003: 0x240, 0x10004: 0x140, 0x10005: 0x80}.get(sig)
    if header is None:
        raise ValueError(f'{path}: unknown signature type {sig:#x}')
    count = struct.unpack_from('>H', d, header + 0x9E)[0]
    chunks = header + 0xC4 + 64 * 0x24
    out = []
    for i in range(count):
        cid, index, ctype, size = struct.unpack_from('>IHHQ', d, chunks + i * 0x30)
        out.append((cid, index, ctype, size))
    return out


def ncch_info(path):
    h = path.open('rb').read(0x200)
    if h[0x100:0x104] != b'NCCH':
        return None
    flags = h[0x188:0x190]
    return {
        'product_code': h[0x150:0x160].rstrip(b'\0').decode('ascii', 'replace'),
        'program_id': '%016x' % struct.unpack_from('<Q', h, 0x118)[0],
        'kind': 'cxi' if flags[5] & 2 else 'cfa',
        'encrypted': not flags[7] & 4,
        'keyslot': {0: '0x2C', 1: '0x25', 0x0A: '0x18', 0x0B: '0x1B'}.get(flags[3], '%#x method' % flags[3]),
    }


def extract(ncch, kind, target):
    """The parts of the decrypted NCCH (bytes), in the title's own folder (tools/unpack.py)."""
    if target.exists():
        shutil.rmtree(target)
    (target / 'exefs').mkdir(parents=True)
    (target / 'ncch_header.bin').write_bytes(ncch[:0x200])  # the HOME Menu's list: id, product code, size
    (exefs_at, exefs_size), (romfs_at, romfs_size) = regions(ncch)
    files = {}
    if kind == 'cxi':
        exheader, exefs = ncch[0x200:0xA00], ncch[exefs_at:exefs_at + exefs_size]
        (target / 'exheader.bin').write_bytes(exheader)
        (target / 'exefs.bin').write_bytes(exefs)
        firm = ncch[0x118:0x120][4:] == bytes.fromhex('38010400')  # a FIRM as .code, not a compressed program
        for name, data in exefs_files(exefs).items():
            if name == '.code' and exheader[0xD] & 1 and not firm:
                data = decompress(data)
            file = {'.code': 'code.bin', '.firm': 'code.bin', 'icon': 'icon.icn', 'banner': 'banner.bnr', 'logo': 'logo.darc.lz'}.get(name, name + '.bin')
            (target / 'exefs' / file).write_bytes(data)
            if name in ('icon', 'banner'):
                files[name] = f'exefs/{file}'
    if romfs_size:
        romfs = ncch[romfs_at:romfs_at + romfs_size]
        (target / 'romfs.bin').write_bytes(romfs)
        romfs_files(romfs, target / 'romfs')
    return files


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--nand', type=Path, help='the folder of one category (default: <AzaharPlus NAND>/title/<category>)')
    ap.add_argument('--category', default='00040010', help='the title ID high word: 00040010 applications, 00040030 applets')
    ap.add_argument('--only', nargs='*', help='low title IDs to extract (e.g. 00008a02); default: all')
    ap.add_argument('--keys', type=Path, default=DEFAULT_KEYS, help="the emulator's aes_keys.txt")
    ap.add_argument('--decrypted', type=Path, help='decrypted main contents named by title ID')
    ap.add_argument('--out', type=Path, default=ROOT / 'system_dumps/system_apps')
    ap.add_argument('--manuals', action='store_true',
                    help="only write each title's e-manual (content 1, decrypted) as <out>/<title id>/manual.cfa")
    a = ap.parse_args()
    a.nand = a.nand or TITLES / a.category
    if not a.nand.is_dir():
        sys.exit(f'{a.nand}: no such folder')
    keys = Keys.load(a.keys) if a.keys and a.keys.is_file() else None
    a.out.mkdir(parents=True, exist_ok=True)
    index = []
    only = {x.lower() for x in a.only} if a.only else None
    for title in sorted(p.name for p in a.nand.iterdir() if p.is_dir() and (not only or p.name.lower() in only)):
        tid = a.category + title
        entry = {'title_id': tid, 'name': NAMES.get(title.lower(), '')}
        index.append(entry)
        content = a.nand / title / 'content'
        tmd = next(content.glob('*.tmd'), None) if content.is_dir() else None
        if not tmd:
            entry['status'] = 'no TMD'
            continue
        if a.manuals:
            manual_id = next((cid for cid, i, _, _ in tmd_contents(tmd) if i == 1), None)
            app = content / f'{manual_id:08x}.app' if manual_id is not None else None
            if not app or not app.is_file():
                print(f'{tid}: no manual')
                continue
            info = ncch_info(app)
            if not info or (info['encrypted'] and not keys):
                print(f'{tid}: manual {app.name} not readable')
                continue
            ncch = decrypt_ncch(app.read_bytes(), keys) if info['encrypted'] else app.read_bytes()
            (a.out / tid).mkdir(parents=True, exist_ok=True)
            (a.out / tid / 'manual.cfa').write_bytes(ncch)
            print(f'{tid}: manual.cfa ({len(ncch)} bytes)')
            continue
        main_id = next((cid for cid, i, _, _ in tmd_contents(tmd) if i == 0), None)
        app = content / f'{main_id:08x}.app' if main_id is not None else None
        if not app or not app.is_file():
            entry['status'] = 'main content missing'
            continue
        info = ncch_info(app)
        if not info:
            entry['status'] = f'{app.name}: not an NCCH'
            continue
        entry.update(info, content=app.name, path=str(app))
        given = None
        if a.decrypted:
            given = next((p for ext in ('cxi', 'app', 'cfa') for p in [a.decrypted / f'{tid}.{ext}']
                          if p.is_file()), None)
        try:
            if given and not ncch_info(given)['encrypted']:
                ncch = given.read_bytes()
            elif not info['encrypted']:
                ncch = app.read_bytes()
            elif keys:
                ncch = decrypt_ncch(app.read_bytes(), keys)
            else:
                raise ValueError(f'encrypted (key slot {info["keyslot"]}): needs aes_keys.txt or a decrypted copy')
            entry['files'] = extract(ncch, info['kind'], a.out / tid)
            entry['status'] = 'extracted'
        except (ValueError, KeyError, OSError) as e:
            entry['status'] = f'failed: {e}'
        print(f'{tid} {entry["name"] or info["product_code"]}: {entry["status"]}')
    if a.manuals:
        return
    (a.out / 'index.json').write_text(json.dumps(index, indent=2), encoding='utf-8')
    done = sum(e.get('status') == 'extracted' for e in index)
    print(f'{done} of {len(index)} titles extracted; index: {a.out / "index.json"}')


if __name__ == '__main__':
    main()
