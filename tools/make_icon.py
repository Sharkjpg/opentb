#!/usr/bin/env python3
"""Writes res/opentb.ico (16, 24, 32, 48 px, 32-bit BGRA): a monitor with a
translucent taskbar strip. Pure standard library; run from the repo root."""
import pathlib
import struct


def pixel(x, y, s):
    f = s / 32.0
    def inside(x0, y0, x1, y1):
        return x0 * f <= x < x1 * f and y0 * f <= y < y1 * f
    if inside(2, 4, 30, 26):
        if inside(3, 5, 29, 25):
            if inside(3, 19, 29, 25):                     # taskbar strip
                return (0xF0, 0xC8, 0x60, 0xB0)          # BGRA: blue glass
            t = y / (s - 1)                               # wallpaper gradient
            return (int(0xD0 - 0x50 * t), int(0x80 + 0x30 * t), 0x50, 0xFF)
        return (0x30, 0x30, 0x30, 0xFF)                   # bezel
    if inside(13, 26, 19, 28) or inside(9, 28, 23, 30):   # stand
        return (0x30, 0x30, 0x30, 0xFF)
    return (0, 0, 0, 0)


def image(s):
    rows = []
    for y in reversed(range(s)):                          # bottom-up DIB
        rows.append(b"".join(struct.pack("4B", *pixel(x, y, s)) for x in range(s)))
    xor = b"".join(rows)
    mask_row = ((s + 31) // 32) * 4
    and_mask = b"\x00" * (mask_row * s)
    header = struct.pack("<IiiHHIIiiII", 40, s, s * 2, 1, 32, 0, len(xor) + len(and_mask), 0, 0, 0, 0)
    return header + xor + and_mask


sizes = [16, 24, 32, 48]
images = [image(s) for s in sizes]
out = struct.pack("<HHH", 0, 1, len(sizes))
offset = 6 + 16 * len(sizes)
for s, data in zip(sizes, images):
    out += struct.pack("<BBBBHHII", s, s, 0, 0, 1, 32, len(data), offset)
    offset += len(data)
out += b"".join(images)
root = pathlib.Path(__file__).resolve().parent.parent
(root / "res" / "opentb.ico").write_bytes(out)
