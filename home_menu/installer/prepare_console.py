"""What the installer runs once its files are in place (<install>/kit, this is kit/home_menu/installer): from the files
of the user's own console to the HOME Menu and its programs, native, in <install>. Nothing is downloaded.

    python prepare_console.py console --titles <nand>/title [--keys aes_keys.txt] [--seeds seeddb.bin] [--language 0-3]
    python prepare_console.py configure      only CMake, for install_title.ps1

It writes how far it is, a line each time: "@ <0 to 1000> <seconds left, or -1> <step>". What was already done stays done
when it is started again. Whatever goes wrong ends in "! <reason>" (files, region, keys, space, or build) and exit code 1.
"""
import argparse
import concurrent.futures
import ctypes
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

KIT = Path(__file__).resolve().parents[2]
DIST = KIT.parent
sys.path[:0] = [str(KIT / 'tools'), str(KIT / 'home_menu')]

MENU, MANUAL = '0004003000008f02', '0004003000009202'  # the American console's: the one this knows
APPLETS = ['0004003000009302', '0004003000009602', '0004003000009702', '000400300000bd02', '000400300000c802', '000400300000c502',
           '0004003000009002', '0004003000009402', '000400300000c902', '000400300000cb02', '000400300000cc02', '000400300000ce02',
           '000400300000cd02', '000400300000f602', '0004003000008b02', '0004003000009e02']
ONLY_MANUALS = ['000400102002cf00', '000400102002d100', '000400102002d300', '000400102002d500']
FBI = '000400000f800100'
SD_CARD = '0004001020024100'  # microSD management, which a New 3DS' System Settings opens
QUIET = {'creationflags': 0x08000000 | 0x00004000}  # no window, below normal priority

told, telling = (-1, ''), threading.Lock()
sys.stdout.reconfigure(encoding='utf-8', errors='replace')  # to the installer, whatever this Windows' alphabet
sys.stderr.reconfigure(encoding='utf-8', errors='replace')


class Stop(Exception):
    pass


def tell(done, left, step):
    """done: 0 to 1; it never goes back."""
    global told
    with telling:
        done = max(told[0], int(done * 1000))
        told = (done, step)
        print(f'@ {done} {int(left)} {step}', flush=True)


def run(*command, why='build', log=None):
    done = subprocess.run([str(c) for c in command], cwd=KIT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8',
                          errors='replace', stdin=subprocess.DEVNULL, **QUIET)
    print(done.stdout, end='', flush=True)
    if done.returncode:
        raise Stop(why)


def python(script, *args, **more):
    run(sys.executable, script, *args, **more)


def environment():
    for name in ('INCLUDE', 'LIB', 'LIBPATH', 'CC', 'CXX', 'CFLAGS', 'CXXFLAGS', 'LDFLAGS', 'CMAKE_TOOLCHAIN_FILE', 'PYTHONPATH', 'PYTHONHOME'):
        os.environ.pop(name, None)
    tools = KIT / 'build/p'
    os.environ['PATH'] = ';'.join(str(tools / f) for f in ('python', 'llvm/bin', 'ninja', 'cmake/bin')) + ';' + os.environ.get('PATH', '')
    os.environ['PYTHONIOENCODING'] = 'utf-8'


