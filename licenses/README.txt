What Nativ3DS is made of, and under which license. The full texts are in this folder.

Nativ3DS' own source code                    MIT (LICENSE, in the source tree)
titles/DSGame.dll                            GPL 3.0 or later (GPL-3.0.txt): melonDS and our code in home_menu/ds
titles/GBAGame.dll                           GPL 3.0 or later (GPL-3.0.txt): mGBA, itself under the MPL 2.0 (mGBA.txt), and our code in home_menu/ds
Nativ3DS Launcher.exe: its letters           SIL Open Font License 1.1 (PlusJakartaSans.txt): Plus Jakarta Sans
Nativ3DS Launcher.exe: its small pictures    MIT (Phosphor.txt): Phosphor Icons
shared-font.bcfnt, mii.romfs                 GPL 2.0 (GPL-2.0.txt): citra_system_archives, https://github.com/B3n30/citra_system_archives
Clockwork, SDL, ENet, Xbyak, CityHash,
Luigi's Mansion 2 Recompiled, winpthreads,
the MinGW-w64 runtime                        their own (the files with their names)
kit/build/p: LLVM, CMake, Ninja, Python      their own (LLVM.txt, CMake.txt, Python.txt; Ninja: Apache 2.0, the same text as in LLVM.txt)

Source of the two GPL programs: our part is in home_menu/ds of the source tree (in an installation, kit/home_menu/ds),
with build.ps1, which fetches the exact revisions of melonDS (https://github.com/melonDS-emu/melonDS) and mGBA
(https://github.com/mgba-emu/mgba) and builds both.
