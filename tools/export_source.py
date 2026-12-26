"""The source code to publish, in a folder of its own and without this repository's history (it holds dumps' data):

    python tools/export_source.py <folder>

Everything Git knows here but what is personal, unfinished or Nintendo's; then it looks for whatever names this PC, the
user, their console or the console's keys, and stops if it finds any."""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WITHOUT = re.compile(r'CLAUDE\.md|home_menu/(android/|HomeMenu3DS\.ico|make_icon\.py)|tools/(discord_icons|check_lfcs|service_survey)\.py')


def secrets():
    """What must not be in it: (what it is, the bytes)."""
    found = [('the PC user in a path', slash + os.environ['USERNAME'].encode().lower()) for slash in (b'/', b'\\')]
    for key in ('user.email',):
        value = subprocess.run(['git', 'config', key], cwd=ROOT, capture_output=True).stdout.strip().lower()
        found += [('e-mail', value)] if value else []
    settings = ROOT / 'dist/userdata/settings.ini'
    if settings.exists():
        for name, value in re.findall(rb'(?m)^(console_serial|console_mac|discord_client_id)=(\S+)', settings.read_bytes()):
            found.append((name.decode(), value.lower()))
    for title, parts in (('0004013000003202', ((2708, 12), (2724, 8))), ('0004013000003802', ((96028, 32), (96088, 32)))):
        module = ROOT / f'system_dumps/sysmodules/{title}/exefs/code.bin'
        if module.exists():
            found += [('what a module says to its server', module.read_bytes()[at:at + n]) for at, n in parts]
    for file in (ROOT / 'system_dumps/identity').glob('*'):
        if file.is_file() and file.stat().st_size < 1 << 16 and file.suffix.lower() not in ('.txt', '.md'):
            data = file.read_bytes()
            for at in range(0, len(data) - 15, 16):  # any row of it, written as bytes or in hexadecimal
                if len(set(data[at:at + 16])) > 6 and b'Nintendo' not in data[at:at + 16]:
                    found += [(file.name, data[at:at + 16]), (file.name, data[at:at + 16].hex().encode())]
    for ini in (ROOT / 'dist/userdata').rglob('friends/*.ini'):
        for value in re.findall(rb'=(\w{8,})', ini.read_bytes()):
            found.append(('friends account', value.lower()))
    for emulator in ('AzaharPlus', 'Azahar'):
        keys = Path(os.environ.get('APPDATA', '')) / emulator / 'sysdata/aes_keys.txt'
        if keys.exists():
            found += [('a key of aes_keys.txt', k.lower()) for k in re.findall(rb'=\s*([0-9A-Fa-f]{32,})', keys.read_bytes())]
    return found


def main():
    to = Path(sys.argv[1]).resolve()
    names = subprocess.run(['git', 'ls-files', '-co', '--exclude-standard', '-z'], cwd=ROOT, capture_output=True, check=True).stdout.decode('utf-8').split('\0')
    names = [n for n in names if n and not WITHOUT.match(n) and (ROOT / n).is_file()]
    looking, bad = secrets(), []
    for name in names:
        data = (ROOT / name).read_bytes()
        low, tight = data.lower(), re.sub(rb'0x|[\s,]', b'', data.lower())
        bad += sorted({f'{name}: {what}' for what, s in looking if s in low or s in data or len(s) > 24 and s in tight})
        if data[0x100:0x104] in (b'NCCH', b'NCSD') or data[:4] in (b'CWAV', b'CFNT', b'CGFX', b'darc'):
            bad.append(f"{name}: one of the console's files")
    if bad:
        sys.exit('\n'.join(bad) + '\nNothing was written.')
    kept = set()
    for name in names:
        out = to / name
        out.parent.mkdir(parents=True, exist_ok=True)
        data = (ROOT / name).read_bytes()
        kept.add(out)
        if not out.exists() or out.read_bytes() != data:
            out.write_bytes(data)
    gone = [f for f in to.rglob('*') if f.is_file() and '.git' not in f.relative_to(to).parts and f not in kept]
    print(f'{len(names)} files, {sum(f.stat().st_size for f in kept) / 1e6:.1f} MB in {to}; {len(looking)} things looked for, none there')
    for f in gone:
        print(f'no longer here: {f.relative_to(to)}')


if __name__ == '__main__':
    main()
