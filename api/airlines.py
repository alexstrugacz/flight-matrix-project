import json
import struct
import zlib
from pathlib import Path


ICON_SIZE = 24
ASSET_FILE = Path(__file__).resolve().parents[1] / "assets" / "airlines.json"
AIRLINES = json.loads(ASSET_FILE.read_text(encoding="utf-8"))
FALLBACK_ICON = "GEN"


def icon_pixels(airline):
    """Expand each character in the drawing into one RGBA pixel."""
    palette = {key: bytes.fromhex(color) + b"\xff" for key, color in airline["palette"].items()}
    palette["."] = b"\0\0\0\0"
    rows = airline["pixels"]
    if len(rows) != ICON_SIZE or any(len(row) != ICON_SIZE for row in rows):
        raise ValueError(f"{airline['name']} needs {ICON_SIZE} rows of {ICON_SIZE} pixels")
    return [palette[key] for row in rows for key in row]


def rgb565(pixels):
    """Pack 8-bit RGB into 5 red, 6 green and 5 blue bits, high byte first."""
    return b"".join(
        struct.pack(">H", ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3))
        for red, green, blue, _alpha in pixels
    )


def png(pixels):
    """Write a small RGBA PNG with one unfiltered scanline per pixel row."""
    def chunk(kind, payload):
        return (struct.pack(">I", len(payload)) + kind + payload
                + struct.pack(">I", zlib.crc32(kind + payload)))

    rows = [b"\0" + b"".join(pixels[start:start + ICON_SIZE])
            for start in range(0, len(pixels), ICON_SIZE)]
    header = struct.pack(">IIBBBBB", ICON_SIZE, ICON_SIZE, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b""))


def build_icons():
    images = {}
    for code, airline in AIRLINES.items():
        pixels = icon_pixels(airline)
        images[f"{code}.png"] = ("image/png", png(pixels))
        images[f"{code}.rgb565"] = ("application/octet-stream", rgb565(pixels))
    return images
