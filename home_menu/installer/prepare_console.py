"""What the installer runs once its files are in place (<install>/kit, this is kit/home_menu/installer): from the files
of the user's own console to the HOME Menu and its programs, native, in <install>. Nothing is downloaded.

    python prepare_console.py console --titles <nand>/title [--keys aes_keys.txt] [--seeds seeddb.bin] [--language 0-3]
    python prepare_console.py configure      only CMake, for install_title.ps1
    python prepare_console.py rest           the programs that console left for later (LATER), in the background
    python prepare_console.py applet <id>    one of its applets, as install_title.ps1 does an application

The console opens once the menu, its Settings and the applets everything uses are native. The rest goes on by itself
while it is used (host_main.cpp starts it, while kit/pending.txt is there), one at a time, stops while something is
played, and gives way to whatever the user opens or installs (native_build.h).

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
LATER = ['0004001000021700', '0004001000021400', '0004001000021500', '0004003000009e02', '000400300000cb02', '000400300000cc02', '0004001000021800',
         '0004001000021200', '0004001000021300', '0004001000021100', '0004003000009402', '0004001000021900', '0004001000021e00', '0004001000021d00',
         '000400300000ce02', '000400300000f602', '000400300000cd02', '000400300000bd02', '0004003000008b02', '0004001000021b00', '0004001000021a00',
         '0004001020024100', '000400100002c000']  # what is opened first, first; the applications not here, at the end
AT_ONCE = ['0004001000021000']  # the only application needed from the start: System Settings (the first setup)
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
            tell(0.01 + 0.09 * (i + 1) / len(work), -1, 'files')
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


def header(applet):
    app = KIT / f'extracted/applets/{applet}.cxi'
    if app.exists():  # its header with the crypto flags as they are in the assembled one
        with app.open('rb') as f:
            (DIST / f'system-apps/{applet}/ncch.bin').write_bytes(f.read(0x200))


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
        header(source.name)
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
    if not (DIST / 'preparing-dialog/screens.txt').exists(): # the menu's dialog, for the notice while a program is prepared
        python('home_menu/installer/looks.py', '--dialog', dumps / 'home_menu/romfs', '--font', DIST / 'home-menu-font.bcfnt', '--out', DIST / 'preparing-dialog')
    if not (DIST / 'launcher/screens.txt').exists(): # the launcher's pieces
        python('home_menu/installer/looks.py', '--launcher', dumps / 'home_menu/romfs', dumps / 'system_apps/0004001000021000/romfs', '--font', DIST / 'home-menu-font.bcfnt', '--out', DIST / 'launcher')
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


def made(p):  # its DLL: an antivirus can take one away, and then it is made again
    name = f'{target_of(p)}.dll' if p[0] in ('menu', 'manual') else f'applets/{p[1]}.dll' if p[0] == 'applet' else f'titles/{p[1]}.dll'
    return (DIST / name).exists()


def compile_all(all_of_them, start, end):
    built = KIT / 'build/home-menu/home_menu'
    ready = KIT / 'build/compiled'
    ready.mkdir(parents=True, exist_ok=True)
    pending = [p for p in all_of_them if not (ready / p[1]).exists() or not made(p)]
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


def clean(done, everything):
    """What only preparing `done` needed: the C and its objects (gigabytes). At the end, the copies it was made from too."""
    build, dumps = KIT / 'build/home-menu/home_menu', KIT / 'system_dumps'
    for p in done:
        for folder in (KIT / folder_of(p), KIT / f'build/titles/{p[1]}', KIT / f'build/cro/{p[1]}', KIT / f'extracted/applets/{p[1]}',
                       build / f'CMakeFiles/{target_of(p)}.dir', build / f'CMakeFiles/{target_of(p)}_code.dir'):
            shutil.rmtree(folder, ignore_errors=True)
    if not everything:
        return
    for folder in ('extracted', 'build/cro'):
        shutil.rmtree(KIT / folder, ignore_errors=True)
    if not any((KIT / 'generated/titles').glob('*')):  # no game was installed meanwhile
        shutil.rmtree(KIT / 'build/home-menu', ignore_errors=True)
    for folder in ('firm', 'home_menu', 'manual_applet', 'applets', 'system_data/x_0004009b00014002'):
        shutil.rmtree(dumps / folder, ignore_errors=True)
    for cfa in (dumps / 'system_data').glob('*.cfa'):  # they are in <dist>/system-data
        cfa.unlink()
    for title in (dumps / 'system_apps').iterdir():  # what recompiling one of them again needs
        if title.is_dir() and title.name in ONLY_MANUALS:
            shutil.rmtree(title, ignore_errors=True)


# --- the rest, while the console is used

IMPORT = DIST / 'nand/import'
kernel = ctypes.WinDLL('kernel32', use_last_error=True)
for f in ('CreateMutexW', 'OpenMutexW', 'OpenEventW'):
    getattr(kernel, f).restype = ctypes.c_void_p
kernel.WaitForSingleObject.argtypes = [ctypes.c_void_p, ctypes.c_ulong]
kernel.ReleaseMutex.argtypes = kernel.CloseHandle.argtypes = [ctypes.c_void_p]


class Turn:
    """install_title.ps1's: one build at a time in build/home-menu."""
    def __enter__(self):
        self.mutex = kernel.CreateMutexW(None, False, 'Local\\HomeMenu3DS-build')
        kernel.WaitForSingleObject(self.mutex, 0xFFFFFFFF)

    def __exit__(self, *_):
        kernel.ReleaseMutex(self.mutex)
        kernel.CloseHandle(self.mutex)


