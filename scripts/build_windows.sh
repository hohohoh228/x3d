#!/usr/bin/env bash
# Cross-builds the Windows menu, the cheat (cs2-cheat.exe) and the installer
# using Zig (LLVM + MinGW headers/libs). The installer always embeds the freshly
# built menu and cheat binaries, so re-running this script keeps setup in sync.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

ZIG="${ZIG:-zig}"
if ! command -v "$ZIG" >/dev/null 2>&1; then
    echo "error: zig not found (set ZIG=/path/to/zig)" >&2
    exit 1
fi

if [ ! -f assets/x3d.ico ]; then
    python3 scripts/gen_assets.py
fi

mkdir -p build/win dist/windows
# Embed the transparent x3d wordmark as premultiplied BGRA for GDI.
python3 scripts/gen_ui_logo.py windows build/win/x3d_logo_bmp.h
CXXFLAGS=(-target x86_64-windows-gnu -std=c++17 -Os -s
          -ffunction-sections -fdata-sections
          -Wl,--gc-sections)

# Application icon resource.
"$ZIG" rc /fo build/win/x3d.res assets/x3d.rc

OFFSETS_SOURCES=(
    cs2-cheat/src/offsets/offsets.cpp
    cs2-cheat/src/offsets/codec.cpp
    cs2-cheat/src/offsets/updater.cpp
    cs2-cheat/src/offsets/http_win32.cpp
)

# Main menu application (GUI subsystem). SHARED updater code is compiled in;
# WinHTTP is used for offsets + cheat self-update.
"$ZIG" c++ "${CXXFLAGS[@]}" -Wl,--subsystem,windows \
    -Isrc -Ics2-cheat/src -Ibuild/win \
    -o build/win/x3d.exe \
    src/main_win32.cpp \
    src/inject_win32.cpp \
    "${OFFSETS_SOURCES[@]}" \
    build/win/x3d.res \
    -lole32 -luuid -lgdi32 -luser32 -ladvapi32 -lwinhttp -lshell32
cp build/win/x3d.exe dist/windows/x3d.exe
chmod 0755 dist/windows/x3d.exe
echo "built dist/windows/x3d.exe"

CHEAT_CORE_SOURCES=(
    cs2-cheat/src/cheat_core.cpp
    "${OFFSETS_SOURCES[@]}"
    cs2-cheat/src/features/esp.cpp
    cs2-cheat/src/features/aimbot.cpp
    cs2-cheat/src/features/skin_changer.cpp
    cs2-cheat/src/features/misc.cpp
    cs2-cheat/src/render/overlay_win32.cpp
    cs2-cheat/src/memory/memory_win.cpp
)

# Cheat binary (console subsystem; auto-checks cs2-dumper on startup).
"$ZIG" c++ "${CXXFLAGS[@]}" -Wl,--subsystem,console \
    -Ics2-cheat/src \
    -o build/win/cs2-cheat.exe \
    cs2-cheat/src/main.cpp \
    "${CHEAT_CORE_SOURCES[@]}" \
    build/win/x3d.res \
    -lwinhttp -lgdi32 -luser32
cp build/win/cs2-cheat.exe dist/windows/cs2-cheat.exe
chmod 0755 dist/windows/cs2-cheat.exe
echo "built dist/windows/cs2-cheat.exe"

# Injectable cheat DLL loaded into cs2.exe by x3d.exe.
"$ZIG" c++ "${CXXFLAGS[@]}" -shared -Wl,--subsystem,windows \
    -Ics2-cheat/src \
    -o build/win/cs2-cheat.dll \
    cs2-cheat/src/dllmain.cpp \
    "${CHEAT_CORE_SOURCES[@]}" \
    build/win/x3d.res \
    -lwinhttp -lgdi32 -luser32
cp build/win/cs2-cheat.dll dist/windows/cs2-cheat.dll
chmod 0755 dist/windows/cs2-cheat.dll
echo "built dist/windows/cs2-cheat.dll"

# Installer: embeds build/win/x3d.exe and build/win/cs2-cheat.exe via .incbin.
# Each generated wrapper carries the payload hash so Zig's cache never reuses
# a stale object for an updated binary.
X3D_HASH="$(sha256sum build/win/x3d.exe | awk '{print $1}')"
{
    echo "/* x3d payload sha256: ${X3D_HASH} */"
    cat installer/embedded_x3d.S
} > build/win/embedded_x3d_gen.S

CHEAT_HASH="$(sha256sum build/win/cs2-cheat.exe | awk '{print $1}')"
{
    echo "/* x3d cheat payload sha256: ${CHEAT_HASH} */"
    cat installer/embedded_cheat.S
} > build/win/embedded_cheat_gen.S

DLL_HASH="$(sha256sum build/win/cs2-cheat.dll | awk '{print $1}')"
{
    echo "/* x3d dll payload sha256: ${DLL_HASH} */"
    cat installer/embedded_dll.S
} > build/win/embedded_dll_gen.S

ICON_HASH="$(sha256sum assets/x3d.ico | awk '{print $1}')"
{
    echo "/* x3d icon payload sha256: ${ICON_HASH} */"
    cat installer/embedded_icon.S
} > build/win/embedded_icon_gen.S

"$ZIG" c++ "${CXXFLAGS[@]}" -Wl,--subsystem,windows \
    -Isrc -Ibuild/win \
    -o dist/x3d-setup.exe \
    installer/installer_win32.cpp \
    build/win/embedded_x3d_gen.S build/win/embedded_cheat_gen.S \
    build/win/embedded_dll_gen.S \
    build/win/embedded_icon_gen.S \
    build/win/x3d.res \
    -lole32 -luuid -lshell32 -ladvapi32 -lgdi32 -luser32
chmod 0755 dist/x3d-setup.exe

# Also drop the installer into the ready-to-use release folder next to the
# Linux installer (parent of x3d/).
RELEASE_DIR="$(cd "$ROOT/.." && pwd)/release"
mkdir -p "$RELEASE_DIR"
cp dist/x3d-setup.exe "$RELEASE_DIR/x3d-setup.exe"
chmod 0755 "$RELEASE_DIR/x3d-setup.exe"

echo "built dist/x3d-setup.exe (x3d ${X3D_HASH:0:12}, cheat ${CHEAT_HASH:0:12}, dll ${DLL_HASH:0:12}, icon ${ICON_HASH:0:12})"
echo "copied installer -> $RELEASE_DIR/x3d-setup.exe"
