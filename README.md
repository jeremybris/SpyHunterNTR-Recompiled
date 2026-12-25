# SpyHunter: Nowhere to Run (Xbox), native PC port

An unofficial Windows and Linux build of the original Xbox game (USA, title 4D570037), made by static recompilation with
[Xbox XBE Recomp](https://github.com/TGP482/XboxXBE-Recomp). The game's own x86 code is translated to C++ and built as
64-bit code; the Xbox kernel, Direct3D 8 and DirectSound are implemented natively. No game data is included: you need
your own copy.

State: the menus, movies, saves and the first mission run, with sound, at the game's own 30 frames a second. Finishing the
first mission and the missions after it are untested. The Linux build has only been run on a software Vulkan driver under
X11, through the first mission: a real graphics card, Wayland, a controller and the Steam Deck are untested.

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

## Play

1. Download `SpyHunterNTR-<version>-Windows-x64.zip` or, for Linux, `SpyHunterNTR-<version>-Linux-x64.AppImage` or `.tar.xz` from the
   [releases](https://github.com/jeremybris/SpyHunterNTR-Recompiled/releases). Extract all of a zip or tar.xz to a folder you can write to.
2. Put your own copy of the USA Xbox game in the `assets` folder beside the exe: its disc image (.iso), or its extracted files.
3. Run `SpyHunterNTR.exe`, or `./SpyHunterNTR` on Linux. The first start builds the game's code for your PC, which takes a few minutes and happens once.

On Linux the game needs a 64-bit system with glibc 2.35 or newer (Ubuntu 22.04, Debian 12, SteamOS 3) and a graphics driver
with Vulkan 1.3. The compiler for the first start is in the download. HDR output and the DirectX renderers are Windows only.

The AppImage is the same game in one file. Allow it to run (`chmod +x`), make a folder named `assets` beside it for your
copy of the game, and start it. It keeps its settings, saves, logs and built code in `~/.local/share/SpyHunterNTR`
(or `$XDG_DATA_HOME/SpyHunterNTR`), unless `--data` names another folder.

F10 opens the settings (display mode,
render resolution, MSAA, anisotropic filtering, renderer, sound). Saves are in
`hdd` beside the exe.

The same settings are in the game: Options, then Recomp, from the main menu or the pause menu. Left and right change a
row, at once, and the choice is kept. "Widescreen" switches between the game's own 16:9 mode and 4:3; the menus and most
of the on-screen display are stretched in 16:9, as on the console.

The HDR page needs HDR turned on in Windows for the display. "Paper White" is how bright ordinary white is and "Peak
Brightness" how bright the brightest highlights get, both in nits; "Brightness: Automatic" takes both from Windows and
the display.

The game starts in borderless fullscreen. The mouse cursor is hidden in both fullscreen modes, except over the F10 panel.

"Quit to Desktop" in the main menu and the pause menu closes the game. The pause menu's own "Quit Game" goes to the main
menu, as on the console.

The logo video at start-up is skipped. To see it, turn off "Skip intro video" on F10, or set `skip_intro = false` in
`settings.toml` beside the exe.

An Xbox, PlayStation or Switch controller works as on the console. The keyboard is always controller 1 too:

| Keys | Xbox control | In the car |
|---|---|---|
| W A S D | Left stick | Steer |
| Space | A | Accelerate |
| Q | X | Brake, reverse |
| C | Right trigger | Machine guns |
| Z | Left trigger | Missiles |
| E / R | B / Y | Tire spikes / - |
| Enter / Backspace | START / BACK | |
| I J K L, arrows | Right stick, D-pad | |

### RecompLauncher and other launchers

`recomplauncher.json` tells [RecompLauncher](https://recomplauncher.com) how to set the game up from your copy, build its
code, show these settings and back up the saves. Started by the launcher, the game keeps everything it writes in the
launcher's data folder instead of beside the exe. The same works by hand:

- `--game <path>`: the disc image (.iso) or the folder of its files, instead of the `assets` folder
- `--data <folder>`: where settings, saves, logs, caches and the built code go, instead of beside the exe
- `--prepare`: builds the game's code with no window, printing its progress, and exits

`release.bat v1.0.0` packs a release zip with that file in it, `./release.sh v1.0.0 --llvm /usr/lib/llvm-15` the Linux archive.
`./appimage.sh SpyHunterNTR-v1.0.0-Linux-x64.tar.xz --runtime <file>` makes the AppImage from that archive.

## Build

Needs Visual Studio 2022 with C++, Clang and CMake, or LLVM. Get the source, extract the disc image, then build:

    git clone https://github.com/jeremybris/SpyHunterNTR-Recompiled.git
    cd SpyHunterNTR-Recompiled
    python tools\xiso.py extract "<your image>.iso" assets
    tools\build.bat

The game is then `out\build\release\SpyHunterNTR.exe`, which reads it from `assets`. `tools\build.bat -j 8` limits the jobs. The first build takes several minutes, a change to `config\game.toml` about one.

On Linux, with clang, lld, cmake, ninja, git and the packages named at the top of `build.sh`:

    python3 tools/xiso.py extract "<your image>.iso" assets
    ./build.sh

The game is then `out/build/linux-release/SpyHunterNTR`.

## What this game needed

- `config/game.toml`, lines marked "by hand": library functions the SDK's scan does not find in this image, named from
  the `.XTLID` table and the stream object's function table, and one function reached only through a pointer.
- `sdk/runtime/kernel/files.cpp`: file information class 6. `GetFileInformationByHandle` fails without it, and the game
  then calls every saved profile damaged.
- `src/game/hooks.cpp`: the game's 16:9 mode follows the "Widescreen" setting, and the picture is shown in that shape. Its
  4:3 mode is set for the narrower picture of a tube TV (1.21), corrected here to 4:3.
- `src/game/recomp_menu.cpp`: the Recomp pages, built with the game's own menu functions.
- `sdk/runtime/app` and `sdk/runtime/gpu/backend_common.cpp`: HDR output's white and peak as settings. `tools/hdrmeter.cpp`
  measures what the window sends to the display.
- `sdk/runtime/gpu/shader_builds.cpp`: compiled shaders are kept in `shadercache`, so an effect is compiled once and not at
  every start. A gap between two frames over 60 ms is a "Hitch" line in `logs\spyhunterntr.log`, with its cause.
- `sdk/runtime/app/linux.cpp`, `sdk/runtime/app/game_code_posix.cpp`, `sdk/runtime/audio/sdl_audio.cpp` and
  `sdk/runtime/compat/linux`: the Linux window, setup step, sound and stand-ins for the Windows headers.
- `sdk` is the upstream commit named in `sdk/UPSTREAM_COMMIT` plus the local changes of the MX Unleashed port, marked "local change".

## Test tools

- `tools\capture.ps1 -At 20,40 -Name x -Script tools\drive.txt -Verbose2`: scripted run, frames to `analysis\x-<s>.png`
- `tools\sheet.py x`: contact sheet; `tools\winshot.ps1`: the window as shown; `tools\crashline.py`: a crash's function
- `tools\missingfuncs.py`: code pointers the recompiler has no function for

## Credits

[Xbox XBE Recomp](https://github.com/TGP482/XboxXBERecomp) by TGP482, in `sdk` under its MIT licence (`sdk/LICENSE`); the
libraries it uses are listed in `sdk/THIRD_PARTY.txt`. The AppImage starts with the
[AppImage runtime](https://github.com/AppImage/type2-runtime).

This project is not affiliated with or endorsed by the game's developers or publishers. SpyHunter is a trademark of its
owner.
