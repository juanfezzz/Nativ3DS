"""The console's system data archives (title categories 0004001b, 0004009b and 000400db: the Mii
resources, the bad word list, the shared fonts, certificates...) from the user's own NAND, decrypted.

The built-in applications open them through the NCCH archive (0x2345678A) and read their RomFS: Mii
Maker stops at once without its Mii resources (0004009b00010202). Like tools/extract_system_apps.py
it reads the emulator's NAND the user already has, and decrypts with the user's own aes_keys.txt
(tools/ncch_crypto.py); nothing is downloaded and no key is kept here.

    python tools/extract_system_data.py [--nand <...>/title] [--keys aes_keys.txt] [--out system_dumps/system_data]

Writes <out>/<title id>.cfa (the main content, decrypted: the NoCrypto flag set) and <out>/index.json.
home_menu/build.ps1 copies them to <dist>/system-data/, where the HOME Menu's runtime serves them.
"""
import argparse
import json
import os
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from extract_system_apps import ncch_info, tmd_contents  # noqa: E402
from ncch_crypto import DEFAULT_KEYS, Keys, decrypt_ncch  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
NAND = Path(os.environ.get('APPDATA', '')) / 'AzaharPlus/nand/00000000000000000000000000000000/title'
CATEGORIES = ('0004001b', '0004009b', '000400db')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--nand', type=Path, default=NAND, help="the NAND's title folder")
    ap.add_argument('--keys', type=Path, default=DEFAULT_KEYS, help="the emulator's aes_keys.txt")
    ap.add_argument('--out', type=Path, default=ROOT / 'system_dumps/system_data')
    ap.add_argument('--only', nargs='*', help='title IDs to extract; default: all')
    a = ap.parse_args()
    if not a.nand.is_dir():
        sys.exit(f'{a.nand}: no such folder')
    keys = Keys.load(a.keys) if a.keys and a.keys.is_file() else None
    a.out.mkdir(parents=True, exist_ok=True)
    index = []
    for category in CATEGORIES:
        folder = a.nand / category
        if not folder.is_dir():
            continue
        for title in sorted(p.name for p in folder.iterdir() if p.is_dir()):
            tid = (category + title).lower()
            if a.only and tid not in a.only:
                continue
            entry = {'title_id': tid}
            index.append(entry)
            content = folder / title / 'content'
            tmd = next(content.glob('*.tmd'), None) if content.is_dir() else None
            main_id = next((cid for cid, i, _, _ in tmd_contents(tmd) if i == 0), None) if tmd else None
            app = content / f'{main_id:08x}.app' if main_id is not None else None
            info = ncch_info(app) if app and app.is_file() else None
            if not info:
                entry['status'] = 'no main content'
            elif info['encrypted'] and not keys:
                entry['status'] = f'encrypted (key slot {info["keyslot"]}): needs aes_keys.txt'
            else:
                try:
                    data = decrypt_ncch(app.read_bytes(), keys) if info['encrypted'] else app.read_bytes()
                    if struct.unpack_from('<Q', data, 0x118)[0] != int(tid, 16):
                        raise ValueError('its NCCH is another title')
                    (a.out / f'{tid}.cfa').write_bytes(data)
                    entry.update(product_code=info['product_code'], size=len(data), status='extracted')
                except (ValueError, KeyError, OSError) as e:
                    entry['status'] = f'failed: {e}'
            print(f'{tid} {entry.get("product_code", "")}: {entry["status"]}')
    (a.out / 'index.json').write_text(json.dumps(index, indent=2), encoding='utf-8')
    done = sum(e.get('status') == 'extracted' for e in index)
    print(f'{done} of {len(index)} system data archives extracted; index: {a.out / "index.json"}')


if __name__ == '__main__':
    main()
