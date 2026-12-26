"""Everything the installer carries, from this source tree once it is built (home_menu/build.ps1): the program without
anything of the console's, and what prepares it on another PC (prepare_console.py). Nothing here comes from a console.

    python home_menu/installer/make_kit.py            build/nativ3ds/stage and build/nativ3ds/payload.bin
    python home_menu/installer/make_kit.py --stage    only the folder

payload.bin: "NATIV3DS", then blocks (packed size, size: two little-endian u32; LZMS, Windows' own), and a block of size
0. Unpacked one after another they are the files: u16 length of the path (UTF-8, "/"), the path, u64 size, the bytes.
"""
import ctypes
import json
import urllib.request
import re
import shutil
import struct
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'build/nativ3ds'
STAGE = OUT / 'stage'
KIT = STAGE / 'kit'
BUILT = ROOT / 'build/home-menu/home_menu'
BLOCK = 32 << 20
EARLY = 'kit/(build/p/python|home_menu|tools)/'  # first: the installer itself needs them (work.h)


def copy(source, to, keep=lambda p: True):
    source, to = ROOT / source, STAGE / to
    if source.is_file():
        to.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, to)
        return
    if not source.is_dir():
        sys.exit(f'{source}: not there')
    for file in source.rglob('*'):
        if file.is_file() and '__pycache__' not in file.parts and keep(file.relative_to(source)):
            target = to / file.relative_to(source)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(file, target)


def tools():
    llvm = ROOT / 'build/p/llvm'
    programs = {'clang-22.exe', 'ld.lld.exe', 'libLLVM-22.dll', 'libclang-cpp.dll', 'libc++.dll', 'libunwind.dll', 'libwinpthread-1.dll',
                'libffi-8.dll', 'llvm-ar.exe', 'llvm-ranlib.exe', 'llvm-wrapper.exe', 'mingw32-common.cfg'}
    copy('build/p/llvm/bin', 'kit/build/p/llvm/bin', lambda p: p.name in programs or p.suffix == '.cfg' and p.name.startswith('x86_64') or
         re.fullmatch(r'x86_64-w64-mingw32-(clang|clang\+\+|ar|ranlib|ld|llvm-ar|llvm-ranlib)(\.exe)?', p.name))
    copy('build/p/llvm/include', 'kit/build/p/llvm/include', lambda p: p.suffix not in ('.idl', '.tlb') and p.parts[0] not in ('ddk',))
    copy('build/p/llvm/x86_64-w64-mingw32/lib', 'kit/build/p/llvm/x86_64-w64-mingw32/lib', lambda p: 'asan' not in p.name)
    for extra in ('include', 'x86_64-w64-mingw32/include'):
        if (llvm / extra).is_symlink():
            sys.exit(f'{extra} is a link')
    copy('build/p/llvm/lib/clang/22/include', 'kit/build/p/llvm/lib/clang/22/include',
         lambda p: not re.match(r'(arm|aarch64|riscv|hvx|hexagon|altivec|vec|s390|opencl|cuda|hlsl|amdgpu|gpu|nvptx|openmp|ppc|htm|sifive|andes)', p.as_posix()) or p.name in ('vecintrin.h',))
    copy('build/p/llvm/lib/clang/22/lib/windows', 'kit/build/p/llvm/lib/clang/22/lib/windows', lambda p: 'builtins-x86_64' in p.name)
    copy('build/p/cmake/bin/cmake.exe', 'kit/build/p/cmake/bin/cmake.exe')
    copy('build/p/cmake/share', 'kit/build/p/cmake/share', lambda p: 'Help' not in p.parts and p.parts[0].startswith('cmake'))
    copy('build/p/ninja/ninja.exe', 'kit/build/p/ninja/ninja.exe')
    copy('build/p/python', 'kit/build/p/python', lambda p: not re.search(r'(sqlite|libssl|_ssl|pythonw|winsound|\.cat$)', p.name))
    copy('build/upstream/SDL3-3.4.0', 'kit/build/upstream/SDL3-3.4.0',
         lambda p: p.parts[0] in ('cmake', 'include') or p.parts[:2] == ('lib', 'x64') and p.suffix in ('.lib', '.dll'))


