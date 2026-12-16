#!/bin/sh
# Portable launcher for Linux ARM64 handhelds (Knulli, Batocera, ArkOS, ROCKNIX).
# Keeps config and UI settings inside ./data next to the binary and prefers the
# firmware's own SDL2 when present (falling back to ./lib/libSDL2-2.0.so.0).
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
DATA_DIR="${RBGBA_DATA_DIR:-$HERE/data}"
mkdir -p "$DATA_DIR"

export RBGBA_HANDHELD=1
export RBGBA_DATA_DIR="$DATA_DIR"

# Prefer firmware-provided SDL2 if installed in standard system paths,
# otherwise fall back to the bundled KMSDRM-enabled SDL2 in $HERE/lib.
SYS_SDL_DIR=""
for d in /usr/lib /usr/lib/aarch64-linux-gnu /lib /lib/aarch64-linux-gnu; do
    if [ -e "$d/libSDL2-2.0.so.0" ]; then
        SYS_SDL_DIR="$d"
        break
    fi
done

if [ -n "$SYS_SDL_DIR" ]; then
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$SYS_SDL_DIR:$HERE/lib"
else
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:+$LD_LIBRARY_PATH:}$HERE/lib"
fi

exec "$HERE/rbGBA" --data-dir "$DATA_DIR" "$@"
