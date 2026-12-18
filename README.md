rbGBA
=====

rbGBA is an emulator for running Game Boy Advance games, as well as Game Boy and Game Boy Color games. It is based on [mGBA](https://github.com/mgba-emu/mgba) by Jeffrey Pfau and extends it with **2–4 player online GBA rollback netplay** and **Second-Instance Run-Ahead** input latency reduction.

Source code and updates for rbGBA can be found on [GitHub](https://github.com/marulian/rbGBA). For the upstream mGBA project, visit [mgba.io](https://mgba.io/).

Features
--------

- **Online GBA rollback netplay (2–4 players)** over Direct UDP (Host-Star input relay, deterministic lockstep link cable, rollback and state resync, paired/asymmetric ROM and save-file synchronization, isolated per-player view and input).
- **Second-Instance Run-Ahead** (up to 6 frames) for GBA and GB/GBC in the SDL/OpenGL frontend (software renderer, OpenGL, and `threadedVideo`), including threaded shadow run-ahead compatible with 2–4 player netplay.
- **Built-in Desktop UI (`rbGBA`)**: Single-player ROM launcher with recent ROMs, 2–4P GBA netplay host/join setup, live lobby progress, in-game menu bar, and rollback/FPS HUD overlay (while preserving full CLI support).
- Highly accurate Game Boy Advance hardware support[<sup>[1]</sup>](#missing).
- Game Boy/Game Boy Color hardware support.
- Fast emulation. Known to run at full speed even on low end hardware, such as netbooks.
- Qt and SDL ports for a heavy-weight and a light-weight frontend.
- Local (same computer) link cable support.
- Save type detection, even for flash memory size[<sup>[2]</sup>](#flashdetect).
- Support for cartridges with motion sensors and rumble (only usable with game controllers).
- Real-time clock support, even without configuration.
- Solar sensor support for Boktai games.
- Game Boy Camera and Game Boy Printer support.
- A built-in BIOS implementation, and ability to load external BIOS files.
- Scripting support using Lua.
- Turbo/fast-forward support by holding Tab.
- Rewind by holding Backquote.
- Frameskip, configurable up to 10.
- Screenshot support.
- Cheat code support.
- 9 savestate slots. Savestates are also viewable as screenshots.
- Video, GIF, WebP, and APNG recording.
- e-Reader support.
- Remappable controls for both keyboards and gamepads.
- Loading from ZIP and 7z files.
- IPS, UPS and BPS patch support.
- Game debugging via a command-line interface and GDB remote support, compatible with Ghidra and IDA Pro.
- Configurable emulation rewinding.
- Support for loading and exporting GameShark and Action Replay snapshots.
- Cores available for RetroArch/Libretro and OpenEmu.
- Community-provided translations for several languages via [Weblate](https://hosted.weblate.org/engage/mgba).
- Many, many smaller things.

#### Game Boy mappers

The following mappers are fully supported:

- MBC1
- MBC1M
- MBC2
- MBC3
- MBC3+RTC
- MBC30
- MBC5
- MBC5+Rumble
- MBC7
- M161
- Wisdom Tree (unlicensed)
- NT "old type" 1 and 2 (unlicensed multicart)
- NT "new type" (unlicensed MBC5-like)
- Pokémon Jade/Diamond (unlicensed)
- Sachen MMC1 (unlicensed)

The following mappers are partially supported:

- MBC6 (missing flash memory write support)
- MMM01
- Pocket Cam
- TAMA5 (incomplete RTC support)
- HuC-1 (missing IR support)
- HuC-3 (missing IR support)
- Sachen MMC2 (missing alternate wiring support)
- BBD (missing logo switching)
- Hitek (missing logo switching)
- GGB-81 (missing logo switching)
- Li Cheng (missing logo switching)
- Sintax (missing logo switching)

### Planned features

- GB/GBC rollback netplay and Qt UI integration for netplay and run-ahead (2–4P GBA rollback netplay is implemented in the SDL frontend).
- Dolphin/JOY bus link cable support.
- MP2k audio mixing, for higher quality sound than hardware.
- Re-recording support for tool-assist runs.
- A comprehensive debug suite.
- Wireless adapter support.

Desktop UI (`rbGBA`)
--------------------

Launching `rbGBA` directly (no terminal required) opens the built-in Dear ImGui desktop interface:

- **Single Player tab**: Native file picker and drag-and-drop ROM loading, up to 10 recent ROMs (double-click to play), Run-Ahead slider (`0–6` frames), and optional external BIOS selection.
- **Netplay (2–4P GBA) tab**: Host or Join mode, UDP port and host IP/address, `2–4` player count, input delay (`0–6`), max rollback (`1–12`), Netplay Run-Ahead (`0–6`, `2×N`-core shadow thread), paired/mixed per-slot ROMs, and a live **Netplay Lobby** modal showing connected players with a **Cancel** button.
- **Settings & In-Game Menu / HUD**: Display options (aspect ratio lock, integer scaling, bilinear filter, fullscreen via `Alt+Enter`), audio volume and mute, live HUD overlay (`F3` — shows FPS/Run-Ahead in single-player or slot/frame/rollbacks/sync status in netplay), fullscreen menu bar toggle (`F1`), and persistent settings saved to `config.ini` in the config directory (automatically migrated from legacy `rbgba-ui.ini` if present).

All CLI flags (`rbGBA --help`, `--netplay-host`, `--netplay-join`, `--run-ahead`, etc.) continue to work and auto-launch directly inside the `rbGBA` window.

Rollback Netplay (2–4 Players, GBA)
-----------------------------------

rbGBA implements deterministic 2–4 player GBA link-cable rollback netplay in `rbGBA` (both via the built-in GUI and CLI):

- **Shared lockstep state, isolated player view**: All `N` (2–4) GBA instances run locally in deterministic lockstep over a shared virtual link cable, acting as one synchronized state while each player only sees and controls their assigned slot (remote slots stay hidden).
- **Host-Star Direct UDP Relay (Protocol v2)**: The host listens on a single UDP port (`--netplay-host PORT`), receives client inputs, and relays all slot inputs back to every connected peer.
- **Rollback & verification**: Uses a snapshot ring buffer supporting up to 12 rollback frames (default `6`) with configurable input delay (default `1`), periodic state-CRC desync detection, and clean `BYE` disconnect fan-out to all peers.
- **Paired & asymmetric ROMs / saves**: Supports identical ROMs as well as paired/mixed ROMs (such as Pokémon Ruby/Sapphire or FireRed/LeafGreen) via `--remote-rom`, `--slot-roms`, and `--netplay-slot`, and automatically synchronizes each player's `.sav` file during the session handshake.

### Netplay CLI options

- `--netplay-host PORT`: Host 2–4P GBA rollback netplay on UDP `PORT`
- `--netplay-join HOST:PORT`: Join 2–4P GBA rollback netplay at `HOST:PORT`
- `--netplay-players N`: Number of players when hosting (`2`, `3`, or `4`; default `2`)
- `--netplay-slot N`: Requested client slot (`1`..`3`) for mixed-ROM sessions
- `--remote-rom FILE`: Paired ROM file for the remote player slot (2P)
- `--slot-roms R0,R1[,R2,R3]`: Comma-separated ROM list per slot for 2–4P mixed ROMs
- `--netplay-delay N`: Netplay input delay frames (default `1`)
- `--netplay-max-rollback N`: Max rollback frames (default `6`, max `12`)

### Netplay examples

2-player session (identical ROM):

	rbGBA --netplay-host 23456 game.gba
	rbGBA --netplay-join 192.168.1.10:23456 game.gba

3-player or 4-player session with 2 frames of run-ahead:

	rbGBA --netplay-host 23456 --netplay-players 3 --run-ahead 2 game.gba
	rbGBA --netplay-join 192.168.1.10:23456 --run-ahead 2 game.gba

2-player paired/asymmetric ROMs:

	rbGBA --netplay-host 23456 --remote-rom sapphire.gba ruby.gba
	rbGBA --netplay-join 192.168.1.10:23456 --remote-rom ruby.gba sapphire.gba

Second-Instance Run-Ahead
-------------------------

rbGBA includes Second-Instance Run-Ahead (up to `6` frames) in `rbGBA` (via the GUI or `--run-ahead` CLI flag) to reduce perceived input latency:

- **GBA & GB/GBC support**: Works with both GBA and GB/GBC cores across the software renderer, OpenGL, and `threadedVideo=1`.
- **Fast-path stepping & automatic resync**: When inputs match the previous frame, the secondary instance advances directly; when inputs or SRAM state change, it resyncs from the primary core and steps ahead `N` frames.
- **Threaded Shadow Run-Ahead with Netplay**: When `--run-ahead N` is combined with `--netplay-host` or `--netplay-join`, rbGBA runs a dedicated shadow thread with a parallel set of `N` lockstep GBA cores (`2×N` cores total) so local display latency is reduced without affecting canonical netplay determinism.

Usage (launch `rbGBA` with no arguments for the GUI, or pass CLI flags directly):

	rbGBA --run-ahead 2 game.gba

Supported Platforms
-------------------

- Windows 7 or newer
- OS X 10.9 (Mavericks)[<sup>[3]</sup>](#osxver) or newer
- Linux
- FreeBSD
- Nintendo 3DS
- Nintendo Switch
- Wii
- PlayStation Vita

Other Unix-like platforms, such as OpenBSD, are known to work as well, but are untested and not fully supported.

### System requirements

Requirements are minimal. Any computer that can run Windows Vista or newer should be able to handle emulation. Support for OpenGL 1.1 or newer is also required, with OpenGL 3.2 or newer for shaders and advanced features.

Downloads
---------

Downloads can be found on [GitHub Releases][downloads]. The source code can be found on [GitHub][source].

Controls
--------

Controls are configurable in the settings menu. Many game controllers should be automatically mapped by default. The default keyboard controls are as follows:

- **A**: X
- **B**: Z
- **L**: A
- **R**: S
- **Start**: Enter
- **Select**: Backspace

Compiling
---------

Compiling requires using CMake 3.1 or newer. GCC, Clang, and Visual Studio 2019/2022 are known to work for compiling rbGBA.

#### Docker building

You can use mGBA's prebuilt toolchain Docker images to build rbGBA across several platforms.

Note: If you are on an older Windows system before Windows 10, you may need to configure your Docker to use VirtualBox shared folders to correctly map your current `rbGBA` checkout directory to the Docker image's working directory. (See issue [#1985](https://mgba.io/i/1985) for details.)

To use a Docker image to build rbGBA, simply run the following command while in the root of an rbGBA checkout:

	docker run --rm -it -v ${PWD}:/home/mgba/src mgba/windows:w32

After starting the Docker container, it will produce a `build-win32` directory with the build products. Replace `mgba/windows:w32` with another Docker image for other platforms, which will produce a corresponding other directory. The following Docker images are available on Docker Hub:

- mgba/3ds
- mgba/switch
- mgba/ubuntu:xenial
- mgba/ubuntu:bionic
- mgba/ubuntu:focal
- mgba/ubuntu:groovy
- mgba/vita
- mgba/wii
- mgba/windows:w32
- mgba/windows:w64

If you want to speed up the build process, consider adding the flag `-e MAKEFLAGS=-jN` to do a parallel build for rbGBA with `N` number of CPU cores.

#### *nix building

To use CMake to build on a Unix-based system, the recommended commands are as follows:

	mkdir build
	cd build
	cmake -DCMAKE_INSTALL_PREFIX:PATH=/usr ..
	make
	sudo make install

This will build and install rbGBA into `/usr/bin` and `/usr/lib`. Dependencies that are installed will be automatically detected, and features that are disabled if the dependencies are not found will be shown after running the `cmake` command after warnings about being unable to find them.

If you are on macOS, the steps are a little different. Assuming you are using the homebrew package manager, the recommended commands to obtain the dependencies and build are:

	brew install cmake ffmpeg libzip qt5 sdl2 libedit lua pkg-config
	mkdir build
	cd build
	cmake -DCMAKE_PREFIX_PATH=`brew --prefix qt5` ..
	make

Note that you should not do a `make install` on macOS, as it will not work properly.

#### Windows developer building

##### MSYS2

To build on Windows for development, using MSYS2 is recommended. Follow the installation steps found on their [website](https://msys2.github.io). Make sure you're running the 32-bit version ("MSYS2 MinGW 32-bit") (or the 64-bit version "MSYS2 MinGW 64-bit" if you want to build for x86_64) and run this additional command (including the braces) to install the needed dependencies (please note that this involves downloading over 1100MiB of packages, so it will take a long time):

	pacman -Sy --needed base-devel git ${MINGW_PACKAGE_PREFIX}-{cmake,ffmpeg,gcc,gdb,libelf,libepoxy,libzip,lua,pkgconf,qt5,SDL2,ntldd-git}

Check out the source code by running this command:

	git clone https://github.com/marulian/rbGBA.git

Then finally build it by running these commands:

	mkdir -p rbGBA/build
	cd rbGBA/build
	cmake .. -G "MSYS Makefiles"
	make -j$(nproc --ignore=1)

Please note that this build of rbGBA for Windows is not suitable for distribution, due to the scattering of DLLs it needs to run, but is perfect for development. However, if distributing such a build is desired (e.g. for testing on machines that don't have the MSYS2 environment installed), running `cpack -G ZIP` will prepare a zip file with all of the necessary DLLs.

##### Visual Studio

To build using Visual Studio is a similarly complicated setup. To begin you will need to install [vcpkg](https://github.com/Microsoft/vcpkg). After installing vcpkg you will need to install several additional packages:

    vcpkg install ffmpeg[vpx,x264] libepoxy libpng libzip lua sdl2 sqlite3

Note that this installation won't support hardware accelerated video encoding on Nvidia hardware. If you care about this, you'll need to install CUDA beforehand, and then substitute `ffmpeg[vpx,x264,nvcodec]` into the previous command.

You will also need to install Qt. Unfortunately due to Qt being owned and run by an ailing company as opposed to a reasonable organization there is no longer an offline open source edition installer for the latest version, so you'll need to either fall back to an [old version installer](https://download.qt.io/archive/qt/5.12/5.12.9/qt-opensource-windows-x86-5.12.9.exe) (which wants you to create an otherwise-useless account, but you can bypass temporarily setting an invalid proxy or otherwise disabling networking), use the online installer (which requires an account regardless), or use vcpkg to build it (slowly). None of these are great options. For the installer you'll want to install the applicable MSVC versions. Note that the offline installers do not support MSVC 2019. For vcpkg you'll want to install it as such, which will take quite a while, especially on quad core or less computers:

    vcpkg install qt5-base qt5-multimedia

Next, open Visual Studio, select Clone Repository, and enter `https://github.com/marulian/rbGBA.git`. When Visual Studio is done cloning, go to File > CMake and open the CMakeLists.txt file at the root of the checked out repository. From there, rbGBA can be developed in Visual Studio similarly to other Visual Studio CMake projects.

#### Toolchain building

If you have devkitARM (for 3DS), devkitPPC (for Wii), devkitA64 (for Switch), or vitasdk (for PS Vita), you can use the following commands for building:

	mkdir build
	cd build
	cmake -DCMAKE_TOOLCHAIN_FILE=../src/platform/3ds/CMakeToolchain.txt ..
	make

Replace the `-DCMAKE_TOOLCHAIN_FILE` parameter for the following platforms:

- 3DS: `../src/platform/3ds/CMakeToolchain.txt`
- Switch: `../src/platform/switch/CMakeToolchain.txt`
- Vita: `../src/platform/psp2/CMakeToolchain.vitasdk`
- Wii: `../src/platform/wii/CMakeToolchain.txt`

### Dependencies

rbGBA has no hard dependencies, however, the following optional dependencies are required for specific features. The features will be disabled if the dependencies can't be found.

- Qt 5: for the GUI frontend. Qt Multimedia or SDL are required for audio.
- SDL: for a more basic frontend and gamepad support in the Qt frontend. SDL 2 is recommended, but 1.2 is supported.
- zlib and libpng: for screenshot support and savestate-in-PNG support.
- libedit: for command-line debugger support.
- ffmpeg or libav: for video, GIF, WebP, and APNG recording.
- libzip or zlib: for loading ROMs stored in zip files.
- SQLite3: for game databases.
- libelf: for ELF loading.
- Lua: for scripting.
- json-c: for the scripting `storage` API.

SQLite3, libpng, and zlib are included with the emulator, so they do not need to be externally compiled first.

Footnotes
---------

<a name="missing">[1]</a> Currently missing features are

- OBJ window for modes 3, 4 and 5 ([Bug #5](http://mgba.io/b/5))

<a name="flashdetect">[2]</a> Flash memory size detection does not work in some cases. These can be configured at runtime, but filing a bug is recommended if such a case is encountered.

<a name="osxver">[3]</a> 10.9 is only needed for the Qt port. It may be possible to build or run the Qt port on 10.7 or older, but this is not officially supported. The SDL port is known to work on 10.5, and may work on older.

[downloads]: https://github.com/marulian/rbGBA/releases
[source]: https://github.com/marulian/rbGBA

Copyright
---------

rbGBA is based on [mGBA](https://github.com/mgba-emu/mgba) ([mgba.io](https://mgba.io/)).

mGBA is Copyright © 2013 – 2026 Jeffrey Pfau. It is distributed under the [Mozilla Public License version 2.0](https://www.mozilla.org/MPL/2.0/). A copy of the license is available in the distributed LICENSE file. rbGBA is a derivative work distributed under the same Mozilla Public License version 2.0.

rbGBA (via mGBA) contains the following third-party libraries:

- [inih](https://github.com/benhoyt/inih), which is copyright © 2009 – 2020 Ben Hoyt and used under a BSD 3-clause license.
- [LZMA SDK](http://www.7-zip.org/sdk.html), which is public domain.
- [MurmurHash3](https://github.com/aappleby/smhasher) implementation by Austin Appleby, which is public domain.
- [getopt for MSVC](https://github.com/skandhurkat/Getopt-for-Visual-Studio/), which is public domain.
- [SQLite3](https://www.sqlite.org), which is public domain.
- [Dear ImGui](https://github.com/ocornut/imgui), which is copyright © 2014 – 2025 Omar Cornut and used under the MIT license.

If you are a game publisher and wish to license mGBA for commercial usage, please email [licensing@mgba.io](mailto:licensing@mgba.io) for more information.
