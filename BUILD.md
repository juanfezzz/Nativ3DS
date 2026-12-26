# Build the native HOME Menu

Windows 10 or 11 x64, with an internet connection for the first build: it downloads its own compiler, Python and the other pinned tools into `build/p`.

You need your own decrypted dumps of the USA HOME Menu (`system_dumps/home_menu`) and of the Instruction Manual applet (`system_dumps/manual_applet`); the console's other applets and applications are taken from `system_dumps/applets` and `system_dumps/system_apps` when they are there (`tools/extract_system_apps.py`). No system data is included.

```bat
build.cmd
```

The first build recompiles the dumps; later ones reuse the recompiled code. To recompile it again, run `home_menu/build.ps1`; `home_menu/build.ps1 -SkipRecompile` never does. The result is `dist/HomeMenu3DS.exe` (Nativ3DS.exe once installed) and the files beside it.

**Games.** Install your own `.cia` files with FBI inside the menu (from `dist/sdmc/cias`) or with `powershell -ExecutionPolicy Bypass -File home_menu/install_title.ps1 <file.cia>`. Each one is recompiled once, in the background, and then opens natively.

**Nintendo DS games.** Put your own dumps (`.nds`) in `dist/sdmc/roms/nds/`: the HOME Menu lists them with their icon and opens them in the same window. They run on [melonDS](https://github.com/melonDS-emu/melonDS) with its free BIOS, so no DS system files are needed; its sources are downloaded by `home_menu/ds/build.ps1` (always the same revision) and built into `dist/titles/DSGame.dll`, which is therefore under the GPL, version 3 or later. Save data goes to `saves/<name>.sav` next to the game. Holding **Start** or **Select** while a game opens shows it at its original size. Homebrew sees the console's SD card (`dist/sdmc`); TWiLight Menu++ works with its 3DS package unpacked there. As on a console, a DS game can't be suspended: HOME asks whether to close it. The question's pictures come from your own TWL_FIRM (`python tools/extract_system_apps.py --category 00040138 --only 00000102 --out system_dumps/firm`); without it a plain one is shown. DS games reach the internet through the PC's connection (connection 1, already set up). **Nintendo DS connections** in the Settings, and DSi-only programs, need your own dumps of a DSi in a folder of `dist` with "bios" in its name: `bios9i`, `bios7i` and the NAND (with its no$gba footer), plus the DS's `bios9` and `bios7`; the NAND is copied, never written.

**Virtual Console.** Virtual Console titles install like any other `.cia`. Game Boy Advance ones run on [mGBA](https://mgba.io/) (0.10.5, MPL-2.0, downloaded and built by `home_menu/ds/build.ps1` into `dist/titles/GBAGame.dll`, no BIOS needed) and look as on the console: enlarged on the upper screen, or at their original size if **Start** or **Select** is held while they open; HOME asks whether to close them.

**In a program.** **Home** or a controller's **Guide** button opens the HOME Menu over it, as on the console; HOME again or **Reanudar** goes on, **Manual** opens its e-manual and **Salir** closes it. **F9** changes how the screens are placed, **Tab** swaps them, **F3** is the 3D mode, **F7** recentres the motion controls, **F8** Rosalina, **F11** the full screen and **F12** a screenshot. The rest is in the console's Settings, under **Opciones del port**.

**The installer.** After a build, `powershell -ExecutionPolicy Bypass -File home_menu/installer/make_installer.ps1` makes `build/nativ3ds/InstalarNativ3DS.exe`: one file with the compiled runtime, the compiler and the scripts, and nothing made from the dumps (`make_kit.py` refuses it otherwise). `tools/export_source.py <folder>` copies the source to publish and refuses anything personal.
