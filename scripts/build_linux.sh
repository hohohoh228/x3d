#!/usr/bin/env bash
# Builds the Linux (GTK3) x3d menu and the Linux cs2-cheat binary.
# Both share the offsets codec/updater from cs2-cheat/src/offsets.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

mkdir -p build/linux dist/linux

if [ ! -f assets/x3d.png ] || [ ! -f assets/x3d.ico ]; then
    python3 scripts/gen_assets.py
fi

# Embed the transparent x3d wordmark for the main menu brand.
python3 scripts/gen_ui_logo.py linux build/linux/x3d_logo.h

# Embed the icon into the binary so the window/taskbar icon is red even when
# the app is launched directly from dist/ without being installed.
python3 - assets/x3d.png build/linux/x3d_icon.h <<'PY'
import sys
from pathlib import Path

src, dst = Path(sys.argv[1]), Path(sys.argv[2])
data = src.read_bytes()
hex_bytes = ",".join(str(b) for b in data)
dst.write_text(
    "#pragma once\n"
    "static const unsigned char x3d_icon_png[] = {" + hex_bytes + "};\n"
    "static const unsigned int x3d_icon_png_len = " + str(len(data)) + ";\n",
    encoding="ascii",
)
PY

CXX="${CXX:-g++}"
OFFSETS_SOURCES=(
    cs2-cheat/src/offsets/offsets.cpp
    cs2-cheat/src/offsets/codec.cpp
    cs2-cheat/src/offsets/updater.cpp
    cs2-cheat/src/offsets/http_linux.cpp
)
CXXFLAGS=(-std=c++17 -O2 -Wall -Wextra -pthread -Ics2-cheat/src)

# Menu / injector window (GTK3 + libcurl for UPDATE).
"$CXX" "${CXXFLAGS[@]}" -Ibuild/linux -Isrc \
    src/main_linux.cpp \
    src/inject_linux.cpp \
    src/inject_elf_linux.cpp \
    "${OFFSETS_SOURCES[@]}" \
    -o build/linux/x3d \
    $(pkg-config --cflags --libs gtk+-3.0 libcurl)
strip build/linux/x3d 2>/dev/null || true
cp build/linux/x3d dist/linux/x3d
chmod 0755 dist/linux/x3d
echo "built dist/linux/x3d"

CHEAT_CORE_SOURCES=(
    cs2-cheat/src/cheat_core.cpp
    "${OFFSETS_SOURCES[@]}"
    cs2-cheat/src/features/esp.cpp
    cs2-cheat/src/features/aimbot.cpp
    cs2-cheat/src/features/skin_changer.cpp
    cs2-cheat/src/features/misc.cpp
    cs2-cheat/src/render/overlay_linux.cpp
    cs2-cheat/src/memory/memory_linux.cpp
)
CHEAT_LIBS=$(pkg-config --cflags --libs libcurl cairo x11 xext)

# Cheat helper (Proton/Wine + fallback; checks cs2-dumper on startup).
"$CXX" "${CXXFLAGS[@]}" \
    cs2-cheat/src/main.cpp \
    "${CHEAT_CORE_SOURCES[@]}" \
    -o build/linux/cs2-cheat \
    ${CHEAT_LIBS} -pthread
strip build/linux/cs2-cheat 2>/dev/null || true
cp build/linux/cs2-cheat dist/linux/cs2-cheat
chmod 0755 dist/linux/cs2-cheat
echo "built dist/linux/cs2-cheat"

# Injectable shared library for native Linux CS2 (dlopen inside the game).
"$CXX" "${CXXFLAGS[@]}" -fPIC -shared \
    cs2-cheat/src/library_linux.cpp \
    "${CHEAT_CORE_SOURCES[@]}" \
    -o build/linux/cs2-cheat.so \
    ${CHEAT_LIBS} -pthread
strip --strip-unneeded build/linux/cs2-cheat.so 2>/dev/null || true
cp build/linux/cs2-cheat.so dist/linux/cs2-cheat.so
chmod 0755 dist/linux/cs2-cheat.so
echo "built dist/linux/cs2-cheat.so"
