#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The PS5's launch backdrop for the store title, ps5/title/store/pic0.dds: 3840x2160 BC7 in a DX10 DDS. The PS5 fades
it in while the title starts (as sce_sys/pic0.dds and pic1.dds) and keeps it up until the game dismisses it.
Adapted from RecompStore's tools/make-ps5-art.py (github.com/elripalda/RecompStore, GPL-3.0-or-later).

    python ps5/title/store/make-backdrop.py splash.jpg      (needs Pillow and etcpak)
"""
import struct
import sys
from pathlib import Path

import etcpak
from PIL import Image

HERE = Path(__file__).resolve().parent


def fit(image, w, h):
    """Scaled to cover w x h, centred, cropped."""
    scale = max(w / image.width, h / image.height)
    scaled = image.resize((round(image.width * scale), round(image.height * scale)), Image.LANCZOS)
    x, y = (scaled.width - w) // 2, (scaled.height - h) // 2
    return scaled.crop((x, y, x + w, y + h))


def dds_bc7(rgba, w, h):
    """A DX10 DDS holding one BC7_UNORM 2D texture without mipmaps."""
    flags = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20000 | 0x80000
    linear = w // 4 * (h // 4) * 16
    header = struct.pack("<4sIIIIIII", b"DDS ", 124, flags, h, w, linear, 1, 1)
    header += b"\0" * 44
    header += struct.pack("<II4sIIIII", 32, 0x4, b"DX10", 0, 0, 0, 0, 0)
    header += struct.pack("<IIIII", 0x1000, 0, 0, 0, 0)
    header += struct.pack("<IIIII", 98, 3, 0, 1, 1)
    assert len(header) == 148
    return header + etcpak.compress_bc7(rgba, w, h)


back = fit(Image.open(sys.argv[1]).convert("RGBA"), 3840, 2160)
(HERE / "pic0.dds").write_bytes(dds_bc7(back.tobytes(), 3840, 2160))
print("wrote ps5/title/store/pic0.dds")
