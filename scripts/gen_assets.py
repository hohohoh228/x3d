#!/usr/bin/env python3
"""Builds the x3d app icon (PNG + ICO) from assets/x3d-logo-emblem.png."""

from pathlib import Path

from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
ASSETS = ROOT / "assets"
ASSETS.mkdir(parents=True, exist_ok=True)


def main() -> None:
    source = ASSETS / "x3d-logo-emblem.png"
    if not source.exists():
        raise SystemExit(f"missing {source}")

    emblem = Image.open(source).convert("RGB")

    # Trim the empty black margin around the emblem, then centre it on a
    # square black tile so it stays legible as a 16px window/taskbar icon.
    mask = emblem.convert("L").point(lambda v: 255 if v > 10 else 0)
    bbox = mask.getbbox()
    if bbox:
        emblem = emblem.crop(bbox)
    pad = int(max(emblem.size) * 0.045)
    side = max(emblem.size) + pad * 2
    tile = Image.new("RGB", (side, side), (0, 0, 0))
    tile.paste(emblem, ((side - emblem.width) // 2, (side - emblem.height) // 2))

    small = tile.resize((256, 256), Image.LANCZOS)
    small.save(ASSETS / "x3d.png")
    small.save(
        ASSETS / "x3d.ico",
        sizes=[(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)],
    )
    print(f"wrote {ASSETS / 'x3d.png'} and {ASSETS / 'x3d.ico'} from emblem")


if __name__ == "__main__":
    main()
