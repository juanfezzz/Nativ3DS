# Building Nativ3DS

You need Windows 10 or 11 (64 bits) and, for the first build, an internet connection: it downloads its own compiler, Python and the other pinned tools into `build/p`.

## Your console's files

No system data is included. Everything below must be **dumped by you from a USA-region console that you own**, decrypted:

| Folder | What goes there |
|---|---|
| `system_dumps/home_menu` | The HOME Menu |
| `system_dumps/manual_applet` | The Instruction Manual applet |
| `system_dumps/applets`, `system_dumps/system_apps` | Optional: the other applets and applications (`tools/extract_system_apps.py`) |

## Build

```bat
build.cmd
```

The result is `dist/Nativ3DS.exe` and the files beside it. The first build recompiles the dumps; later ones reuse the recompiled code.

- `home_menu/build.ps1` recompiles the dumps again.
- `home_menu/build.ps1 -SkipRecompile` never does.

## Games

Only with dumps that you made of games that you own.

### Nintendo 3DS (`.cia`)

Put them in `dist/sdmc/cias` and install them with FBI inside the HOME Menu, or run:

```bat
powershell -ExecutionPolicy Bypass -File home_menu/install_title.ps1 <file.cia>
```

Each one is recompiled once, in the background, and then opens natively.

### Nintendo DS (`.nds`)

Put them in `dist/sdmc/roms/nds`: the HOME Menu lists them with their icon and opens them in the same window.

- **Emulator:** they run on [melonDS](https://github.com/melonDS-emu/melonDS). `home_menu/ds/build.ps1` downloads its sources, always the same revision, and builds them into `dist/titles/DSGame.dll`, which is therefore under the GPL, version 3 or later.
- **BIOS:** none is needed. If your own DS's is there (see *DSi*), it is used instead of the free one.
- **Save data:** `saves/<name>.sav`, next to the game.
- **Original size:** hold **Start** or **Select** while the game opens.
- **HOME:** as on a console, a DS game can't be suspended, and HOME asks whether to close it. The question's pictures come from your own TWL_FIRM; without it, a plain one is shown:
  `python tools/extract_system_apps.py --category 00040138 --only 00000102 --out system_dumps/firm`
- **Internet:** through the PC's connection (connection 1, already set up).
- **Homebrew:** it sees the console's SD card (`dist/sdmc`). TWiLight Menu++ works with its 3DS package unpacked there.
- **DSi:** DSi-only programs, and *Nintendo DS Connections* in System Settings, need your own dumps of a DSi in a folder of `dist` with "bios" in its name: `bios9i`, `bios7i` and the NAND (with its no$gba footer), plus the DS's `bios9` and `bios7`. The NAND is copied, never written.

### Virtual Console

These titles install like any other `.cia`. The Game Boy Advance ones run on [mGBA](https://mgba.io/) 0.10.5 (MPL 2.0), which `home_menu/ds/build.ps1` downloads and builds into `dist/titles/GBAGame.dll`.

- No BIOS is needed.
- They are enlarged on the upper screen, as on the console; hold **Start** or **Select** while one opens for its original size.
- HOME asks whether to close them.

## In a program

**Home**, or a controller's **Guide** button, opens the HOME Menu over the program, as on the console. There:

| Button (English / Spanish) | |
|---|---|
| **Resume / Reanudar** | Goes back to the program, as HOME does |
| **Manual** | Opens its electronic manual |
| **Close / Salir** | Closes it |

| Key | |
|---|---|
| **F2** | An Android phone as the touch screen |
| **F3** | 3D mode |
| **F5** | Frames per second |
| **F7** | Centres the motion controls |
| **F8** | Rosalina menu |
| **F9** | Changes how the screens are placed |
| **Tab** | Swaps the screens |
| **F11** | Full screen |
| **F12** | Screenshot |

The rest is in the console's System Settings, under **Port options / Opciones del port**.

## The installer

After a build:

```bat
powershell -ExecutionPolicy Bypass -File home_menu/installer/make_installer.ps1
```

It makes, in `build/nativ3ds`, with the version in `VERSION`:

- `Nativ3DS-Installer-v0.9.0-win64.exe`: one file with the compiled runtime, the compiler and the scripts. It holds nothing made from the dumps: `make_kit.py` refuses it otherwise.
- `Nativ3DS-TouchScreen-v0.9.0-android.apk`: the phone's app, which `phone/build.ps1` makes first.
- `SHA256SUMS.txt`: to check both.

`tools/export_source.py <folder>` copies the source to publish, and refuses anything personal.
