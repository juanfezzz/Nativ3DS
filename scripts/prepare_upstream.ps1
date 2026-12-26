# What the build takes from others, each pinned and checked: Clockwork (the recompiler and the runtime) and SDL.
# Into build/upstream; nothing is downloaded again
. "$PSScriptRoot/common.ps1"
$upstream = Join-Path $ProjectRoot 'build/upstream'
New-Item -ItemType Directory -Path $upstream -Force | Out-Null
$commit = '3047d9e990be4ac2c84174cb570dfec569c882e9'
$clockwork = Get-NativVerifiedArchive 'clockwork-pinned.zip' `
    "https://codeload.github.com/watchmakerers/clockwork/zip/$commit" `
    '7923E82994E3A06F7AA17DFDB2A6E25A608E3495227BAF1A0FDBCC32DFBE1DED' $upstream
$sdl = Get-NativVerifiedArchive 'SDL3-devel-3.4.0-VC.zip' `
    'https://github.com/libsdl-org/SDL/releases/download/release-3.4.0/SDL3-devel-3.4.0-VC.zip' `
    '4489BA0070B8CE047B8717E4B71FA7E35AC71362E7A6BB2A90A7A27F624B3D5D' $upstream

if (!(Test-Path -LiteralPath "$upstream/clockwork-master/tools/recomp/src/main.rs")) {
    Expand-NativArchive $clockwork $upstream
    New-Item -ItemType Directory -Force -Path "$upstream/clockwork-master" | Out-Null
    Copy-Item -Path "$upstream/clockwork-$commit/*" -Destination "$upstream/clockwork-master" -Recurse -Force
}
if (!(Test-Path -LiteralPath "$upstream/SDL3-3.4.0/cmake/SDL3Config.cmake")) {
    Expand-NativArchive $sdl $upstream
}
