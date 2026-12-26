"""Turns one of the console's own programs into C, ready to compile, from its decrypted copy in system_dumps.

    python home_menu/convert.py menu | manual | applet <title id> | app <title id> [<dist>]

menu and manual: the HOME Menu and the Instruction Manual, with their own recompiler (generated/home-menu,
generated/manual-applet). applet: one of the menu's (generated/applets/<id>). app: a built-in application, as
install_title.ps1 -SystemApp does (generated/titles/<id>, and what the menu lists of it in <dist>/system-apps).
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def run(*command, **more):
    subprocess.run([str(c) for c in command], cwd=ROOT, check=True, **more)


def python(script, *args, **more):
    run(sys.executable, script, *args, **more)


def fresh(folder):
    folder = ROOT / folder
    if folder.exists():
        shutil.rmtree(folder)
    folder.mkdir(parents=True)
    return folder


def base(dump, name, title, out):
    """The menu and the manual: upstream's recompiler with real ldrex/strex."""
    python('home_menu/make_cxi.py', dump, f'extracted/{name}.cxi', f'extracted/{name}', '--title', title)
    if name == 'home-menu':  # its own dialog shows how a title is prepared (home_menu/title_dialog.cpp)
        python('home_menu/patch_code.py', f'extracted/{name}/code.bin', 'home_menu/patches/home-menu.txt')
    fresh(out)
    run(ROOT / 'build/tools/recomp-home.exe', 'emit', f'extracted/{name}', out)
    if name == 'home-menu':
        python('home_menu/menu_hooks.py', out)


def emit(x, out, entries, crs):
    """The installed titles' recompiler, with what only running or its tables tell."""
    python('home_menu/exceptions.py', 'pads', x, x / 'pads.txt')
    entries = [e for e in entries if e.exists()] + [x / 'pads.txt']
    if crs.exists():  # what the program exports to its CRO modules
        python('home_menu/cro.py', 'exports', crs, x / 'crs-exports.txt')
        entries.append(x / 'crs-exports.txt')
    run(ROOT / 'build/tools/recomp-titles.exe', 'emit', x, out,
        env={**os.environ, 'RECOMP_EXTRA_ENTRIES': ';'.join(map(str, entries)), 'RECOMP_RETURNING': str(x / 'pads-returning.txt')})
    python('home_menu/coroutines.py', x / 'code.bin', out)
    python('home_menu/exceptions.py', 'wrap', x, out)


def modules(title, romfs, out, with_address):
    """Its CRO modules (the Browser's WebKit), at the addresses ldr:ro maps them at (home_menu/cro_layout)."""
    layout = ROOT / f'home_menu/cro_layout/{title}.txt'
    if not layout.exists():
        return
    listed = []
    for line in layout.read_text(encoding='utf-8').splitlines():
        parts = line.split('#')[0].split()
        if len(parts) != 2 or parts[0].startswith('*'):
            continue
        file, address = parts[0], parts[1].lower().removeprefix('0x')
        name = Path(file).stem + (f'_{address}' if with_address else '')
        listed.append(f'{name}|{address}|{file if file.startswith("system_dumps/") else f"{romfs}/{file}"}|none')
    if listed:
        work = fresh(f'build/cro/{title}')
        (work / 'modules.txt').write_text('\n'.join(listed), encoding='utf-8')
        python('home_menu/cro.py', 'recompile', work / 'modules.txt', work, out)


def applet(title):
    dump, x, out = ROOT / f'system_dumps/applets/{title}', ROOT / f'extracted/applets/{title}', f'generated/applets/{title}'
    python('home_menu/make_cxi.py', dump, f'extracted/applets/{title}.cxi', x, '--title', title)
    patches = ROOT / f'home_menu/patches/{title}.txt'  # "<address> <old> <new>" a line
    if patches.exists():
        python('home_menu/patch_code.py', x / 'code.bin', patches)
    fresh(out)
    emit(x, out, [ROOT / f'home_menu/entries/{title}.txt'], dump / 'romfs/cro/static.crs')
    modules(title, f'system_dumps/applets/{title}/romfs', out, False)


def app(title, dist):
    dump, work = ROOT / f'system_dumps/system_apps/{title}', fresh(f'build/titles/{title}')
    folder = dist / 'system-apps' / title
    folder.mkdir(parents=True, exist_ok=True)
    x, generated = work / 'x', work / 'generated'
    python('home_menu/make_cxi.py', dump, folder / 'content.cxi', x, '--title', title)
    fresh(generated)
    crs = dump / 'romfs/cro/static.crs'
    if crs.exists():  # as it opens it, else it would be taken for a new one and recompiled (home_menu/module.cpp)
        shutil.copyfile(crs, folder / 'static.crs')
    emit(x, generated, [folder / 'entries.txt', ROOT / f'home_menu/entries/{title}.txt'], crs)
    modules(title, f'system_dumps/system_apps/{title}/romfs', generated, True)
    if title == '0004001000021000':  # the port's options inside Settings (settings_port.py)
        python('home_menu/settings_port.py', 'hooks', generated)
        python('home_menu/settings_port.py', 'romfs', dump / 'romfs', folder / 'port-romfs')
    python('home_menu/sync_tree.py', generated, f'generated/titles/{title}', '--own-declarations')
    shutil.rmtree(generated)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    kind, rest = sys.argv[1], sys.argv[2:]
    if kind == 'menu':
        base('system_dumps/home_menu', 'home-menu', 'home-menu', 'generated/home-menu')
    elif kind == 'manual':
        base('system_dumps/manual_applet', 'manual-applet', 'manual-applet', 'generated/manual-applet')
    elif kind == 'applet' and rest:
        applet(rest[0].lower())
    elif kind == 'app' and rest:
        app(rest[0].lower(), Path(rest[1]).resolve() if len(rest) > 1 else ROOT / 'dist')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    try:
        main()
    except subprocess.CalledProcessError as e:
        sys.exit(f'{sys.argv[1:]}: {" ".join(map(str, e.cmd[:4]))} failed ({e.returncode})')
