# Nativ3DS

The Nintendo 3DS' HOME Menu, its applets and its applications as native Windows programs, made on your PC from **your own** console's files. No 3DS emulator: the console's code is recompiled for your processor, and so is each game you install.

- Both screens in one window, in several layouts, or the lower one on an Android phone (`phone/`).
- System Settings, Mii Maker, StreetPass Mii Plaza, Camera, Sound, Internet Browser, Friend List and the rest, as on the console.
- FBI, homebrew (`.3dsx`), LayeredFS, cheats, plugins and the Rosalina menu, as with Luma3DS.
- Nintendo DS games (with melonDS) and Game Boy Advance Virtual Console (with mGBA).

**It contains nothing of Nintendo's**: no code, pictures, sounds, keys or games, and it doesn't download any. The installer takes them from the files you already have, and what it makes from them is yours alone: don't share the installed folder.

## Install

1. Have your American 3DS' system files in Azahar or AzaharPlus (or copy its `title` folder). If they are encrypted, `aes_keys.txt` must be with them, in `sysdata`.
2. Open `InstalarNativ3DS.exe` (in Releases) and follow it. It finds those files by itself or asks for their folder, and asks for `FBI.cia`, a free program that you download from [its page](https://github.com/Steveice10/FBI/releases). It takes about 15 minutes on a 6-core PC and needs 8 GB free meanwhile.
3. When it ends, the console starts with its first setup. Put your own `.cia` files in `sdmc/cias` and install them with FBI: each is prepared once, by itself.

Windows 10 or 11 of 64 bits, a processor with AVX2 recommended and a graphics card with Vulkan.

## En español

Nativ3DS convierte el Menú HOME, los applets y las aplicaciones de **tu** Nintendo 3DS en programas nativos de Windows, y también cada juego que instales. No incluye nada de Nintendo: el instalador lo prepara todo en tu PC con los archivos que ya tienes en Azahar o AzaharPlus (de una consola americana). Descarga `FBI.cia` de [su página](https://github.com/Steveice10/FBI/releases), abre `InstalarNativ3DS.exe`, sigue los pasos y, al terminar, instala tus `.cia` con FBI desde la carpeta `sdmc/cias`. No compartas la carpeta instalada.

## Source and license

[BUILD.md](BUILD.md) says how to build it. The [MIT license](LICENSE) covers **only the original source code of this project**. It does not cover, and gives no right over, what is made on your PC from your console's files: the recompiled programs and everything taken from them remain their owners', and may not be distributed.

It stands on Clockwork, SDL, ENet and others ([licenses/](licenses/)). `DSGame.dll` contains melonDS and `GBAGame.dll` contains mGBA (MPL 2.0) with code of ours under the GPL, so both are under the GPL, version 3 or later; `home_menu/ds/build.ps1` fetches their sources, always the same revision. The installer also carries the free substitutes of the system font and Mii data made by [citra_system_archives](https://github.com/B3n30/citra_system_archives) (GPL 2), and the LLVM, CMake, Ninja and Python tools it builds with.

## Legal notice

This is an independent, open-source project. It is not affiliated with, authorised by or endorsed by Nintendo. Nintendo 3DS, StreetPass, amiibo and the other names are trademarks of their owners and are used here only to say what the software works with.

It includes **no system files, cryptographic keys, games or other copyrighted material** of Nintendo's or of any game's publisher, and it doesn't help to get them. You must supply your own, from a console and games you own, and make sure that the law where you live lets you do so. Don't ask for or share such files in this project's issues.

The software comes "as is", without warranty of any kind.
