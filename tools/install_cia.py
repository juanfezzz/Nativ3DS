"""Installs a .cia for the HOME Menu (HomeMenu3DS) in <dist>/nand/title/<title id>/, decrypted:

    content.cxi   the program (content 0), its NCCH without encryption: what is recompiled and run (home_menu/install_title.ps1)
    manual.cfa    its e-manual (content 1), if it has one: what the Instruction Manual opens
    dlp_child.cfa its download-play child (content 2), if it has one: the program it sends to consoles
                  without the game (dlp:SRVR in home_menu/download_play.cpp: <child id>.cia in its RomFS)
    ncch.bin      the NCCH header (the menu's list: id, product code, size)
    icon.bin      the SMDH (icon and names), banner.bin the CBMD (3D banner), from the ExeFS
    title.json    what was installed

An update (title 0004000e…, its game's id with 0e in the high word) goes next to its game, in
<dist>/nand/title/<game id>/: update.cxi (its program: the new code, and a RomFS with what changed) and
update.json. The game's module is rebuilt from the update's code (home_menu/install_title.ps1 leaves
native-update there), and only then runs with it (home_menu/module.cpp); installing the game again
keeps its update.

Encrypted CIAs are decrypted with the user's own keys (the emulator's aes_keys.txt; seeds from its
seeddb.bin): the title key from the ticket, the contents, then each NCCH (tools/ncch_crypto.py,
Windows' own AES). Nothing is downloaded. Contents are processed in pieces (games of several GB).

    python tools/install_cia.py <file.cia> [more.cia ...] [--dist DIR] [--keys FILE] [--seeds FILE]
    python tools/install_cia.py <title folder>/content/<id>.app   (an installed title's NCCH, or a .cxi)
    python tools/install_cia.py --remove <title id> [--dist DIR]
"""
import argparse
import json
import shutil
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ncch_crypto import DEFAULT_KEYS, DEFAULT_SEEDS, PIECE, Aes, Keys, decrypt_ncch_file, title_key  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
UPDATE_FILES = ('update.cxi', 'update.json', 'native-update')  # kept when the game is installed again


def update_of(title_id):
    """The game an update (category 000e) belongs to, or None."""
    return title_id & ~(0xFF << 32) if (title_id >> 32) & 0xFFFF == 0x000E else None
SIGNATURE = {0x10003: 0x240, 0x10004: 0x140, 0x10005: 0x80}  # whole signature block


def align(n, a=64):
    return (n + a - 1) // a * a


def parse(f):
    header = f.read(0x20)
    size, _, _, certs, ticket, tmd, meta, content = struct.unpack('<IHHIIIIQ', header)
    at_ticket = align(size) + align(certs)
    at_tmd = at_ticket + align(ticket)
    at_content = at_tmd + align(tmd)
    f.seek(at_ticket)
    ticket_data = f.read(ticket)
    f.seek(at_tmd)
    tmd_data = f.read(tmd)
    body = SIGNATURE[struct.unpack_from('>I', tmd_data, 0)[0]]
    title_id = struct.unpack_from('>Q', tmd_data, body + 0x4C)[0]
    version = struct.unpack_from('>H', tmd_data, body + 0x9C)[0]
    count = struct.unpack_from('>H', tmd_data, body + 0x9E)[0]
    chunks = body + 0xC4 + 64 * 0x24
    contents = []
    offset = at_content
    for i in range(count):
        cid, index, ctype, csize = struct.unpack_from('>IHHQ', tmd_data, chunks + i * 0x30)
        contents.append({'id': cid, 'index': index, 'encrypted': bool(ctype & 1), 'size': csize, 'offset': offset})
        offset += align(csize, 16)
    return title_id, version, ticket_data, contents


def copy_content(f, c, key, to):
    """Content c of the CIA into the file `to`, decrypted with the title key if it is encrypted."""
    aes = Aes(key) if c['encrypted'] else None
    iv = c['index'].to_bytes(2, 'big') + bytes(14)
    f.seek(c['offset'])
    left = c['size']
    with open(to, 'wb') as out:
        while left:
            data = f.read(min(PIECE, left))
            if not data:
                raise ValueError('the CIA is shorter than its TMD says')
            left -= len(data)
            if aes:
                data, iv = aes.cbc_decrypt(data, iv)
            out.write(data)