def exists(opened):
    if opened:
        kernel.CloseHandle(opened)
    return bool(opened)


def busy(own=None):
    """A game or an application is in front (host_main.cpp), or the user waits for another program."""
    if exists(kernel.OpenEventW(0x100000, False, 'Local\\Nativ3DS-playing')):
        return True
    for marker in IMPORT.glob('*.building'):
        if marker.stem == own:
            continue
        try:
            old = time.time() - marker.stat().st_mtime > 60
        except OSError:
            continue
        if own or not old or exists(kernel.OpenMutexW(0x100000, False, 'Local\\HomeMenu3DS-build')):
            return True
        marker.unlink(missing_ok=True)  # left by a build that was cut short
    return False


def native(p):
    return (DIST / ('applets' if p[0] == 'applet' else 'titles') / f'{p[1]}.dll').exists()


def applet(title):
    """What install_title.ps1 is for an application, with its log's lines (preparing_time.h)."""
    p = ('applet', title)
    with Turn():
        if native(p):
            return
        code = (KIT / f'system_dumps/applets/{title}/exefs/code.bin').stat().st_size / (1 << 20)
        print(f'@convert {int(time.time())} {code:.3f}', flush=True)
        ready = KIT / 'build/converted'
        if not (ready / title).exists() or not (KIT / folder_of(p)).is_dir():
            python('home_menu/convert.py', 'applet', title)
            (ready / title).write_text('1')
        header(title)
        size = sum(f.stat().st_size for f in (KIT / folder_of(p)).iterdir()) / (1 << 20)
        print(f'@compile {int(time.time())} {size:.3f}', flush=True)
        compile_all([p], 0, 1)


def rest():
    alone = kernel.CreateMutexW(None, False, 'Local\\Nativ3DS-rest')
    if ctypes.get_last_error() == 183 or not alone:  # another window's
        return
    pending = KIT / 'pending.txt'
    if not pending.exists():
        return
    os.environ['CMAKE_BUILD_PARALLEL_LEVEL'] = str(max(1, min(jobs(), (os.cpu_count() or 2) * 3 // 4)))
    IMPORT.mkdir(parents=True, exist_ok=True)
    idle = 0x08000000 | 0x00000040  # no window, only what nobody else uses
    left = [tuple(line.split()) for line in pending.read_text().splitlines() if line.strip()]
    failed = []
    while left:
        p = left[0]
        if native(p):
            left.pop(0)
            continue
        while busy():
            time.sleep(1)
        marker, log = IMPORT / f'{p[1]}.building', IMPORT / f'{p[1]}.build.log'
        marker.write_text('prepare_console.py rest\n')
        command = [sys.executable, '-u', __file__, 'applet', p[1]] if p[0] == 'applet' else \
            ['powershell.exe', '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', str(KIT / 'home_menu/install_title.ps1'), p[1], '-SystemApp']
        with log.open('wb') as out:
            work = subprocess.Popen(command, cwd=KIT, stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, creationflags=idle)
            stopped = False
            while work.poll() is None:
                time.sleep(0.5)
                if busy(p[1]):  # what is compiled stays, and it goes on from there
                    subprocess.run(['taskkill', '/T', '/F', '/PID', str(work.pid)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=0x08000000)
                    work.wait()
                    stopped = True
        marker.unlink(missing_ok=True)
        if stopped:
            continue
        left.pop(0)
        if native(p):
            with Turn():
                clean([p], False)
        else:
            failed.append(p)  # opening it tries again
        pending.write_text(''.join(f'{k} {t}\n' for k, t in left + failed))
    if not failed:
        with Turn():
            clean([], True)
    pending.unlink(missing_ok=True)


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
    first = [p for p in everything if p[1] not in LATER and (p[0] != 'app' or p[1] in AT_ONCE)]
    later = sorted((p for p in everything if p not in first), key=lambda p: LATER.index(p[1]) if p[1] in LATER else len(LATER))
    convert(first, 0.12, 0.3)
    small_things(a.keys)
    lists(a.titles)
    compile_all(first, 0.32, 0.88)
    tell(0.88, 60, 'fbi')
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
    clean(first + [('app', FBI)], False)
    (KIT / 'pending.txt').write_text(''.join(f'{k} {t}\n' for k, t in later))
    (KIT / 'ready.txt').write_text('1')
    tell(1, 0, 'finish')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('what', choices=['console', 'configure', 'rest', 'applet'])
    ap.add_argument('title', nargs='?', help='applet: its id')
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
        {'configure': configure, 'rest': rest, 'applet': lambda: applet(a.title), 'console': lambda: console(a)}[a.what]()
    except Stop as e:
        print(f'! {e}', flush=True)
        sys.exit(1)
    except OSError as e:
        print(f'{e}\n! {"space" if getattr(e, "winerror", 0) in (39, 112) or e.errno == 28 else "build"}', flush=True)
        sys.exit(1)


if __name__ == '__main__':
    main()
