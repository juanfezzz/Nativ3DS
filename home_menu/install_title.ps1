# Installs a .cia in the HOME Menu so that it runs natively (Windows only):
#   1. tools/install_cia.py: decrypted (the user's own aes_keys.txt) into <dist>/nand/title/<id>/
#   2. its ExHeader and code (.code, decompressed: tools/unpack.py) into build/titles/<id>/
#   3. Clockwork's recomp turns it into C: generated/titles/<id>/. It is upstream's with what games
#      need beyond it (home_menu/prepare_recomp.py: build/tools/recomp-titles.exe; the HOME Menu keeps
#      its own), and setjmp/longjmp as coroutines go through fibers (home_menu/coroutines.py)
#   4. that C is built as a module of HomeMenu3DS (title_program.cpp, target title_<id>) and copied
#      as <dist>/titles/<id>.dll; the menu lists the title and "Abrir" runs it in its window.
# An update (.cia of category 0004000e) installs next to its game (nand/title/<game>/update.cxi): the
# game is then recompiled from the update's code, and native-update there says its module has it.
# Needs the HOME Menu built first (home_menu/build.ps1). -SkipInstall: the title is already in nand/title.
# -SystemApp <title id>: one of the console's built-in applications, from the user's decrypted copy in
#   system_dumps/system_apps/<id> (tools/extract_system_apps.py): its NCCH goes to <dist>/system-apps/<id>/content.cxi
#   (home_menu/make_cxi.py, hashes verified), where the menu already lists it; no .cia.
param(
    [Parameter(Mandatory = $true, Position = 0)][string]$Cia,
    [string]$OutputDirectory,
    [switch]$SkipInstall,
    [switch]$SystemApp
)
$ErrorActionPreference = 'Stop'
$env:PYTHONIOENCODING = 'utf-8' # what the scripts print may not be in this Windows' alphabet
# one build at a time: the title builds (also the ones the menu starts by itself, native_build.h) and
# home_menu/build.ps1 share build/home-menu, and two ninjas in it break it. Released when this ends
$buildLock = New-Object System.Threading.Mutex($false, 'Local\HomeMenu3DS-build')
try { [void]$buildLock.WaitOne() } catch [System.Threading.AbandonedMutexException] {}
$root = Split-Path -Parent $PSScriptRoot
$started = Get-Date
Push-Location $root
try {
    . ./scripts/common.ps1
    . ./scripts/portable_tools.ps1
    Initialize-NativPortableTools
    # installed (home_menu/installer), this is <the program's folder>/kit, with everything built but the titles
    $kit = Test-Path kit.txt
    $dist = if ($OutputDirectory) { $OutputDirectory } elseif ($kit) { Split-Path -Parent $root } else { Join-Path $root 'dist' }
    if (-not $kit -and (-not (Test-Path build/upstream/clockwork-master/tools/recomp/src) -or -not (Test-Path build/home-menu/CMakeCache.txt))) {
        throw 'Build the HOME Menu first: home_menu/build.ps1'
    }

    # 1. installed, decrypted
    if ($SystemApp) {
        # 1-2. a built-in application: its NCCH, and what the recompiler reads, from the decrypted dump
        $id = $Cia.ToLower()
        $work = "build/titles/$id"
        $dump = "system_dumps/system_apps/$id"
        if (-not (Test-Path -LiteralPath "$dump/exheader.bin")) { throw "${dump}: not extracted (tools/extract_system_apps.py)" }
        $folder = Join-Path $dist "system-apps/$id"
        New-Item -ItemType Directory -Path $folder -Force | Out-Null
        if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
        # apart, then in its place only if it is another: the application may be open while this runs
        $made = Join-Path (New-Item -ItemType Directory -Path $work -Force).FullName 'content.cxi'
        python home_menu/make_cxi.py $dump $made "$work/x" --title $id
        if ($LASTEXITCODE -ne 0) { throw "Could not assemble the NCCH of $id" }
        $content = Join-Path $folder 'content.cxi'
        if (-not (Test-Path -LiteralPath $content) -or (Get-FileHash $content).Hash -ne (Get-FileHash $made).Hash) {
            Copy-Item -LiteralPath $made -Destination $content -Force
        }
        Remove-Item -LiteralPath $made -Force
        Copy-Item -LiteralPath "$dump/ncch_header.bin" -Destination (Join-Path $folder 'ncch.bin') -Force
        Copy-Item -LiteralPath (Get-ChildItem "$dump/exefs" -Filter 'icon.*' | Select-Object -First 1).FullName -Destination (Join-Path $folder 'icon.bin') -Force
        $banner = Get-ChildItem "$dump/exefs" -Filter 'banner.*' | Select-Object -First 1
        if ($banner) { Copy-Item -LiteralPath $banner.FullName -Destination (Join-Path $folder 'banner.bin') -Force }
        # its update (nand/title/<id>/update.cxi, cia_installer.h): its code and ExHeader are what runs
        $update = Join-Path $dist "nand/title/$id/update.cxi"
        $fromUpdate = Test-Path -LiteralPath $update
        if ($fromUpdate) {
            Write-Host "  from its update: $update"
            & python tools/unpack.py $update "$work/x"
            if ($LASTEXITCODE -ne 0) { throw 'Could not read the update' }
        }
        if (Test-Path "$dump/manual.cfa") { Copy-Item -LiteralPath "$dump/manual.cfa" -Destination (Join-Path $folder 'manual.cfa') -Force }
    } elseif ($SkipInstall) {
        $id = $Cia.ToLower()
    } else {
        # InstallCia.exe (cia_installer.h) also installs downloadable content; Python does without a build
        $installer = Join-Path $dist 'InstallCia.exe'
        if (Test-Path -LiteralPath $installer) { $line = & $installer $Cia --dist $dist | Select-Object -Last 1 }
        else { $line = python tools/install_cia.py $Cia --dist $dist | Select-Object -Last 1 }
        if ($LASTEXITCODE -ne 0) { throw "Could not install $Cia ($line)" }
        Write-Host $line
        $id = ($line -split ' ')[0]
        if ($id -like '0004008c*') { return } # downloadable content: nothing to compile
        if ($id -like '00040010*') { & $PSCommandPath $id -SystemApp -OutputDirectory $OutputDirectory; return } # a built-in application's update
    }
    if (-not $SystemApp) {
        $work = "build/titles/$id"
        $content = Join-Path $dist "nand/title/$id/content.cxi"
        if (-not (Test-Path -LiteralPath $content)) { throw "${content}: not installed" }
        # with an update, its code (and ExHeader) is what runs
        $update = Join-Path $dist "nand/title/$id/update.cxi"
        $fromUpdate = Test-Path -LiteralPath $update
        if ($fromUpdate) { $content = $update; Write-Host "  from its update: $update" }
        # the DLL there keeps running while this one is built, unless the update is newer than it
        $native = Join-Path $dist "nand/title/$id/native-update"
        if ((Test-Path -LiteralPath $native) -and (-not $fromUpdate -or (Get-Item -LiteralPath $native).LastWriteTime -lt (Get-Item -LiteralPath $update).LastWriteTime)) {
            Remove-Item -LiteralPath $native -Force
        }

        # 2. what the recompiler reads: exheader.bin and code.bin
        if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force }
        New-Item -ItemType Directory -Path "$work/x" -Force | Out-Null
        & python tools/unpack.py $content "$work/x"
        if ($LASTEXITCODE -ne 0) { throw 'Could not read the program' }
        # a Game Boy Advance game of the Virtual Console (agb.h) isn't a 3DS program: GBAGame.dll runs it
        $code = [System.IO.File]::OpenRead((Resolve-Path "$work/x/code.bin").Path)
        try { $tail = New-Object byte[] 16; [void]$code.Seek(-16, 'End'); [void]$code.Read($tail, 0, 16) } finally { $code.Dispose() }
        if ([System.Text.Encoding]::ASCII.GetString($tail, 0, 4) -eq '.CAA') { Write-Host "${id}: a Game Boy Advance game: titles/GBAGame.dll runs it"; return }
        # the player's changes to it (Luma3DS: code.ips, code.bin), on the SD card
        $config = Join-Path $dist 'sdmc/luma/config.ini' # "Enable game patching" of Luma's configuration
        $patches = if ((Test-Path $config) -and (Select-String -Path $config -Pattern '^\s*enable_game_patching\s*=\s*0\s*$' -Quiet)) { 'off' } else { 'titles' }
        & python home_menu/luma_code.py "$work/x/code.bin" (Join-Path $dist "sdmc/luma/$patches/$id") (Join-Path $dist "nand/title/$id")
        if ($LASTEXITCODE -ne 0) { throw 'Could not change its code.' }
    }

    # how far it is, for the notice in the window (home_menu/preparing_popup.h): when each half began (UTC
    # seconds) and its size (MB of code, MB of C to compile); at the end, what they took on this PC
    function Get-Now { [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() }
    function Format-Number($n) { ([double]$n).ToString('0.###', [Globalization.CultureInfo]::InvariantCulture) }
    $convertAt = Get-Now
    $codeSize = (Get-Item -LiteralPath "$work/x/code.bin").Length / 1MB
    Write-Host "@convert $convertAt $(Format-Number $codeSize)"

    # 3. recompiled to C, with the entry points learned at run time (home_menu/module.cpp: entries.txt)
    $titleFolder = if ($SystemApp) { Join-Path $dist "system-apps/$id" } else { Join-Path $dist "nand/title/$id" }
    # and the landing pads of its C++ exceptions (home_menu/exceptions.py)
    & python home_menu/exceptions.py pads "$work/x" "$work/x/pads.txt"
    if ($LASTEXITCODE -ne 0) { throw 'Could not read its exception tables.' }
    $env:RECOMP_EXTRA_ENTRIES = (Join-Path $titleFolder 'entries.txt') + ';' + (Resolve-Path "$work/x/pads.txt").Path
    $env:RECOMP_RETURNING = (Resolve-Path "$work/x/pads-returning.txt").Path
    # with CRO modules: what the program exports to them (its static.crs), as entry points too
    $romfs = if ($SystemApp) { "system_dumps/system_apps/$id/romfs" } else { "$work/romfs" }
    # (or the one the program passed to ldr:ro when it ran: module.cpp keeps it in the title's folder)
    $crs = @((Join-Path $titleFolder 'static.crs'), "$romfs/cro/static.crs") | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($crs) {
        & python home_menu/cro.py exports $crs "$work/x/crs-exports.txt"
        if ($LASTEXITCODE -ne 0) { throw 'Could not read its exports.' }
        $env:RECOMP_EXTRA_ENTRIES += ';' + (Resolve-Path "$work/x/crs-exports.txt").Path
    }
    if (-not $kit) {
    python home_menu/prepare_recomp.py build/upstream/clockwork-master/tools/recomp/src build/recomp-titles/src
    if ($LASTEXITCODE -ne 0) { throw 'Could not prepare the recompiler.' }
    # built only when its source has changed
    $sources = (Get-ChildItem build/recomp-titles/src -Recurse -File | Sort-Object FullName | Get-FileHash).Hash -join ' '
    $builtFrom = 'build/tools/recomp-titles.sources'
    if (-not (Test-Path build/tools/recomp-titles.exe) -or -not (Test-Path $builtFrom) -or (Get-Content $builtFrom -Raw).Trim() -ne $sources) {
        Remove-Item $builtFrom -Force -ErrorAction SilentlyContinue
        & build/p/rust/bin/rustc.exe --edition=2024 -C opt-level=2 -C debuginfo=0 --crate-name recomp `
            build/recomp-titles/src/main.rs -o build/tools/recomp-titles.exe
        if ($LASTEXITCODE -ne 0) { throw 'Could not build the recompiler.' }
        Set-Content $builtFrom $sources -Encoding ascii
    }
    }
    # made aside; only the files that changed reach generated/titles (sync_tree.py): the rest isn't compiled again
    $generated = "$work/generated"
    if (Test-Path $generated) { Remove-Item -LiteralPath $generated -Recurse -Force }
    New-Item -ItemType Directory -Path $generated -Force | Out-Null
    & build/tools/recomp-titles.exe emit "$work/x" $generated
    if ($LASTEXITCODE -ne 0) { throw 'recomp could not recompile it' }
    # setjmp/longjmp used as coroutines (tasks with stacks of their own) go through fibers
    & python home_menu/coroutines.py "$work/x/code.bin" $generated
    if ($LASTEXITCODE -ne 0) { throw 'Could not prepare its setjmp/longjmp.' }
    # C++ exceptions: the jumps to their landing pads (home_menu/exceptions.py)
    & python home_menu/exceptions.py wrap "$work/x" $generated
    if ($LASTEXITCODE -ne 0) { throw 'Could not prepare its exceptions.' }
    $env:RECOMP_EXTRA_ENTRIES = ''
    $env:RECOMP_RETURNING = ''
    # its CRO modules, at the addresses ldr:ro maps them at: home_menu/cro_layout/<id>.txt, "<file> <address>"
    # a line; the file in its RomFS, or a path from the repository (system_dumps/...: a system data
    # archive's, as NNID Settings' WebKit)
    # and the ones the program loaded, as it passed them (module.cpp: <title folder>/cro_layout.txt,
    # "cro/<name>_<address>.cro <address>", the file in the title's folder)
    # and every other module of the RomFS at the addresses known (cro.py find): a game with a module per
    # minigame gets all of them at once
    if (-not $SystemApp) {
        $dumps = @((Join-Path $titleFolder 'content.cxi'), (Join-Path $titleFolder 'update.cxi') | Where-Object { Test-Path -LiteralPath $_ })
        & python home_menu/cro.py find $titleFolder "home_menu/cro_layout/$id.txt" "$work/cro" @dumps
        if ($LASTEXITCODE -ne 0) { throw 'Could not look for the modules in its RomFS.' }
    }
    $layouts = @("$work/cro/layout.txt", "home_menu/cro_layout/$id.txt", (Join-Path $titleFolder 'cro_layout.txt')) | Where-Object { Test-Path $_ }
    $list = @()
    $movable = @{} # recompiled for any address (cro.py find): what was learned of them at one isn't needed
    foreach ($layout in $layouts) {
        $inTitle = $layout -eq (Join-Path $titleFolder 'cro_layout.txt')
        foreach ($line in Get-Content $layout) {
            if ($line -notmatch '^\s*(\S+)\s+([0-9a-fA-Fx]+)\s*$') { continue }
            $file, $address = $Matches[1], ($Matches[2] -replace '^0x', '')
            if ($file.StartsWith('*')) { continue } # cro.py find's
            $moves = $address -eq '5a5b0000'
            if ($moves) { $movable[[IO.Path]::GetFileNameWithoutExtension($file) -replace '_5a5b0000$', ''] = $true }
            elseif ($movable[[IO.Path]::GetFileNameWithoutExtension($file) -replace "_$address$", '']) { continue }
            $source = if ($layout -eq "$work/cro/layout.txt") { "$work/cro/$file" } elseif ($inTitle) { Join-Path $titleFolder $file } elseif ($file.StartsWith('system_dumps/')) { $file } else { "$romfs/$file" }
            # with its address: the same module can be listed at several (a New 3DS maps it elsewhere)
            $name = [IO.Path]::GetFileNameWithoutExtension($file)
            if (-not $name.EndsWith("_$address")) { $name = "${name}_$address" }
            $entries = if ($moves) { "$work/cro/$name.entries.txt" } else { Join-Path $titleFolder "cro/$name.entries.txt" } # learned at run time
            $list += "$name|$address|$source|$entries"
        }
    }
    if ($list) { # several at a time (cro.py recompile)
        [IO.File]::WriteAllLines((Join-Path $root "$work/modules.txt"), $list)
        & python home_menu/cro.py recompile "$work/modules.txt" "build/cro/$id" $generated
        if ($LASTEXITCODE -ne 0) { throw 'Could not recompile its modules.' }
    }

    # its plugin on the SD card (Luma3DS: luma/plugins/<id>/*.3gx): recompiled too (home_menu/plugins.cpp)
    $plugin = $null
    if (-not $SystemApp) {
        $plugin = Get-ChildItem -Path (Join-Path $dist "sdmc/luma/plugins/$id") -Filter *.3gx -File -ErrorAction SilentlyContinue | Sort-Object Name | Select-Object -First 1
        if ($plugin) {
            $more = @()
            $image = Join-Path $titleFolder 'plugin.img' # it prepares its code itself: as it was in memory
            if (Test-Path -LiteralPath $image) { $more += $image }
            $learned = Get-ChildItem -Path $titleFolder -Filter 'plugin_*.entries.txt' -File -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -First 1
            if ($learned) { $more += '--learned', $learned.FullName }
            & python home_menu/plugin_code.py $generated "build/plugins/$id" $plugin.FullName @more
            if ($LASTEXITCODE -ne 0) { Write-Host 'Its plugin could not be recompiled: it is interpreted.' }
        }
    }

    # the port's options inside Settings: a button of its first screen and more pages (settings_port.py)
    if ($id -eq '0004001000021000') {
        & python home_menu/settings_port.py hooks $generated
        if ($LASTEXITCODE -ne 0) { throw 'Could not add the port''s options to Settings.' }
        & python home_menu/settings_port.py romfs "system_dumps/system_apps/$id/romfs" (Join-Path $titleFolder 'port-romfs')
        if ($LASTEXITCODE -ne 0) { throw 'Could not make the port''s pages of Settings.' }
    }

    $before = (Get-ChildItem "generated/titles/$id" -File -ErrorAction SilentlyContinue | Sort-Object Name).Name -join ' '
    $written = & python home_menu/sync_tree.py $generated "generated/titles/$id" --own-declarations
    $written | ForEach-Object { Write-Host $_ }
    if ($LASTEXITCODE -ne 0) { throw 'Could not write its code.' }

    # 4. its module
    function Update-HomeBuild { if ($kit) { & python home_menu/installer/prepare_console.py configure } else { cmake build/home-menu | Out-Null } }
    # its update was installed meanwhile (FBI installs one after the other): its code is what runs, start
    # again with it now instead of finishing a module that would have to be built again
    function Test-NewUpdate { -not $SystemApp -and -not $fromUpdate -and (Test-Path -LiteralPath (Join-Path $dist "nand/title/$id/update.cxi")) }
    if (Test-NewUpdate) { & $PSCommandPath $id -SkipInstall -OutputDirectory $OutputDirectory; return }
    # configured again only with other files (CMakeLists.txt lists them), or the first time
    $after = (Get-ChildItem "generated/titles/$id" -File | Sort-Object Name).Name -join ' '
    if ($before -ne $after -or $kit -or -not (Select-String -LiteralPath build/home-menu/build.ninja -Pattern "build title_$id" -SimpleMatch -Quiet)) {
        Update-HomeBuild
        if ($LASTEXITCODE -ne 0) { throw 'Could not configure the HOME Menu build.' }
    }
    # every processor; when it only improves a module the player already has, whatever is running goes first
    if (Test-Path -LiteralPath (Join-Path $dist "titles/$id.dll")) { (Get-Process -Id $PID).PriorityClass = 'BelowNormal' }
    $changed = if ("$written" -match '(\d+) files, (\d+) changed') { [double]$Matches[2] / [Math]::Max(1, [double]$Matches[1]) } else { 1 }
    $compileSize = $changed * (Get-ChildItem "generated/titles/$id" -File | Measure-Object Length -Sum).Sum / 1MB
    $compileAt = Get-Now
    Write-Host "@compile $compileAt $(Format-Number $compileSize)"
    cmake --build build/home-menu --target "title_$id" --parallel $(if ($kit) { Get-NativBuildJobs } else { [Environment]::ProcessorCount })
    if ($LASTEXITCODE -ne 0) { throw "Could not build its module (title_$id)." }
    if ($changed -gt 0.9) { # a whole one: the next ones are foretold with it
        $times = @($codeSize, ($compileAt - $convertAt), $compileSize, ((Get-Now) - $compileAt)) | ForEach-Object { Format-Number $_ }
        Add-Content -LiteralPath build/titles/timings.txt -Value ($times -join ' ') -Encoding ascii
    }
    if (Test-NewUpdate) { & $PSCommandPath $id -SkipInstall -OutputDirectory $OutputDirectory; return }
    New-Item -ItemType Directory -Path (Join-Path $dist 'titles') -Force | Out-Null
    $fresh = Join-Path $dist "titles/$id.new.dll"
    Remove-Item -LiteralPath $fresh -Force -ErrorAction SilentlyContinue
    try {
        Copy-Item -LiteralPath "build/home-menu/home_menu/$id.dll" -Destination (Join-Path $dist "titles/$id.dll") -Force
        $code = Join-Path $titleFolder 'luma-code.bin'
        if (Test-Path -LiteralPath "$code.new") {
            if ((Get-Item -LiteralPath "$code.new").Length) { Move-Item -LiteralPath "$code.new" -Destination $code -Force }
            else { Remove-Item -LiteralPath "$code.new", $code -Force -ErrorAction SilentlyContinue }
        }
    }
    catch { # it is running: the host takes the new one the next time it opens it (native_build.h)
        Copy-Item -LiteralPath "build/home-menu/home_menu/$id.dll" -Destination $fresh -Force
        Write-Host 'The title is running: its new module is used the next time it is opened.'
    }
    if (-not $SystemApp) {
        $used = Join-Path $titleFolder 'native-plugin.3gx'
        if ($plugin) { Copy-Item -LiteralPath $plugin.FullName -Destination $used -Force }
        else { Remove-Item -LiteralPath $used -Force -ErrorAction SilentlyContinue }
    }
    $rebuild = Get-Item -LiteralPath (Join-Path $titleFolder 'rebuild') -ErrorAction SilentlyContinue
    if ($rebuild -and $rebuild.LastWriteTime -lt $started) { Remove-Item -LiteralPath $rebuild.FullName -Force }
    if ($SystemApp -and -not $fromUpdate) { Remove-Item -LiteralPath (Join-Path $titleFolder 'native-update') -Force -ErrorAction SilentlyContinue }
    if ($fromUpdate) {
        Set-Content -LiteralPath (Join-Path $titleFolder 'native-update') -Value 'titles/$id.dll has the update''s code' -Encoding ascii
    }
    Write-Host "Installed natively: $(Join-Path $dist "titles/$id.dll")"
} finally {
    Pop-Location
}
