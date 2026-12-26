# Recompiles the user's dumps of the HOME Menu (system_dumps/home_menu) and the Instruction Manual
# applet (system_dumps/manual_applet) and builds dist/Nativ3DS.exe (the window),
# dist/HomeMenuCore.dll (the menu) and dist/ManualApplet.dll (the manuals) with the portable tools of
# scripts/portable_tools.ps1 (downloaded the first time), in build/home-menu. build.cmd runs this.
# -SkipRecompile: use the recompiled code as it is. -IfNeeded: recompile only what isn't there yet.
# -OutputDirectory: in place of dist/.
param([switch] $SkipRecompile, [switch] $IfNeeded, [string] $OutputDirectory)
# one build at a time: the title builds (also the ones the menu starts by itself, native_build.h) and
# home_menu/build.ps1 share build/home-menu, and two ninjas in it break it. Released when this ends
$buildLock = New-Object System.Threading.Mutex($false, 'Local\HomeMenu3DS-build')
try { [void]$buildLock.WaitOne() } catch [System.Threading.AbandonedMutexException] {}
. "$PSScriptRoot/../scripts/common.ps1"
. "$PSScriptRoot/../scripts/portable_tools.ps1"
Initialize-NativPortableTools
& "$PSScriptRoot/../scripts/prepare_upstream.ps1"
$dist = if ($OutputDirectory) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
} else {
    Join-Path $ProjectRoot 'dist'
}
Push-Location -LiteralPath $ProjectRoot
try {
    if ($IfNeeded) {
        $SkipRecompile = (Test-Path -LiteralPath 'generated/home-menu', 'generated/manual-applet',
            'extracted/home-menu.cxi', 'extracted/manual-applet.cxi') -notcontains $false
        # recompiled before the menu had its hooks (home_menu/menu_hooks.py)
        if ($SkipRecompile -and !(Select-String -Path generated/home-menu/recomp_0028.c -SimpleMatch 'home_panel_press' -Quiet)) { $SkipRecompile = $false }
    }
    if (!$SkipRecompile) {
        # Upstream's recompiler, with real ldrex/strex
        # (home_menu/prepare_recomp.py --exclusive-only)
        python home_menu/prepare_recomp.py build/upstream/clockwork-master/tools/recomp/src build/recomp-home/src --exclusive-only
        if ($LASTEXITCODE -ne 0) { throw 'Could not prepare the recompiler.' }
        & build/p/rust/bin/rustc.exe --edition=2024 -C opt-level=2 -C debuginfo=0 --crate-name recomp `
            build/recomp-home/src/main.rs -o build/tools/recomp-home.exe
        if ($LASTEXITCODE -ne 0) { throw 'Could not build the recompiler.' }
        python home_menu/convert.py menu
        if ($LASTEXITCODE -ne 0) { throw 'Could not recompile the HOME Menu.' }
        python home_menu/convert.py manual
        if ($LASTEXITCODE -ne 0) { throw 'Could not recompile the Instruction Manual applet.' }
    }
    # The HOME Menu's top-bar applets (tools/extract_system_apps.py --category 00040030, in
    # system_dumps/applets): Game Notes, Friend List, Notifications, Miiverse, the camera (L+R), and the library applets
    # (software keyboard, error display). Recompiled with the installed titles' recompiler
    # (setjmp/longjmp, flags across calls), when missing or asked for.
    $applets = @('0004003000009302', '0004003000009602', '0004003000009702', '000400300000bd02',
        '000400300000c802', '000400300000c502', '0004003000009002', '0004003000009402',
        # the other library applets games start, and the system applets programs start
        '000400300000c902', '000400300000cb02', '000400300000cc02', '000400300000ce02', '000400300000cd02',
        '000400300000f602', '0004003000008b02', '0004003000009e02') |
        Where-Object { Test-Path -LiteralPath "system_dumps/applets/$_/exheader.bin" }
    $pending = @($applets | Where-Object { !$SkipRecompile -or -not (Test-Path -LiteralPath "generated/applets/$_") })
    if ($pending.Count) {
        python home_menu/prepare_recomp.py build/upstream/clockwork-master/tools/recomp/src build/recomp-titles/src
        if ($LASTEXITCODE -ne 0) { throw 'Could not prepare the recompiler.' }
        & build/p/rust/bin/rustc.exe --edition=2024 -C opt-level=2 -C debuginfo=0 --crate-name recomp `
            build/recomp-titles/src/main.rs -o build/tools/recomp-titles.exe
        if ($LASTEXITCODE -ne 0) { throw 'Could not build the recompiler.' }
        foreach ($id in $pending) {
            python home_menu/convert.py applet $id
            if ($LASTEXITCODE -ne 0) { throw "Could not recompile the applet $id." }
        }
    }
    $root = "$ProjectRoot/build/p".Replace('\', '/')
    cmake -S . -B build/home-menu -G Ninja -DCMAKE_BUILD_TYPE=Release `
        "-DCMAKE_MAKE_PROGRAM=$root/ninja/ninja.exe" `
        "-DCMAKE_C_COMPILER=$root/llvm/bin/x86_64-w64-mingw32-clang.exe" `
        "-DCMAKE_CXX_COMPILER=$root/llvm/bin/x86_64-w64-mingw32-clang++.exe" `
        "-DCMAKE_RC_COMPILER=$root/llvm/bin/x86_64-w64-mingw32-windres.exe" `
        "-DPython3_EXECUTABLE=$root/python/python.exe" -DHOME_FAST_BUILD=OFF
    if ($LASTEXITCODE -ne 0) { throw 'Could not configure the HOME Menu build.' }
    $appletTargets = @($applets | Where-Object { Test-Path -LiteralPath "generated/applets/$_" } | ForEach-Object { "applet_$_" })
    cmake --build build/home-menu --target Nativ3DS HomeMenuCore ManualApplet HomeFriends @appletTargets --parallel 8
    if ($LASTEXITCODE -ne 0) { throw 'HOME Menu compilation failed.' }
    New-Item -ItemType Directory -Path $dist, "$dist/licenses" -Force | Out-Null
    Copy-Item -LiteralPath build/upstream/SDL3-3.4.0/lib/x64/SDL3.dll -Destination $dist -Force
    Copy-Item -LiteralPath licenses/Clockwork.txt -Destination "$dist/licenses" -Force
    Copy-Item -LiteralPath build/upstream/SDL3-3.4.0/LICENSE.txt -Destination "$dist/licenses/SDL.txt" -Force
    Copy-Item -LiteralPath build/upstream/citra_system_archives-f470e0c9d341db73b8a24880295d2eab4cd81660/license.txt -Destination "$dist/licenses/SystemArchives.txt" -Force -ErrorAction SilentlyContinue
    Copy-Item -LiteralPath build/p/llvm/LICENSE.TXT -Destination "$dist/licenses/LLVM.txt" -Force
    $mingw = 'build/p/llvm/x86_64-w64-mingw32/share/mingw32'
    Copy-Item -LiteralPath "$mingw/COPYING.MinGW-w64-runtime.txt", "$mingw/COPYING.winpthreads.txt" -Destination "$dist/licenses" -Force
    # the substitutes for the console's own font and Mii resources, for whoever has no dump of them
    if (!(Test-Path -LiteralPath extracted/shared-font.bcfnt) -or !(Test-Path -LiteralPath extracted/mii.romfs)) {
        & "$PSScriptRoot/../scripts/prepare_system.ps1" -Portable
    }
    Copy-Item -LiteralPath extracted/shared-font.bcfnt, extracted/mii.romfs -Destination $dist -Force
    # The console's own font, when it was dumped (otherwise the menu uses the substitute font).
    $font = 'system_dumps/home_menu/shared_font/cbf_std.bcfnt.lz'
    if (Test-Path -LiteralPath $font) {
        python home_menu/make_font.py $font (Join-Path $dist 'home-menu-font.bcfnt')
        if ($LASTEXITCODE -ne 0) { throw 'Could not decompress the shared font.' }
        # The menu's dialog, for the notice while a program is prepared (preparing_popup.h).
        python home_menu/installer/looks.py --dialog system_dumps/home_menu/romfs --font (Join-Path $dist 'home-menu-font.bcfnt') --out (Join-Path $dist 'preparing-dialog')
        if ($LASTEXITCODE -ne 0) { throw 'Could not read the HOME Menu''s dialog.' }
    }
    # The console's built-in applications (tools/extract_system_apps.py): what the menu lists of each,
    # its NCCH header, icon (SMDH) and banner (CBMD). Only the old 3DS ones (00040010 0002xxxx): the
    # New 3DS has its own copies of some (2002xxxx)
    $apps = 'system_dumps/system_apps'
    if (Test-Path "$apps/index.json") {
        $installed = Join-Path $dist 'system-apps'
        # those recompiled (install_title.ps1 -SystemApp) keep their content.cxi
        if (Test-Path $installed) {
            Get-ChildItem -LiteralPath $installed -Directory |
                Where-Object { -not (Test-Path -LiteralPath (Join-Path $_.FullName 'content.cxi')) } |
                Remove-Item -Recurse -Force
        }
        New-Item -ItemType Directory -Path $installed -Force | Out-Null
        # ... except the four that are only a manual (the HOME Menu's, Friend List's, Notifications' and Game
        # Notes'), hidden in the grid: this NAND has them with the New 3DS's ids
        $manuals = '000400102002cf00', '000400102002d100', '000400102002d300', '000400102002d500'
        foreach ($title in Get-ChildItem -LiteralPath $apps -Directory | Where-Object { $_.Name -like '000400100002*' -or $_.Name -in $manuals }) {
            $icon = Get-ChildItem -LiteralPath "$($title.FullName)/exefs" -Filter 'icon.*' -ErrorAction SilentlyContinue | Select-Object -First 1
            if (-not $icon -or $icon.Length -lt 0x36C0 -or -not (Test-Path "$($title.FullName)/ncch_header.bin")) { continue }
            $to = New-Item -ItemType Directory -Path (Join-Path $installed $title.Name) -Force
            Copy-Item -LiteralPath "$($title.FullName)/ncch_header.bin" -Destination (Join-Path $to 'ncch.bin')
            Copy-Item -LiteralPath $icon.FullName -Destination (Join-Path $to 'icon.bin')
            $banner = Get-ChildItem -LiteralPath "$($title.FullName)/exefs" -Filter 'banner.*' | Select-Object -First 1
            if ($banner) { Copy-Item -LiteralPath $banner.FullName -Destination (Join-Path $to 'banner.bin') }
            # its e-manual (tools/extract_system_apps.py --manuals): the menu offers «Manual» with it
            if (Test-Path "$($title.FullName)/manual.cfa") { Copy-Item -LiteralPath "$($title.FullName)/manual.cfa" -Destination (Join-Path $to 'manual.cfa') -Force }
        }
        Write-Host "System applications: $((Get-ChildItem -LiteralPath $installed -Directory).Count)"
    }
    # The console's system data archives (tools/extract_system_data.py): Mii resources and the like,
    # which the built-in applications read
    $data = 'system_dumps/system_data'
    if (Test-Path "$data/index.json") {
        $to = New-Item -ItemType Directory -Path (Join-Path $dist 'system-data') -Force
        Copy-Item -Path "$data/*.cfa" -Destination $to -Force
    }
    Copy-Item -LiteralPath build/home-menu/home_menu/Nativ3DS.exe, build/home-menu/home_menu/HomeMenuCore.dll,
        build/home-menu/home_menu/ManualApplet.dll, build/home-menu/home_menu/HomeFriends.dll, build/home-menu/home_menu/InstallCia.exe, extracted/home-menu.cxi, extracted/manual-applet.cxi `
        -Destination $dist -Force
    if ($appletTargets.Count) {
        $to = New-Item -ItemType Directory -Path (Join-Path $dist 'applets') -Force
        foreach ($target in $appletTargets) {
            $id = $target.Substring(7)
            Copy-Item -LiteralPath "build/home-menu/home_menu/$id.dll", "extracted/applets/$id.cxi" -Destination $to -Force
            # am lists it among the NAND titles, as on the console: without it the menu takes Miiverse
            # for missing and asks for a system update (lau_dlg_ntwupd8) instead of opening it
            $listed = New-Item -ItemType Directory -Path (Join-Path $dist "system-apps/$id") -Force
            $header = [byte[]]::new(0x200)
            $stream = [IO.File]::OpenRead((Resolve-Path "extracted/applets/$id.cxi"))
            try { [void]$stream.Read($header, 0, 0x200) } finally { $stream.Dispose() }
            [IO.File]::WriteAllBytes((Join-Path $listed 'ncch.bin'), $header)
            $icon = Get-ChildItem -LiteralPath "system_dumps/applets/$id/exefs" -Filter 'icon*' -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($icon) { Copy-Item -LiteralPath $icon.FullName -Destination (Join-Path $listed 'icon.bin') -Force }
            if (Test-Path "system_dumps/applets/$id/manual.cfa") { Copy-Item -LiteralPath "system_dumps/applets/$id/manual.cfa" -Destination (Join-Path $listed 'manual.cfa') -Force }
        }
        Write-Host "HOME Menu applets: $($appletTargets.Count)"
    }
    # the console's own DS programs (00048005: "DS INTERNET", which the Settings open): they run on the
    # emulated DSi of home_menu/ds, with the user's DSi BIOSes and NAND
    foreach ($program in Get-ChildItem -Path "$env:APPDATA/AzaharPlus/nand/*/title/00048005/*/content/*.app" -ErrorAction SilentlyContinue) {
        $to = New-Item -ItemType Directory -Path (Join-Path $dist "system-apps/00048005$($program.Directory.Parent.Name)") -Force
        Copy-Item -LiteralPath $program.FullName -Destination (Join-Path $to 'content.dsi') -Force
    }
    # their versions (from their TMDs in the user's NAND): am reports them, and the menu compares them
    # with the version list it downloads; with 0 it asks for a system update before opening the Browser
    if (Test-Path (Join-Path $dist 'system-apps')) {
        python tools/title_versions.py $dist
        if ($LASTEXITCODE -ne 0) { Write-Warning "Could not read the titles' versions." }
    }
    # Nintendo DS games (melonDS, home_menu/ds): the menu works without it, only those games don't open
    powershell -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot/ds/build.ps1" -OutputDirectory ((Resolve-Path $dist).Path)
    if ($LASTEXITCODE -ne 0) { Write-Warning 'DSGame.dll was not built: Nintendo DS games will not open.' }
    Write-Host "HOME Menu: $(Join-Path $dist 'Nativ3DS.exe')"
} finally {
    Pop-Location
}
