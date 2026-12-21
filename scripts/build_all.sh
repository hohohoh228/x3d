#!/usr/bin/env bash
# Builds everything: Linux app + installer, Windows app + installer.
# For Windows cross-compilation, point ZIG at a Zig binary (or have `zig` in PATH).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

python3 scripts/gen_assets.py
scripts/build_linux.sh
scripts/build_windows.sh
scripts/package_linux.sh
echo "all artifacts are in $ROOT/dist"
echo "ready installers (Linux + Windows) are in $(cd "$ROOT/.." && pwd)/release"
