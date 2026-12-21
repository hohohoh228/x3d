#!/usr/bin/env python3
"""Generates embedded wordmark headers for the menu/installer UI.

Usage: gen_ui_logo.py linux <out.h> | windows <out.h>

Source: assets/x3d-logo-slash.png (transparent wordmark). It is cropped to
its visible bounds and scaled to 288x168 so the 1x UI draws it at 144x84.
"""

import io
import sys
from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
SOURCE = ROOT / "assets" / "x3d-logo-slash.png"

PIXEL_W, PIXEL_H = 288, 168
LOGICAL_W, LOGICAL_H = 144, 84


def load_logo() -> Image.Image:
    if not SOURCE.exists():
        raise SystemExit(f"missing {SOURCE}")
    logo = Image.open(SOURCE).convert("RGBA")
    alpha = logo.getchannel("A")
    bbox = alpha.point(lambda a: 255 if a > 4 else 0).getbbox()
    if bbox:
        logo = logo.crop(bbox)
    return logo.resize((PIXEL_W, PIXEL_H), Image.LANCZOS)


def write_linux(logo: Image.Image, out: Path) -> None:
    buf = io.BytesIO()
    logo.save(buf, format="PNG", optimize=True)
    data = buf.getvalue()
    hex_bytes = ",".join(str(b) for b in data)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(
        "#pragma once\n"
        f"// generated from assets/x3d-logo-slash.png ({len(data)} bytes PNG)\n"
        "static const unsigned char x3d_logo_png[] = {" + hex_bytes + "};\n"
        f"static const unsigned int x3d_logo_png_len = {len(data)};\n"
        f"static const int x3d_logo_w = {LOGICAL_W};\n"
        f"static const int x3d_logo_h = {LOGICAL_H};\n",
        encoding="ascii",
    )


def write_windows(logo: Image.Image, out: Path) -> None:
    # Premultiplied BGRA for GdiAlphaBlend (32-bit BI_RGB top-down DIB).
    pixels = logo.tobytes("raw", "RGBA")
    bgra = bytearray(len(pixels))
    for i in range(0, len(pixels), 4):
        r, g, b, a = pixels[i], pixels[i + 1], pixels[i + 2], pixels[i + 3]
        bgra[i] = (b * a + 127) // 255
        bgra[i + 1] = (g * a + 127) // 255
        bgra[i + 2] = (r * a + 127) // 255
        bgra[i + 3] = a
    hex_bytes = ",".join(str(b) for b in bgra)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(
        "#pragma once\n"
        "// generated from assets/x3d-logo-slash.png (premultiplied BGRA)\n"
        "static const unsigned char x3d_logo_bgra[] = {" + hex_bytes + "};\n"
        f"static const int x3d_logo_px_w = {PIXEL_W};\n"
        f"static const int x3d_logo_px_h = {PIXEL_H};\n"
        f"static const int x3d_logo_w = {LOGICAL_W};\n"
        f"static const int x3d_logo_h = {LOGICAL_H};\n",
        encoding="ascii",
    )


def main() -> None:
    if len(sys.argv) != 3 or sys.argv[1] not in ("linux", "windows"):
        raise SystemExit("usage: gen_ui_logo.py linux|windows <out.h>")
    platform, out_path = sys.argv[1], Path(sys.argv[2])
    logo = load_logo()
    if platform == "linux":
        write_linux(logo, out_path)
    else:
        write_windows(logo, out_path)
    print(f"wrote {out_path} ({platform} wordmark)")


if __name__ == "__main__":
    main()
