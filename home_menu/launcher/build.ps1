# Builds "Nativ3DS Launcher.exe" and its pieces: home_menu/launcher/build.ps1 [-Out dist]
# SDL comes from the installer's static build (installer/make_installer.ps1 makes it the first time).
param([string]$Out = 'dist', [switch]$Looks)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
Set-Location $root
$bin = "$root/build/p/llvm/bin"; $sdl = "$root/build/upstream/SDL3-3.4.0"; $lib = "$root/build/nativ3ds/sdl/libSDL3.a"
if (-not (Test-Path $lib)) { throw 'SDL is not built yet: run home_menu/installer/make_installer.ps1 once' }
$mgba = "$root/build/ds/mgba/libmgba.a"
if (-not (Test-Path $mgba)) { throw 'mGBA is not built yet: run home_menu/ds/build.ps1 once' }
$work = "$root/build/launcher"
New-Item -ItemType Directory -Force $work | Out-Null
if ($Looks -or -not (Test-Path "$Out/launcher/screens.txt")) {
    & "$root/build/p/python/python.exe" home_menu/installer/looks.py --launcher system_dumps/home_menu/romfs system_dumps/system_apps/0004001000021000/romfs --font "$Out/home-menu-font.bcfnt" --out "$Out/launcher"
    if ($LASTEXITCODE) { throw 'The pieces could not be made' }
}
& "$bin/x86_64-w64-mingw32-windres" -I home_menu/launcher home_menu/launcher/launcher.rc -o "$work/launcher.res"
if ($LASTEXITCODE) { throw 'The resources did not compile' }
& "$bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -Wall -static -mwindows -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DNTDDI_VERSION=0x0A000002 -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS -D_WINSOCK_DEPRECATED_NO_WARNINGS -Wno-deprecated-declarations "-ffile-prefix-map=$root=." `
    "-I$sdl/include" "-I$root/build/p/mgba/include" "-I$root/build/ds/mgba/include" home_menu/launcher/launcher.cpp home_menu/launcher/gameboy.cpp "$work/launcher.res" $lib $mgba -lshlwapi -lole32 -lshell32 -luuid -lwinmm -limm32 -lversion -loleaut32 -lsetupapi -lcfgmgr32 -lgdi32 -luser32 -ladvapi32 -lws2_32 -lbcrypt -lwinhttp -lcrypt32 -lwindowscodecs -lmfplat -lmfreadwrite -lmfuuid -ld2d1 -ldwrite -o "$work/Nativ3DS Launcher.exe"
if ($LASTEXITCODE) { throw 'The launcher did not compile' }
Copy-Item "$work/Nativ3DS Launcher.exe" "$Out/Nativ3DS Launcher.exe" -Force
