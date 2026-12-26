# Builds DSGame.dll (Nintendo DS games, with melonDS) and GBAGame.dll (Game Boy Advance games, with mGBA) and
# copies them to dist/titles. Their sources are downloaded the first time, always the same revisions.
param([string]$OutputDirectory = '')
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
Set-Location $root
. ./scripts/common.ps1
. ./scripts/portable_tools.ps1
Initialize-NativPortableTools
$revision = '068ef39083b4983819ee4ee25c748ff4be59f049'
$sources = "$root/build/p/melonDS"
if (-not (Test-Path "$sources/src/NDS.h")) {
    $archive = "$root/build/p/downloads/melonDS-$revision.zip"
    New-Item -ItemType Directory -Force (Split-Path $archive) | Out-Null
    if (-not (Test-Path $archive)) { Invoke-WebRequest -UseBasicParsing "https://github.com/melonDS-emu/melonDS/archive/$revision.zip" -OutFile $archive }
    Expand-Archive $archive "$root/build/p/melonDS-new" -Force
    Move-Item "$root/build/p/melonDS-new/melonDS-$revision" $sources
    Remove-Item "$root/build/p/melonDS-new"
}
$mgba = "$root/build/p/mgba"
if (-not (Test-Path "$mgba/CMakeLists.txt")) {
    $archive = "$root/build/p/downloads/mgba-0.10.5.zip"
    New-Item -ItemType Directory -Force (Split-Path $archive) | Out-Null
    if (-not (Test-Path $archive)) { Invoke-WebRequest -UseBasicParsing 'https://github.com/mgba-emu/mgba/archive/refs/tags/0.10.5.zip' -OutFile $archive }
    Expand-Archive $archive "$root/build/p/mgba-new" -Force
    Move-Item "$root/build/p/mgba-new/mgba-0.10.5" $mgba
    Remove-Item "$root/build/p/mgba-new"
}
$cache = "$root/build/home-menu/CMakeCache.txt"
$sdl = Select-String -Path $cache -Pattern '^SDL3_DIR:[A-Z]+=(.*)$' | ForEach-Object { $_.Matches[0].Groups[1].Value } | Select-Object -First 1
if (-not $sdl) { $sdl = (Get-ChildItem "$root/build" -Recurse -Depth 6 -Directory -Filter 'SDL3-3.4.0' | Select-Object -First 1).FullName + '/cmake' }
$bin = "$root/build/p/llvm/bin".Replace('\', '/')
if (-not (Test-Path "$root/build/ds/CMakeCache.txt")) {
    cmake -S "$PSScriptRoot" -B "$root/build/ds" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DSDL3_DIR=$sdl" `
        "-DCMAKE_C_COMPILER=$bin/x86_64-w64-mingw32-clang.exe" "-DCMAKE_CXX_COMPILER=$bin/x86_64-w64-mingw32-clang++.exe" `
        "-DCMAKE_ASM_COMPILER=$bin/x86_64-w64-mingw32-clang.exe"
    if ($LASTEXITCODE) { throw 'DSGame: configuration failed' }
}
cmake --build "$root/build/ds" --target DSGame GBAGame SurroundFilter
if ($LASTEXITCODE) { throw 'DSGame, GBAGame: build failed' }
$out = if ($OutputDirectory) { $OutputDirectory } else { "$root/dist" }
New-Item -ItemType Directory -Force "$out/titles" | Out-Null
Copy-Item "$root/build/ds/DSGame.dll" "$out/titles/DSGame.dll" -Force
Copy-Item "$root/build/ds/GBAGame.dll" "$out/titles/GBAGame.dll" -Force
# what HOME shows in a DS game: the user's own TWL_FIRM's dialog (without it, a plain one)
$firm = "$root/system_dumps/firm/0004013800000102/exefs/code.bin"
if ((Test-Path $firm) -and -not (Test-Path "$out/ds-dialog/sound-home.wav")) { python "$root/home_menu/make_ds_dialog.py" $firm "$out/ds-dialog" }
# surround sound: what the console's sound processor does, measured with the firmware the user's HOME Menu carries
$menu = "$root/system_dumps/home_menu/exefs/code.bin"
if ((Test-Path $menu) -and -not (Test-Path "$out/dsp-surround.bin")) { & "$root/build/ds/SurroundFilter.exe" $menu "$out/dsp-surround.bin" | Select-String "^SurroundFilter" }
Write-Host "Installed: $out\titles\DSGame.dll, GBAGame.dll"
