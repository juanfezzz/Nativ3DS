<div align="center">

<img src="docs/banner.png" alt="Nativ3DS" width="820">

<br>

**The HOME Menu, applets, applications and games of your own Nintendo 3DS, recompiled as native Windows programs.**

![Windows 10 | 11](https://img.shields.io/badge/Windows-10%20%7C%2011-e60026?style=flat-square)
![C++](https://img.shields.io/badge/C%2B%2B-787a82?style=flat-square)
![Vulkan](https://img.shields.io/badge/Vulkan-787a82?style=flat-square)
[![MIT license](https://img.shields.io/badge/license-MIT-787a82?style=flat-square)](LICENSE)

**[Website](https://juanfezzz.github.io/Nativ3DS/)** · **[Compatibility](https://juanfezzz.github.io/Nativ3DS/compatibility.html)** · [Features](#features) · [Launcher](#the-launcher) · [Options](#options) · [Controls](#controls) · [Install](#install) · [Español](#español) · [Build it](BUILD.md) · [Legal notice](#legal-notice)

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

### Quality of life

- **HOME at any time.** A 3DS game stays suspended behind the HOME Menu, as on the console, and goes on where it was
- **Straight into a game** from the launcher or its desktop shortcut, in full screen if you like, and back to the launcher when you close it
- **Install and forget.** Each game is prepared once, in the background, with the time left on the screen. If code turns up that was not prepared, the game keeps running and is improved when you close it
- **Two screens, five layouts**, swapped with one key, with the resolution of the console or up to four times it
- **Type with your keyboard** in the console's own on-screen keyboard, paste included
- **Your PC's hardware is the console's:** webcam, microphone, controller, gyroscope (or the mouse), internet connection and clock
- **amiibo** from your own files, with F6
- **Screenshots** with F12, of both screens or only one, in the console's own album
- **Play Coins** by walking in your games or shaking a controller
- **Save copies** made and restored only when you ask, each with a note; restoring one keeps what was there before
- **Settings for one game** that don't touch the others
- **Local play** between two windows on the same PC, Download Play included
- **Discord** shows what you are playing, if you want it to

## The launcher

| | |
|---|---|
| **Home** | The game you choose in the middle, over the colours of its artwork, with its time played, and what you play in a row of covers |
| **Library and Programs** | All your games, with search, favourites and pinned games; homebrew and the console's applications apart |
| **A page for each game** | Its 3D logo moving and sounding as on the console, time played and sessions, save copies, mods and cheats, screenshots, manual, soundtrack and what the game is about ([GameTDB](https://www.gametdb.com)) |
| **Artwork** | Covers, banners and logos from [SteamGridDB](https://www.steamgriddb.com), and a gallery to choose others |
| **Install** | Open or drag `.cia`, `.3dsx`, `.nds` and `.dsi` files onto the window |
| **Friends** | Your 3DS friends and what they are playing, with your own console's files (optional) |
| **Your console** | Your Mii and your console's name, its own sounds, and music from the HOME Menu, the eShop application or your own songs |
| **Phone** | Installs and connects the app that makes an Android phone the touch screen |

## Options

They are in the launcher, with a live preview, and most of them also in System Settings, under «Port options». Those marked with ★ can be different for each game.

| | |
|---|---|
| **Screens** | Layout ★ (side by side, one above the other, one large and one small, one in the corner, only one), swap ★, background ★, full screen for the launcher, the HOME Menu and the games |
| **Picture** | Sharpness ★ (automatic, ×1 to ×4), filter ★ (normal, smooth, sharp pixels, LCD screen), stereoscopic 3D ★ (red and cyan, side by side), FPS counter |
| **Controls** | Every button on the keyboard and the controller ★ (in «Port options»), motion controls ★ and their sensitivity, stick dead zone, vibration in the DS and GBA games that have it |
| **Console** | Volume, model (3DS or New 3DS), microphone, camera, DS and DSi BIOS files |
| **Launcher** | Sounds, music, Discord, desktop shortcuts, open the HOME Menu directly, come back when a game closes |

## Controls

A controller is used by where its buttons are: **A is the right one and B the lower one**, as on the console, whatever is written on them. These are the defaults.

| Console | Keyboard | Controller |
|---|---|---|
| Circle Pad | W A S D | Left stick |
| +Control Pad | Arrows | D-pad |
| A / B / X / Y | K / J / I / U | Right / lower / upper / left button |
| L / R | Q / E | Shoulder buttons |
| ZL / ZR | 1 / 3 | Triggers |
| C-Stick | T F G H | Right stick |
| START / SELECT | Enter / Backspace | Start / Back |
| HOME | Home | Guide |
| Touch screen | Mouse | Android phone |
| Tilt the console | Right button of the mouse, held | Gyroscope, or the phone's |

| Shortcut | |
|---|---|
| **F2** | Connect the phone as the touch screen |
| **F3** | Stereoscopic 3D |
| **F5** | FPS counter |
| **F6** | Choose an amiibo |
| **F7** | Centre the gyroscope |
| **F8**, or L + Down + SELECT | Rosalina menu |
| **F9** | Next screen layout |
| **Tab**, or press the right stick | Swap the screens |
| **F11** | Full screen |
| **F12** | Screenshot (with ↑ only the upper screen, with ↓ only the lower one) |
| **Alt + F4** | Close, as with the POWER button: the console saves its own data first. Save in your game before |

| In the launcher | Keyboard | Controller |
|---|---|---|
| Choose / back | Enter / Esc | A / B |
| Game's page / options | F2 / F3 | Y / X |
| Next page | Tab | L / R |
| Friends | F4 | Select |
| Open the HOME Menu | F1 | Start |

## Install

**You need** Windows 10 or 11 (64 bits), a graphics card with Vulkan, 8 GB free while it installs, and the system files from a USA-region 3DS console that you own (for now, only USA system titles are supported). A processor with AVX2 is recommended.

1. **Your console's files.** The `title` folder of its system memory, copied from your own console. If they are encrypted, you also need your own `aes_keys.txt`.
2. **FBI.** Download `FBI.cia`, a free program, from [its page](https://github.com/Steveice10/FBI/releases).
3. **The installer.** Open `Nativ3DS-Installer-…-win64.exe` and follow it. It finds those files by itself, or asks for them.
4. **Your games.** Dump the games you own, as `.cia` files, with GodMode9 on your console; put them in `sdmc/cias` and install them with FBI. Each is prepared once, by itself. Dumps of your DS cartridges (`.nds`) go in `sdmc/roms/nds`.

## Español

**El Menú HOME, los applets, las aplicaciones y los juegos de tu propia Nintendo 3DS, convertidos en programas nativos de Windows.**

No es un emulador de 3DS: su código se recompila para tu procesador, en tu PC y con los archivos de **tu** consola. No incluye nada de Nintendo ni lo descarga.

### Lo que te hace la vida más fácil

- **HOME en cualquier momento:** el juego de 3DS se queda suspendido detrás del menú y sigue donde estaba
- **Directo al juego** desde el launcher o su acceso directo, y de vuelta al launcher al cerrarlo
- **Cada juego se prepara una vez**, en segundo plano y con el tiempo que falta en pantalla
- **Cinco disposiciones de pantalla**, y hasta cuatro veces la resolución de la consola
- **Escribe con el teclado del PC** en el teclado de la consola, también pegando
- **Cámara, micrófono, mando, giroscopio e internet** de tu PC; amiibo desde tus propios archivos
- **Capturas** con F12, **Monedas de juego** caminando en tus juegos y **copias de tus partidas** solo cuando tú quieras
- **Ajustes para un solo juego**, juego local entre dos ventanas y Discord

**El launcher** reúne tus juegos con portadas, buscador y favoritos. Cada uno tiene su página: logo 3D, tiempo jugado, copias de la partida, mods y trucos, capturas, manual y banda sonora. Instala archivos `.cia`, `.3dsx`, `.nds` y `.dsi` arrastrándolos, muestra a tus amigos de 3DS y se maneja con mando.

**Las opciones** (pantallas, nitidez, filtros, 3D, giroscopio, volumen, modelo de consola, micrófono, cámara y más) están en el launcher, y casi todas también en Configuración → «Opciones del port», donde además se cambian los botones.

### Controles

En el mando cuenta la posición: **A es el botón de la derecha y B el de abajo**, como en la consola.

| Consola | Teclado | Mando |
|---|---|---|
| Botón deslizante | W A S D | Palanca izquierda |
| Cruceta | Flechas | Cruceta |
| A / B / X / Y | K / J / I / U | Derecha / abajo / arriba / izquierda |
| L / R | Q / E | L / R |
| ZL / ZR | 1 / 3 | Gatillos |
| Palanca C | T F G H | Palanca derecha |
| START / SELECT | Intro / Retroceso | Start / Select |
| HOME | Inicio | Guía |
| Pantalla táctil | Ratón | Teléfono Android |
| Inclinar la consola | Clic derecho mantenido | Giroscopio, o el del teléfono |

| Atajo | |
|---|---|
| **F2** | Conectar el teléfono como pantalla táctil |
| **F3** | Imagen 3D |
| **F5** | Contador de FPS |
| **F6** | Elegir un amiibo |
| **F7** | Centrar el giroscopio |
| **F8**, o L + abajo + SELECT | Menú Rosalina |
| **F9** | Cambiar la disposición de las pantallas |
| **Tab**, o pulsar la palanca derecha | Intercambiar las pantallas |
| **F11** | Pantalla completa |
| **F12** | Captura (con ↑ solo la superior, con ↓ solo la inferior) |
| **Alt + F4** | Cerrar. Guarda antes dentro del juego |

| En el launcher | Teclado | Mando |
|---|---|---|
| Elegir / volver | Intro / Esc | A / B |
| Página del juego / opciones | F2 / F3 | Y / X |
| Página siguiente | Tab | L / R |
| Amigos | F4 | Select |
| Abrir el Menú HOME | F1 | Start |

### Instalación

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