def exefs_file(ncch, name):
    with open(ncch, 'rb') as f:
        header = f.read(0x200)
        exefs = struct.unpack_from('<I', header, 0x1A0)[0] * 0x200
        if not exefs:
            return b''
        f.seek(exefs)
        table = f.read(0x200)
        for i in range(10):
            entry, off, size = struct.unpack_from('<8sII', table, i * 16)
            if entry.rstrip(b'\0').decode('ascii', 'replace') == name and size:
                f.seek(exefs + 0x200 + off)
                return f.read(size)
    return b''


def install_ncch(ncch, dist, keys):
    """An installed title's main content (the .app of a NAND or SD title folder) or a .cxi: an NCCH,
    installed as content 0."""
    with open(ncch, 'rb') as f:
        header = f.read(0x200)
    tid = f'{struct.unpack_from("<Q", header, 0x118)[0]:016x}'
    target = dist / 'nand' / 'title' / tid
    partial = target.with_name(tid + '.partial')
    shutil.rmtree(partial, ignore_errors=True)
    partial.mkdir(parents=True)
    with open(ncch, 'rb') as f, open(partial / 'content.cxi', 'wb') as out:
        shutil.copyfileobj(f, out, PIECE)
    with open(partial / 'content.cxi', 'r+b') as n:
        if keys:
            decrypt_ncch_file(n, keys)
        elif not header[0x18F] & 4:
            raise ValueError('the NCCH is encrypted: needs aes_keys.txt (--keys)')
    return partial, target, tid, 0, ['content.cxi']


def install(cia, dist, keys):
    with open(cia, 'rb') as f:
        if f.read(0x104)[0x100:0x104] == b'NCCH':
            partial, target, tid, version, done = install_ncch(cia, dist, keys)
            return finish(cia, partial, target, tid, version, done)
        f.seek(0)
        title_id, version, ticket, contents = parse(f)
        if update_of(title_id) is not None:
            return install_update(f, cia, dist, keys, title_id, version, ticket, contents)
        tid = f'{title_id:016x}'
        target = dist / 'nand' / 'title' / tid
        partial = target.with_name(tid + '.partial')
        shutil.rmtree(partial, ignore_errors=True)
        partial.mkdir(parents=True)
        key = None
        if any(c['encrypted'] for c in contents):
            if not keys:
                raise ValueError('encrypted CIA: needs aes_keys.txt (--keys)')
            key = title_key(ticket, keys)
        names = {0: 'content.cxi', 1: 'manual.cfa', 2: 'dlp_child.cfa'}
        done = []
        for c in contents:
            if c['index'] not in names:  # anything else: not used here
                continue
            decrypted_content(f, c, key, partial / names[c['index']], keys)
            done.append(names[c['index']])
    return finish(cia, partial, target, tid, version, done)


def decrypted_content(f, c, key, path, keys):
    copy_content(f, c, key, path)
    with open(path, 'r+b') as n:
        if n.read(0x104)[0x100:0x104] != b'NCCH':
            raise ValueError(f'content {c["index"]}: not an NCCH (wrong key?)')
        if keys:
            decrypt_ncch_file(n, keys)
        else:
            n.seek(0x18F)
            if not n.read(1)[0] & 4:
                raise ValueError(f'content {c["index"]} is encrypted: needs aes_keys.txt (--keys)')