def sources():
    git = subprocess.run(['git', 'ls-files', '-co', '--exclude-standard', 'home_menu', 'src', 'tools', 'scripts', 'CMakeLists.txt'], cwd=ROOT, capture_output=True, text=True, check=True)
    left_out = re.compile(r'home_menu/android/|home_menu/launcher/|home_menu/test_|home_menu/third_party/enet/[^/]*\.c$|home_menu/installer/(?!prepare_console|looks)|'
                          r'home_menu/build\.ps1|\.ico$|scripts/prepare_|tools/(export_source|amiibo_list|check_lfcs|service_survey|discord_icons|guest_sync|module_runtime)|'
                          r'home_menu/(prepare_|pica_|more_services|tall_screen|fast_shaders|vertex_batches|runtime_files)')
    for name in git.stdout.splitlines():
        if not left_out.search(name) and (ROOT / name).exists():
            copy(name, f'kit/{name}')
    (KIT / 'kit.txt').write_text('Installed by Nativ3DS: home_menu/places.h\n')
    # the runtime, compiled: its objects, module.cpp's, and the headers the programs' own code needs
    copy(BUILT / 'runtime/include', 'kit/runtime/include')
    copy(BUILT / 'runtime/src', 'kit/runtime/src', lambda p: p.suffix in ('.h', '.inc', '.hpp'))
    objects = KIT / 'runtime/objects'
    objects.mkdir(parents=True)
    # those of today's build, not what older ones left there
    ninja = (BUILT.parent / 'build.ninja').read_text(encoding='utf-8')
    found = [BUILT.parent / o.replace('$:', ':') for d in ('home_runtime', 'home_enet') for o in sorted(re.findall(rf'(?m)^build (home_menu/CMakeFiles/{d}\.dir/\S+\.obj):', ninja))]
    found += [BUILT / 'CMakeFiles/HomeMenuCore.dir/module.cpp.obj']
    for i, o in enumerate(found):
        shutil.copyfile(o, objects / f'{i:03}-{o.name.split(".")[0]}.obj')


def program():
    copy(BUILT / 'Nativ3DS.exe', 'Nativ3DS.exe')
    copy(ROOT / 'build/launcher/Nativ3DS Launcher.exe', 'Nativ3DS Launcher.exe')
    for name in ('HomeFriends.dll', 'InstallCia.exe'):
        copy(BUILT / name, name)
    copy('build/upstream/SDL3-3.4.0/lib/x64/SDL3.dll', 'SDL3.dll')
    for name in ('DSGame.dll', 'GBAGame.dll'):
        copy(f'build/ds-release/{name}', f'titles/{name}')
    for name in ('shared-font.bcfnt', 'mii.romfs'):  # free substitutes, for a console without them
        copy(f'extracted/{name}', name)
    copy('dist/amiibo-list.txt', 'amiibo-list.txt')
    copy('dist/PantallaTactil.apk', 'PantallaTactil.apk')  # phone/build.ps1
    copy('VERSION', 'version.txt')
    # what Discord shows of a game: numbers to recognise it by, for a picture on VGMuseum's page, and the names of those
    # in Nativ3DS' own Discord application. No picture goes in the installer
    if (ROOT / 'dist/discord-icons.txt').exists():
        application = re.search(r'DISCORD_APPLICATION = "(\d+)"', (ROOT / 'home_menu/host_main.cpp').read_text(encoding='utf-8'))[1]
        ask = urllib.request.Request(f'https://discord.com/api/v10/oauth2/applications/{application}/assets', headers={'User-Agent': 'Mozilla/5.0'})
        with urllib.request.urlopen(ask, timeout=30) as answer:
            names = sorted(a['name'] for a in json.load(answer))
        prints = [line for line in (ROOT / 'dist/discord-icons.txt').read_text().splitlines() if not line.startswith('=')]
        (STAGE / 'discord-icons.txt').write_text('\n'.join(prints + [f'= {n}' for n in names]) + '\n', encoding='ascii')
    copy('dist/licenses', 'licenses')
    copy('build/p/melonDS/LICENSE', 'licenses/GPL-3.0.txt')
    (KIT.parent / 'licenses/SystemArchives.txt').replace(KIT.parent / 'licenses/GPL-2.0.txt')
    copy('licenses/README.txt', 'licenses/README.txt')
    copy('build/p/cmake/doc/cmake/Copyright.txt', 'licenses/CMake.txt')
    copy('build/p/mgba/LICENSE', 'licenses/mGBA.txt')
    copy('home_menu/third_party/enet/LICENSE', 'licenses/ENet.txt')
    copy('home_menu/launcher/fonts/OFL.txt', 'licenses/PlusJakartaSans.txt')
    copy('home_menu/launcher/fonts/Phosphor-LICENSE.txt', 'licenses/Phosphor.txt')
    copy('build/p/python/LICENSE.txt', 'licenses/Python.txt') if (ROOT / 'build/p/python/LICENSE.txt').exists() else None


