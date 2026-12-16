#!/bin/sh
# HELP: rbGBA - GBA / GB / GBC emulator with Rollback Netplay & Run-Ahead
# ICON: rbgba
# GRID: rbGBA

# muOS application launcher (Anbernic RG35XX SP, RG35XX H, RG35XX Plus, etc.)
# Place this folder inside /mnt/mmc/MUOS/application/rbGBA/ (or package as .muxapp).

if [ -f /opt/muos/script/var/func.sh ]; then
    # shellcheck disable=SC1091
    . /opt/muos/script/var/func.sh
fi

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
exec "$HERE/launch.sh" "$@"