def install_update(f, cia, dist, keys, title_id, version, ticket, contents):
    """An update: its program as update.cxi in its game's folder. The game's module was built from the
    old code: it is removed (if it isn't running) so that it is rebuilt from the update's."""
    game = f'{update_of(title_id):016x}'
    system = f'{update_of(title_id) | 0x10 << 32:016x}'  # or a built-in application's (cia_installer.h)
    of_system = not (dist / 'nand/title' / game / 'content.cxi').is_file() and (dist / 'system-apps' / system / 'ncch.bin').is_file()
    if of_system:
        game = system
        (dist / 'system-apps' / system / 'native-update').unlink(missing_ok=True)
    folder = dist / 'nand' / 'title' / game
    folder.mkdir(parents=True, exist_ok=True)
    program = next((c for c in contents if c['index'] == 0), None)
    if not program:
        raise ValueError('the update has no content 0')
    key = title_key(ticket, keys) if program['encrypted'] and keys else None
    if program['encrypted'] and not keys:
        raise ValueError('encrypted CIA: needs aes_keys.txt (--keys)')
    partial = folder / 'update.cxi.partial'
    decrypted_content(f, program, key, partial, keys)
    for name in ('native-update', 'update.cxi'):
        (folder / name).unlink(missing_ok=True)
    partial.rename(folder / 'update.cxi')
    module = dist / 'titles' / f'{game}.dll'
    stale = ''
    try:
        module.unlink(missing_ok=True)
    except OSError:
        stale = ' (its module is in use: rebuild it with install_title.ps1 once the game is closed)'
    info = {'title_id': f'{title_id:016x}', 'game': game, 'version': version, 'source': str(cia)}
    (folder / 'update.json').write_text(json.dumps(info, indent=2), encoding='utf-8')
    has_game = (folder / 'content.cxi').is_file()
    return {'title_id': game, 'name': f'update v{version} ({title_id:016x})' + stale +
            ('' if has_game else ': its game is not installed yet'), 'product_code': '', 'files': ['update.cxi']}


def finish(cia, partial, target, tid, version, done):
    program = partial / 'content.cxi'
    if not program.is_file():
        raise ValueError('the CIA has no content 0')
    with open(program, 'rb') as n:
        header = n.read(0x200)
    (partial / 'ncch.bin').write_bytes(header)
    icon, banner = exefs_file(program, 'icon'), exefs_file(program, 'banner')
    if icon:
        (partial / 'icon.bin').write_bytes(icon)
    if banner:
        (partial / 'banner.bin').write_bytes(banner)
    name = ''
    if len(icon) >= 0x36C0:  # the English short name
        name = icon[0x8 + 0x200:0x8 + 0x200 + 0x80].decode('utf-16le', 'replace').rstrip('\0')
    info = {'title_id': tid, 'version': version, 'name': name, 'source': str(cia), 'files': done,
            'product_code': header[0x150:0x160].rstrip(b'\0').decode('ascii', 'replace')}
    (partial / 'title.json').write_text(json.dumps(info, indent=2, ensure_ascii=False), encoding='utf-8')
    for name in UPDATE_FILES:  # its update stays
        if (target / name).is_file():
            shutil.copy2(target / name, partial / name)
    shutil.rmtree(target, ignore_errors=True)
    partial.rename(target)
    return info


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cia', nargs='*', type=Path)
    ap.add_argument('--dist', type=Path, default=ROOT / 'dist')
    ap.add_argument('--keys', type=Path, default=DEFAULT_KEYS, help="the emulator's aes_keys.txt")
    ap.add_argument('--seeds', type=Path, default=DEFAULT_SEEDS, help="the emulator's seeddb.bin")
    ap.add_argument('--remove', metavar='TITLE_ID')
    a = ap.parse_args()
    if a.remove:
        target = a.dist / 'nand' / 'title' / a.remove.lower()
        if not target.is_dir():
            sys.exit(f'{a.remove}: not installed')
        shutil.rmtree(target)
        print(f'{a.remove}: removed')
        return
    if not a.cia:
        ap.error('no .cia given')
    keys = Keys.load(a.keys, a.seeds) if a.keys and a.keys.is_file() else None
    failures = 0
    for cia in a.cia:
        try:
            info = install(cia, a.dist, keys)
            print(f'{info["title_id"]} {info["name"] or info["product_code"]}: installed ({", ".join(info["files"])})')
        except (ValueError, KeyError, OSError) as e:
            failures += 1
            print(f'{cia.name}: {e}')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