def check():
    """Nothing of the console's, of whoever made this, nor of this PC is in it."""
    import os
    bad = []
    names = [slash + os.environ['USERNAME'].lower() for slash in ('/', '\\')]  # as part of a path
    names = [n.encode() for n in names] + [n.encode('utf-16-le') for n in names]
    for file in STAGE.rglob('*'):
        if not file.is_file() or 'p' in file.relative_to(STAGE).parts[:3]:  # not the tools, which are as they were downloaded
            continue
        data = file.read_bytes()
        low = data.lower()
        if any(n in low for n in names):
            bad.append(f'{file.relative_to(STAGE)}: this PC\'s user name')
        if file.suffix in ('.cxi', '.cfa', '.app', '.3ds', '.nds') or data[0x100:0x104] == b'NCCH':
            bad.append(f'{file.relative_to(STAGE)}: a console\'s content')
    for b in bad:
        print('!', b)
    return not bad


def pack():
    files = sorted((p for p in STAGE.rglob('*') if p.is_file()), key=lambda p: (not re.match(EARLY, p.relative_to(STAGE).as_posix()), p.suffix, p.as_posix()))
    stream = bytearray()
    for p in files:
        name, data = p.relative_to(STAGE).as_posix().encode(), p.read_bytes()
        stream += struct.pack('<H', len(name)) + name + struct.pack('<Q', len(data)) + data
    cabinet = ctypes.WinDLL('cabinet', use_last_error=True)

    def squeeze(at):
        piece = bytes(stream[at:at + BLOCK])
        handle, size = ctypes.c_void_p(), ctypes.c_size_t()
        if not cabinet.CreateCompressor(5, None, ctypes.byref(handle)):  # LZMS
            raise ctypes.WinError(ctypes.get_last_error())
        block = ctypes.c_uint32(BLOCK)
        cabinet.SetCompressorInformation(handle, 1, ctypes.byref(block), 4)
        out = ctypes.create_string_buffer(len(piece) + (1 << 20))
        ok = cabinet.Compress(handle, piece, ctypes.c_size_t(len(piece)), out, ctypes.c_size_t(len(out)), ctypes.byref(size))
        cabinet.CloseCompressor(handle)
        if not ok:
            raise ctypes.WinError(ctypes.get_last_error())
        return out.raw[:size.value], len(piece)
    with ThreadPoolExecutor(6) as pool, (OUT / 'payload.bin').open('wb') as f:
        f.write(b'NATIV3DS' + struct.pack('<Q', len(stream)))
        for packed, size in pool.map(squeeze, range(0, len(stream), BLOCK)):
            f.write(struct.pack('<II', len(packed), size) + packed)
        f.write(bytes(8))
    print(f'{len(files)} files, {len(stream) / 1e6:.0f} MB -> {(OUT / "payload.bin").stat().st_size / 1e6:.0f} MB')


if __name__ == '__main__':
    # the tools stay from the last time (--fresh: again)
    if STAGE.exists():
        for old in [STAGE] if '--fresh' in sys.argv else [*STAGE.iterdir(), *KIT.iterdir()]:
            if old == STAGE or old.name not in ('kit', 'build'):
                shutil.rmtree(old) if old.is_dir() else old.unlink()
    if not (KIT / 'build').exists():
        KIT.mkdir(parents=True, exist_ok=True)
        tools()
    copy('build/p/llvm/LICENSE.TXT', 'licenses/LLVM.txt')
    copy('build/ds-release/SurroundFilter.exe', 'kit/bin/SurroundFilter.exe')
    for name in ('recomp-home.exe', 'recomp-titles.exe'):
        copy(f'build/tools/{name}', f'kit/build/tools/{name}')
    sources()
    program()
    if not check():
        sys.exit('that can\'t be in it')
    if '--stage' not in sys.argv:
        pack()
