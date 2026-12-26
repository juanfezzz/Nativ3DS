<div align="center">

<img src="docs/banner.png" alt="Nativ3DS" width="820">

<br>

**The HOME Menu, applets, applications and games of your own Nintendo 3DS, recompiled as native Windows programs.**

![Windows 10 | 11](https://img.shields.io/badge/Windows-10%20%7C%2011-e60026?style=flat-square)
![C++](https://img.shields.io/badge/C%2B%2B-787a82?style=flat-square)
![Vulkan](https://img.shields.io/badge/Vulkan-787a82?style=flat-square)
[![MIT license](https://img.shields.io/badge/license-MIT-787a82?style=flat-square)](LICENSE)

[Features](#features) · [Install](#install) · [Español](#español) · [Build it](BUILD.md) · [Legal notice](#legal-notice)

</div>

---

Not an emulator of the 3DS: its code is recompiled for your processor on your own PC, from **your own** console's files, and so is each game that you install.

> [!IMPORTANT]
> **It contains nothing of Nintendo's**: no code, pictures, sounds, keys or games, and it doesn't download any. What the installer makes from your files is yours alone: don't share the installed folder.

## Features

| | |
|---|---|
| **The whole console** | HOME Menu, System Settings, Mii Maker, StreetPass Mii Plaza, Camera, Sound, Internet Browser, Friend List and more |
| **The launcher** | Every game in one window, with a page of its own (play time, save copies, mods, screenshots), a controller and desktop shortcuts. Covers, banners and logos from [SteamGridDB](https://www.steamgriddb.com) with your own free key: only the games' names are sent there |
| **Your screens** | Both in one window, in several layouts, or the lower one on an Android phone ([`phone/`](phone)) |
| **Your way** | Resolution, filters, stereoscopic 3D, controls and gyroscope, for everything or for one game |
| **Homebrew** | FBI, `.3dsx`, LayeredFS, cheats, plugins and the Rosalina menu, as with Luma3DS |
| **Other consoles** | Nintendo DS games (with melonDS) and Game Boy Advance Virtual Console (with mGBA) |

## Install

**You need** Windows 10 or 11 (64 bits), a graphics card with Vulkan, 8 GB free while it installs, and the system files from a USA-region 3DS console that you own (for now, only USA system titles are supported). A processor with AVX2 is recommended.

1. **Your console's files.** The `title` folder of its system memory, copied from your own console. If they are encrypted, you also need your own `aes_keys.txt`.
2. **FBI.** Download `FBI.cia`, a free program, from [its page](https://github.com/Steveice10/FBI/releases).
3. **The installer.** Open `Nativ3DS-Installer-…-win64.exe` and follow it. It finds those files by itself, or asks for them.
4. **Your games.** Dump the games you own, as `.cia` files, with GodMode9 on your console; put them in `sdmc/cias` and install them with FBI. Each is prepared once, by itself. Dumps of your DS cartridges (`.nds`) go in `sdmc/roms/nds`.

## Español

**El Menú HOME, los applets, las aplicaciones y los juegos de tu propia Nintendo 3DS, convertidos en programas nativos de Windows.**

No es un emulador de 3DS: su código se recompila para tu procesador, en tu PC y con los archivos de **tu** consola. No incluye nada de Nintendo ni lo descarga.

1. **Los archivos de tu propia consola** (por ahora solo funcionan los de la región de EE. UU.): la carpeta `title` de su memoria interna, copiada de tu propia consola. Si están cifrados, también necesitas tu `aes_keys.txt`.
2. **FBI:** descarga `FBI.cia`, un programa libre, de [su página](https://github.com/Steveice10/FBI/releases).
3. **El instalador:** abre `Nativ3DS-Installer-…-win64.exe` y sigue los pasos.
4. **Tus juegos:** vuelca los que tengas, como `.cia`, con GodMode9 en tu consola; ponlos en `sdmc/cias` e instálalos con FBI. Los volcados de tus cartuchos de DS (`.nds`) van en `sdmc/roms/nds`.

No compartas la carpeta instalada: contiene archivos hechos a partir de los de tu consola.

## Source and license

[BUILD.md](BUILD.md) says how to build it. The [MIT license](LICENSE) covers **only the original source code of this project**. It does not cover, and gives no right over, what is made on your PC from your console's files: the recompiled programs and everything taken from them remain their owners', and may not be distributed.

It stands on Clockwork, SDL, ENet and others ([licenses/](licenses/)). `DSGame.dll` contains melonDS and `GBAGame.dll` contains mGBA (MPL 2.0) with code of ours under the GPL, so both are under the GPL, version 3 or later; `home_menu/ds/build.ps1` fetches their sources, always the same revision. The full texts are in [licenses/](licenses/), and the installer puts them all in the `licenses` folder of the installation. The installer also carries the free substitutes of the system font and Mii data made by [citra_system_archives](https://github.com/B3n30/citra_system_archives) (GPL 2), and the LLVM, CMake, Ninja and Python tools it builds with.

The Rosalina menu and the homebrew features (LayeredFS, cheats, plugins) recreate those of [Luma3DS](https://github.com/LumaTeam/Luma3DS), and the `.3gx` plugin support those of its Plugin Loader. They were written for this project, which is not part of Luma3DS nor endorsed by its authors. Thanks to them, and to the 3DS homebrew community whose work and documentation made this possible.

## Legal notice

This is an independent, open-source project. It is not affiliated with, authorised by or endorsed by Nintendo. Nintendo 3DS, StreetPass, amiibo and the other names are trademarks of their owners and are used here only to say what the software works with.

It includes **no system files, cryptographic keys, games or other copyrighted material** of Nintendo's or of any game's publisher, and it doesn't help to get them. You must supply your own, from a console and games you own, and make sure that the law where you live lets you do so. Don't ask for or share such files in this project's issues.

The software comes "as is", without warranty of any kind.