def jobs(each=1 << 30):
    """How many compilers at once: the processors, and what the free memory allows."""
    class Memory(ctypes.Structure):
        _fields_ = [('size', ctypes.c_ulong), ('load', ctypes.c_ulong)] + [(n, ctypes.c_ulonglong) for n in ('total', 'free', 'a', 'b', 'c', 'd', 'e')]
    m = Memory()
    m.size = ctypes.sizeof(m)
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
    return max(1, min(os.cpu_count() or 2, int((m.free - (1 << 30)) // each)))


def configure():
    build = KIT / 'build/home-menu'
    cache = build / 'CMakeCache.txt'
    if cache.exists():
        home = re.search(r'^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$', cache.read_text(encoding='utf-8', errors='replace'), re.M)
        if not home or Path(home[1]) != KIT:  # the folder was moved
            shutil.rmtree(build)
    root = (KIT / 'build/p').as_posix()
    run('cmake', '-S', '.', '-B', 'build/home-menu', '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', f'-DCMAKE_MAKE_PROGRAM={root}/ninja/ninja.exe',
        f'-DCMAKE_C_COMPILER={root}/llvm/bin/x86_64-w64-mingw32-clang.exe', f'-DCMAKE_CXX_COMPILER={root}/llvm/bin/x86_64-w64-mingw32-clang++.exe')


# --- 1. the console's files

def extract(titles, keys):
    """system_dumps, as the source tree has it (tools/extract_system_apps.py, extract_system_data.py)."""
    dumps = KIT / 'system_dumps'
    if (dumps / 'ready.txt').exists():
        return
    if not list((titles / '00040030' / MENU[8:] / 'content').glob('*.app')):
        raise Stop('region')
    given = ['--keys', keys] if keys else ['--keys', 'none']

    def apps(category, folder, only=None, manuals=False):
        python('tools/extract_system_apps.py', '--nand', titles / category, '--category', category, *given, '--out', dumps / folder,
               *(['--only', *only] if only else []), *(['--manuals'] if manuals else []), why='files')
    there = {p.name.lower() for p in (titles / '00040010').iterdir()} if (titles / '00040010').is_dir() else set()
    wanted = sorted(t for t in there if t.startswith('0002') or '00040010' + t == SD_CARD or '00040010' + t in ONLY_MANUALS)
    applets = [a[8:] for a in [MENU, MANUAL] + APPLETS if (titles / '00040030' / a[8:]).is_dir()]
    work = [lambda: apps('00040030', 'applets', applets), lambda: apps('00040010', 'system_apps', wanted),
            lambda: python('tools/extract_system_data.py', '--nand', titles, *given, '--out', dumps / 'system_data', why='files')]
    # the DS system's own menu (the dialog HOME shows in a DS game), and the modules of download play, friends and accounts
    for category, low, folder in (('00040138', '00000102', 'firm'), ('00040130', '00002802 00003202 00003802', 'sysmodules')):
        there_too = [t for t in low.split() if (titles / category / t).is_dir()]
        if there_too:
            work.append(lambda category=category, low=there_too, folder=folder: apps(category, folder, low))
    with concurrent.futures.ThreadPoolExecutor(3) as pool:
        for i, done in enumerate(concurrent.futures.as_completed([pool.submit(w) for w in work])):
            done.result()
            tell(0.01 + 0.03 * (i + 1) / len(work), -1, 'files')
    apps('00040010', 'system_apps', wanted, True)
    apps('00040030', 'applets', applets, True)
    index = json.loads((dumps / 'applets/index.json').read_text(encoding='utf-8'))
    for title, folder in ((MENU, 'home_menu'), (MANUAL, 'manual_applet')):
        if not (dumps / 'applets' / title / 'exefs/code.bin').exists():
            encrypted = any(e['title_id'] == title and 'encrypted' in e.get('status', '') or 'aes_keys' in e.get('status', '') for e in index)
            raise Stop('keys' if encrypted else 'files')
        if (dumps / folder).exists():
            shutil.rmtree(dumps / folder)
        (dumps / 'applets' / title).rename(dumps / folder)
    (dumps / 'index.json').write_text(json.dumps([e for e in index if e['title_id'] in (MENU, MANUAL)]), encoding='utf-8')
    from unpack import regions, romfs_files
    for title in ('0004001b00018202', '0004009b00014002'):  # NNID Settings' WebKit, the shared font
        cfa = dumps / f'system_data/{title}.cfa'
        if cfa.exists():
            data = cfa.read_bytes()
            at, size = regions(data)[1]
            romfs_files(data[at:at + size], dumps / f'system_data/x_{title}/romfs')
    # what the console's modules say they are to their servers (act_server.cpp, friends.cpp)
    for title, name, parts in (('0004013000003802', 'act.txt', ((96028, 32), (96088, 32))), ('0004013000003202', 'friends.txt', ((2708, 12), (2724, 8)))):
        module = dumps / f'sysmodules/{title}/exefs/code.bin'
        if module.exists():
            data = module.read_bytes()
            (DIST / 'keys').mkdir(exist_ok=True)
            (DIST / 'keys' / name).write_bytes(b''.join(data[at:at + n] for at, n in parts))
    (dumps / 'ready.txt').write_text('1')


def icon(folder):
    file = next((folder / 'exefs').glob('icon*'), None)
    return file if file and file.stat().st_size >= 0x36C0 else None


def programs():
    """(kind, title) of everything that becomes native, the menu first."""
    dumps = KIT / 'system_dumps'
    out = [('menu', MENU), ('manual', MANUAL)]
    out += [('applet', a) for a in APPLETS if (dumps / 'applets' / a / 'exheader.bin').exists()]
    out += [('app', p.name) for p in sorted((dumps / 'system_apps').iterdir()) if (p.name.startswith('000400100002') or p.name == SD_CARD) and icon(p)]
    return out


def lists(titles):
    """What the menu lists of each of the console's titles, and the files its programs read."""
    dumps, to = KIT / 'system_dumps', DIST / 'system-apps'
    for source in [*(dumps / 'system_apps').iterdir(), *(dumps / 'applets').iterdir()]:
        applet = source.parent.name == 'applets'  # those of the library have no icon, and are listed too
        if not source.is_dir() or not (source / 'ncch_header.bin').exists() or not (applet or icon(source)) or source.name in ('00040030' + MENU[8:], MANUAL):
            continue
        folder = to / source.name
        folder.mkdir(parents=True, exist_ok=True)
        for file, name in ((source / 'ncch_header.bin', 'ncch.bin'), (icon(source), 'icon.bin'), (source / 'exefs/banner.bnr', 'banner.bin'),
                           (source / 'manual.cfa', 'manual.cfa')):
            if file and file.exists():
                shutil.copyfile(file, folder / name)
        app = KIT / f'extracted/applets/{source.name}.cxi'
        if app.exists():  # the header with its crypto flags as they are in the assembled one
            with app.open('rb') as f:
                (folder / 'ncch.bin').write_bytes(f.read(0x200))
    (DIST / 'system-data').mkdir(exist_ok=True)
    for cfa in (dumps / 'system_data').glob('*.cfa'):
        shutil.copyfile(cfa, DIST / 'system-data' / cfa.name)
    for program in titles.glob('00048005/*/content/*.app'):  # the console's own DS programs
        folder = to / f'00048005{program.parent.parent.name}'
        folder.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(program, folder / 'content.dsi')
    python('tools/title_versions.py', DIST, '--nand', titles)


def small_things(keys):
    dumps = KIT / 'system_dumps'
    font = dumps / 'system_data/x_0004009b00014002/romfs/cbf_std.bcfnt.lz'
    if font.exists() and not (DIST / 'home-menu-font.bcfnt').exists():
        python('home_menu/make_font.py', font, DIST / 'home-menu-font.bcfnt')
    # neither stops the console: without them, a plain dialog, and stereo
    for made, command in (
            (DIST / 'dsp-surround.bin', [KIT / 'bin/SurroundFilter.exe', dumps / 'home_menu/exefs/code.bin', DIST / 'dsp-surround.bin']),
            (DIST / 'ds-dialog/sound-home.wav', [sys.executable, 'home_menu/make_ds_dialog.py', dumps / 'firm/0004013800000102/exefs/code.bin', DIST / 'ds-dialog']),
            (DIST / 'identity/ctr-common-1-key.der', [sys.executable, 'tools/extract_clcert.py', '--cfa', dumps / 'system_data/0004001b00010002.cfa',
                                                      '--keys', keys or 'none', '--out', DIST / 'identity'])):
        if not made.exists():
            made.parent.mkdir(parents=True, exist_ok=True)
            try:
                run(*command)
            except Stop:
                print(f'without {made.name}')


# --- 2 and 3. C, and from it the programs

def convert(all_of_them, start, end):
    ready = KIT / 'build/converted'
    ready.mkdir(parents=True, exist_ok=True)
    size = {p: (KIT / 'system_dumps' / {'menu': 'home_menu', 'manual': 'manual_applet', 'applet': f'applets/{p[1]}', 'app': f'system_apps/{p[1]}'}[p[0]]
                / 'exefs/code.bin').stat().st_size for p in all_of_them}
    browser = '0004003000009402'  # those with WebKit
    size = {p: s * (4 if p[1] in (browser, '000400100002c000') else 1) for p, s in size.items()}
    pending = sorted((p for p in all_of_them if not (ready / p[1]).exists()), key=lambda p: -size[p])
    done, total, began = sum(size.values()) - sum(size[p] for p in pending), sum(size.values()), time.time()
    first = done

    def one(p):
        python('home_menu/convert.py', p[0], *([] if p[0] in ('menu', 'manual') else [p[1]]), *([DIST] if p[0] == 'app' else []))
        (ready / p[1]).write_text('1')
        return p
    with concurrent.futures.ThreadPoolExecutor(max(1, min(jobs(3 << 29), (os.cpu_count() or 2) * 2 // 3))) as pool:
        for finished in concurrent.futures.as_completed([pool.submit(one, p) for p in pending]):
            done += size[finished.result()]
            tell(start + (end - start) * done / total, -1, 'convert')


def folder_of(p):
    return {'menu': 'generated/home-menu', 'manual': 'generated/manual-applet'}.get(p[0], f'generated/{p[0]}s/{p[1]}'.replace('apps/', 'titles/'))


def target_of(p):
    return {'menu': 'HomeMenuCore', 'manual': 'ManualApplet', 'applet': f'applet_{p[1]}', 'app': f'title_{p[1]}'}[p[0]]


def compile_all(all_of_them, start, end):
    built = KIT / 'build/home-menu/home_menu'
    ready = KIT / 'build/compiled'
    ready.mkdir(parents=True, exist_ok=True)
    pending = [p for p in all_of_them if not (ready / p[1]).exists()]
    if not pending:
        return
    configure()
    size = {}
    for p in pending:
        for f in (KIT / folder_of(p)).iterdir():
            if f.suffix in ('.c', '.cpp'):
                size[f'{p[1] if p[0] in ("app", "applet") else folder_of(p).split("/")[1]}/{f.name}'] = f.stat().st_size
    total, done, began, left = sum(size.values()) or 1, 0, time.time(), -1
    at_a_time = jobs()
    print(f'compiling {total / 1e6:.0f} MB of C, {at_a_time} at a time', flush=True)
    # it says each file as it ends; a target at a time would leave processors idle at its end
    ninja = subprocess.Popen([str(KIT / 'build/p/ninja/ninja.exe'), '-C', 'build/home-menu', '-j', str(at_a_time), *map(target_of, pending)], cwd=KIT,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, text=True, encoding='utf-8', errors='replace', **QUIET)
    for line in ninja.stdout:
        print(line, end='', flush=True)
        m = re.search(r'generated/(?:titles/|applets/)?([^/]+/[^/]+?\.c(?:pp)?)\.obj', line)
        if m and m[1] in size:
            done += size.pop(m[1])
            spent = time.time() - began
            if spent > 20:
                left = spent / done * (total - done) + 60
            tell(start + (end - start) * done / total, left, 'compile')
    if ninja.wait():
        raise Stop('space' if shutil.disk_usage(KIT).free < 200 << 20 else 'build')
    for folder in ('titles', 'applets'):
        (DIST / folder).mkdir(exist_ok=True)
    for p in pending:
        if p[0] in ('menu', 'manual'):
            shutil.copyfile(built / f'{target_of(p)}.dll', DIST / f'{target_of(p)}.dll')
            name = {'menu': 'home-menu', 'manual': 'manual-applet'}[p[0]]
            shutil.copyfile(KIT / f'extracted/{name}.cxi', DIST / f'{name}.cxi')
        elif p[0] == 'applet':
            shutil.copyfile(built / f'{p[1]}.dll', DIST / f'applets/{p[1]}.dll')
            shutil.copyfile(KIT / f'extracted/applets/{p[1]}.cxi', DIST / f'applets/{p[1]}.cxi')
        else:
            shutil.copyfile(built / f'{p[1]}.dll', DIST / f'titles/{p[1]}.dll')
        (ready / p[1]).write_text('1')


def identity(keys):
    """The user's own console's, if the installer was given it (work.h): decrypted here, and nowhere else."""
    folder = DIST / 'identity'
    for made, script, source in (('otp.bin', 'decrypt_otp.py', 'otp.mem'), ('ctcert.bin', 'ctcert.py', 'otp.bin')):
        if (folder / source).exists() and not (folder / made).exists() and keys:
            try:
                python(f'tools/{script}', folder / source, '--keys', keys)
            except Stop:
                print(f'without {made}')
    mac = folder / 'mac.txt'
    if mac.exists():
        return re.sub('[^0-9a-f]', '', mac.read_text(errors='replace').lower())[:12]


def fbi():
    if (DIST / f'titles/{FBI}.dll').exists():
        return
    run(DIST / 'InstallCia.exe', KIT / 'bin/FBI.cia', '--dist', DIST)
    run('powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', KIT / 'home_menu/install_title.ps1', FBI, '-SkipInstall')


def clean():
    """What only preparing needed: the C and its objects (gigabytes), and the copies it was made from."""
    for folder in ('generated', 'extracted', 'build/cro', 'build/titles', 'build/home-menu'):
        shutil.rmtree(KIT / folder, ignore_errors=True)
    dumps = KIT / 'system_dumps'
    for folder in ('firm', 'home_menu', 'manual_applet', 'applets', 'system_data/x_0004009b00014002'):
        shutil.rmtree(dumps / folder, ignore_errors=True)
    for cfa in (dumps / 'system_data').glob('*.cfa'):  # they are in <dist>/system-data
        cfa.unlink()
    for title in (dumps / 'system_apps').iterdir():  # what recompiling one of them again needs
        if title.is_dir() and title.name in ONLY_MANUALS:
            shutil.rmtree(title, ignore_errors=True)


def console(a):
    a.titles = a.titles.resolve()
    if a.keys and a.keys.is_file():
        (DIST / 'keys').mkdir(exist_ok=True)
        for file, name in ((a.keys, 'aes_keys.txt'), (a.seeds, 'seeddb.bin')):
            if file and file.is_file() and file.resolve() != (DIST / 'keys' / name).resolve():
                shutil.copyfile(file, DIST / 'keys' / name)
        a.keys = DIST / 'keys/aes_keys.txt'
    else:
        a.keys = None
    tell(0, -1, 'files')
    extract(a.titles, a.keys)
    everything = programs()
    convert(everything, 0.05, 0.22)
    small_things(a.keys)
    lists(a.titles)
    compile_all(everything, 0.23, 0.95)
    tell(0.95, 60, 'fbi')
    fbi()
    tell(0.99, 5, 'finish')
    settings = DIST / 'userdata/settings.ini'
    if not settings.exists():
        settings.parent.mkdir(exist_ok=True)
        settings.write_text(f'language={[5, 1, 2, 9][a.language]}\n', encoding='utf-8')
    mac = identity(a.keys)
    if mac and 'console_mac=' not in settings.read_text(encoding='utf-8'):
        with settings.open('a', encoding='utf-8') as f:
            f.write(f'console_mac={mac}\n')
    for folder in ('cias', '3ds', 'roms/nds', 'luma/titles', 'luma/plugins'):
        (DIST / 'sdmc' / folder).mkdir(parents=True, exist_ok=True)
    clean()
    (KIT / 'ready.txt').write_text('1')
    tell(1, 0, 'finish')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('what', choices=['console', 'configure'])
    ap.add_argument('--titles', type=Path)
    ap.add_argument('--keys', type=Path)
    ap.add_argument('--seeds', type=Path)
    ap.add_argument('--language', type=int, default=1, help='0 Spanish, 1 English, 2 French, 3 Portuguese')
    a = ap.parse_args()
    if not (KIT / 'kit.txt').exists():
        sys.exit('this is for an installed copy: the source tree has home_menu/build.ps1')
    environment()
    os.chdir(KIT)
    try:
        configure() if a.what == 'configure' else console(a)
    except Stop as e:
        print(f'! {e}', flush=True)
        sys.exit(1)
    except OSError as e:
        print(f'{e}\n! {"space" if getattr(e, "winerror", 0) in (39, 112) or e.errno == 28 else "build"}', flush=True)
        sys.exit(1)


if __name__ == '__main__':
    main()
