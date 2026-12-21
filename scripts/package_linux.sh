#!/usr/bin/env bash
# Packs dist/linux/x3d into a self-extracting Linux installer script.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

if [ ! -x dist/linux/x3d ] || [ ! -x dist/linux/cs2-cheat ] || [ ! -f dist/linux/cs2-cheat.so ]; then
    scripts/build_linux.sh
fi
if [ ! -f assets/x3d.png ]; then
    python3 scripts/gen_assets.py
fi

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

cp dist/linux/x3d "$TMP/x3d"
cp dist/linux/cs2-cheat "$TMP/cs2-cheat"
cp dist/linux/cs2-cheat.so "$TMP/cs2-cheat.so"
cp assets/x3d.png "$TMP/x3d.png"
chmod 0755 "$TMP/x3d" "$TMP/cs2-cheat" "$TMP/cs2-cheat.so"

tar -czf "$TMP/payload.tar.gz" -C "$TMP" x3d cs2-cheat cs2-cheat.so x3d.png

python3 - "$TMP/payload.tar.gz" installer/installer_linux.sh.in dist/x3d-installer-linux.sh <<'PY'
import base64
import sys
from pathlib import Path

payload_path, template_path, out_path = map(Path, sys.argv[1:4])
payload = payload_path.read_bytes()
encoded = base64.encodebytes(payload).decode("ascii")
template = template_path.read_text(encoding="utf-8")
marker = "__X3D_PAYLOAD__"
if not template.rstrip().endswith(marker):
    raise SystemExit("template does not end with payload marker")
out = template.rstrip("\n") + "\n" + encoded
out_path.write_text(out, encoding="utf-8")
print(f"built {out_path} ({len(out) / 1024:.0f} KiB)")
PY

chmod 0755 dist/x3d-installer-linux.sh

# Keep the ready-to-use release folder (parent of x3d/) with only the two
# installers: Linux + Windows.
RELEASE_DIR="$(cd "$ROOT/.." && pwd)/release"
mkdir -p "$RELEASE_DIR"
cp dist/x3d-installer-linux.sh "$RELEASE_DIR/x3d-installer-linux.sh"
chmod 0755 "$RELEASE_DIR/x3d-installer-linux.sh"
echo "copied installer -> $RELEASE_DIR/x3d-installer-linux.sh"
