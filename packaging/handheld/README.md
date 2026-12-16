# rbGBA for Linux ARM64 Handhelds

Built for 64-bit ARM Linux handhelds (Anbernic **RG35XX SP**, **RG35XX H**, RG35XX Plus, RG40XX,
Powkiddy, TrimUI, etc.) using **OpenGL ES 2.0**, **KMSDRM** (no X11/Wayland required), and
**Ubuntu 22.04 (glibc 2.35)** for broad custom-firmware compatibility (muOS, Knulli, ArkOS, ROCKNIX).

## Controls & Hotkeys
- **Navigate menus:** D-Pad or Left Analog Stick, **A** to confirm, **B** to cancel.
- **In-game menu bar:** Press **Menu / Guide** or **Select + Start** together to open/hide the menu
  bar (`File -> Stop & Return to Launcher`, `File -> Exit`, Video/Audio/Netplay settings).
- **Netplay behind NAT:** Open the **Netplay** tab, enable **Online (room code)**, and use the
  **Keys** button next to any field for the D-pad on-screen keyboard.
- **Performance tip (Cortex-A53 / Allwinner H700):** Run-ahead defaults to `0` frames; keep it off
  on H700 devices for full 60 fps speed.

## Installation

### muOS (RG35XX SP / RG35XX H)
1. Extract the folder to `/mnt/mmc/MUOS/application/rbGBA/` (or `/mnt/sdcard/MUOS/application/rbGBA/`).
2. Ensure `mux_launch.sh`, `launch.sh`, and `rbGBA` are executable (`chmod +x`).
3. Launch **rbGBA** from **Applications** in muOS.
4. Config and UI settings are stored portably in `rbGBA/data/`.

### Knulli / Batocera
1. Extract the folder to `/userdata/roms/ports/rbGBA/`.
2. Create a one-line launcher `/userdata/roms/ports/rbGBA.sh`:
   ```sh
   #!/bin/sh
   exec /userdata/roms/ports/rbGBA/launch.sh "$@"
   ```
3. Update your gamelist and launch **rbGBA** from **Ports**.

### ArkOS / ROCKNIX
1. Extract the folder to `/roms/ports/rbGBA/` (or `/storage/roms/ports/rbGBA/`).
2. Create a launcher script in `ports/` pointing to `rbGBA/launch.sh` and launch from **Ports**.

> Note: If you prefer using RetroArch on your handheld, download `rbGBA-<ver>-libretro-linux-arm64.zip`
> from the release page instead.
