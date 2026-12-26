# Nativ3DS-Installer-v<VERSION>-win64.exe, one file with everything (build/nativ3ds), after home_menu/build.ps1. -Quick: with the last package
param([switch]$Quick)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
Set-Location $root
. ./scripts/common.ps1
. ./scripts/portable_tools.ps1
Initialize-NativPortableTools
$out = "$root/build/nativ3ds"
$bin = "$root/build/p/llvm/bin"
$version = (Get-Content "$root/VERSION" -Raw).Trim()
$name = "Nativ3DS-Installer-v$version-win64.exe"
New-Item -ItemType Directory -Force $out | Out-Null
if (-not $Quick) {
    # the DS and GBA programs for any PC, and without this one's folders in them
    $flags = "-march=x86-64-v2 -ffile-prefix-map=$($root.Replace('\', '/'))=."
    $any = $bin.Replace('\', '/')
    cmake -S home_menu/ds -B build/ds-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DHOME_NATIVE_CPU=OFF "-DCMAKE_C_FLAGS=$flags" "-DCMAKE_CXX_FLAGS=$flags" `
        "-DSDL3_DIR=$($root.Replace('\', '/'))/build/upstream/SDL3-3.4.0/cmake" "-DCMAKE_C_COMPILER=$any/x86_64-w64-mingw32-clang.exe" `
        "-DCMAKE_CXX_COMPILER=$any/x86_64-w64-mingw32-clang++.exe" "-DCMAKE_ASM_COMPILER=$any/x86_64-w64-mingw32-clang.exe" | Out-Null
    cmake --build build/ds-release --target DSGame GBAGame SurroundFilter
    if ($LASTEXITCODE) { throw 'The DS and GBA programs did not compile' }
    & "$root/home_menu/launcher/build.ps1"
    python home_menu/installer/make_kit.py
    if ($LASTEXITCODE) { throw 'The package was not made' }
}
& "$bin/x86_64-w64-mingw32-windres" -I home_menu/installer "-DVERSION_NUMBERS=$($version.Replace('.', ',')),0" "-DVERSION_TEXT=$version" "-DFILE_NAME=$name" -O coff home_menu/installer/installer.rc "$out/installer.res"
if ($LASTEXITCODE) { throw 'installer.rc' }
$sdl = "$root/build/upstream/SDL3-3.4.0"
if (-not (Test-Path "$out/sdl/libSDL3.a")) { # inside the program: it is one file
    $source = "$root/build/p/sdl-src/SDL3-3.4.0"
    if (-not (Test-Path $source)) {
        $archive = "$root/build/p/downloads/SDL3-3.4.0.tar.gz"
        New-Item -ItemType Directory -Force (Split-Path $archive), (Split-Path $source) | Out-Null
        if (-not (Test-Path $archive)) { Invoke-WebRequest -UseBasicParsing 'https://github.com/libsdl-org/SDL/releases/download/release-3.4.0/SDL3-3.4.0.tar.gz' -OutFile $archive }
        tar -xf $archive -C (Split-Path $source)
    }
    $any = $bin.Replace('\', '/')
    cmake -S $source -B "$out/sdl" -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_CAMERA=OFF "-DCMAKE_C_FLAGS=-ffile-prefix-map=$($root.Replace('\', '/'))=." `
        "-DCMAKE_C_COMPILER=$any/x86_64-w64-mingw32-clang.exe" "-DCMAKE_CXX_COMPILER=$any/x86_64-w64-mingw32-clang++.exe" "-DCMAKE_RC_COMPILER=$any/x86_64-w64-mingw32-windres.exe" | Out-Null
    cmake --build "$out/sdl"
    if ($LASTEXITCODE) { throw 'SDL did not compile' }
}
& "$bin/x86_64-w64-mingw32-clang++" -std=c++20 -O2 -Wall -static -mwindows -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A000000 -Wno-deprecated-declarations "-ffile-prefix-map=$root=." "-I$sdl/include" home_menu/installer/installer.cpp "$out/installer.res" "$out/sdl/libSDL3.a" `
    -lcomctl32 -lole32 -lshell32 -luuid -lcabinet -lwinmm -limm32 -lversion -loleaut32 -lsetupapi -lcfgmgr32 -lgdi32 -luser32 -ladvapi32 -o "$out/installer.exe"
if ($LASTEXITCODE) { throw 'The installer did not compile' }
# the package goes at the end of the program, and after it where it begins
$to = [IO.File]::Create("$out/$name")
foreach ($part in 'installer.exe', 'payload.bin') {
    if ($part -eq 'payload.bin') { $at = $to.Position }
    $from = [IO.File]::OpenRead("$out/$part"); $from.CopyTo($to); $from.Close()
}
$to.Write([Text.Encoding]::ASCII.GetBytes('NATIV3DS'), 0, 8)
$to.Write([BitConverter]::GetBytes([uint64]$at), 0, 8)
$to.Close()
Write-Host ("${name}: {0:n0} MB" -f ((Get-Item "$out/$name").Length / 1MB))
# the phone's app on its own too, for who wants it without the USB cable (phone/build.ps1)
$app = "Nativ3DS-TouchScreen-v$version-android.apk"
Copy-Item "$root/dist/PantallaTactil.apk" "$out/$app" -Force
$sums = foreach ($file in $name, $app) { (Get-FileHash "$out/$file" -Algorithm SHA256).Hash.ToLower() + "  $file`n" }
[IO.File]::WriteAllText("$out/SHA256SUMS.txt", -join $sums)
