"""Writes the samples' particle textures (see docs/guides/particles.md).

smoke.png is a soft, lumpy white puff on a clear background: the particle's color tints it, and
its alpha shapes it. flame_sheet.png is a flipbook of 16 frames in a 4 x 4 grid (ADR 0055): a tongue
of flame whose edges flicker as noise rises through it, ending where it started, so it loops. Run
from the repository's root:

    python tools/make_particle_textures.py

It needs only Python's standard library, and gives the same file every run.
"""

import math
import random
import struct
import zlib
from pathlib import Path

SIZE = 64
OUTPUT = Path("samples/assets_3d/textures/smoke.png")
FLAME_OUTPUT = Path("samples/assets_3d/textures/flame_sheet.png")
FLAME_GRID = 4


def value_noise(cells: int, seed: int):
    """A smooth random field over [0, 1)^2 that wraps, with `cells` random values across."""
    rng = random.Random(seed)
    grid = [[rng.random() for _ in range(cells)] for _ in range(cells)]

    def sample(x: float, y: float) -> float:
        fx, fy = x * cells, y * cells
        x0, y0 = int(fx) % cells, int(fy) % cells
        x1, y1 = (x0 + 1) % cells, (y0 + 1) % cells
        tx, ty = fx - int(fx), fy - int(fy)
        tx, ty = tx * tx * (3 - 2 * tx), ty * ty * (3 - 2 * ty)
        top = grid[y0][x0] * (1 - tx) + grid[y0][x1] * tx
        bottom = grid[y1][x0] * (1 - tx) + grid[y1][x1] * tx
        return top * (1 - ty) + bottom * ty

    return sample


def png(width: int, height: int, rows: list[bytes]) -> bytes:
    def chunk(kind: bytes, data: bytes) -> bytes:
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF))

    raw = b"".join(b"\x00" + row for row in rows)
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def smoke() -> bytes:
    octaves = [(value_noise(4, 1), 0.55), (value_noise(8, 2), 0.3), (value_noise(16, 3), 0.15)]
    rows = []
    for y in range(SIZE):
        row = bytearray()
        for x in range(SIZE):
            u, v = (x + 0.5) / SIZE, (y + 0.5) / SIZE
            distance = math.hypot(u - 0.5, v - 0.5) * 2.0
            falloff = max(0.0, 1.0 - distance)
            falloff = falloff * falloff * (3 - 2 * falloff)
            lumps = sum(noise(u, v) * weight for noise, weight in octaves)
            alpha = max(0.0, min(1.0, falloff * (0.35 + 0.9 * lumps)))
            shade = int(round(255 * (0.85 + 0.15 * lumps)))
            row += bytes((min(shade, 255), min(shade, 255), min(shade, 255),
                          int(round(alpha * 255))))
        rows.append(bytes(row))
    return png(SIZE, SIZE, rows)


def flame_sheet() -> bytes:
    """Each frame a white tongue of flame, widest low down and narrowing to a tip, its edge eaten
    by noise that rises one step a frame; after the last frame, the noise is back where it began."""
    frames = FLAME_GRID * FLAME_GRID
    octaves = [(value_noise(4, 11), 0.6), (value_noise(8, 12), 0.4)]
    size = SIZE * FLAME_GRID
    pixels = [[(0, 0, 0, 0)] * size for _ in range(size)]
    for frame in range(frames):
        rise = frame / frames
        left, top = (frame % FLAME_GRID) * SIZE, (frame // FLAME_GRID) * SIZE
        for y in range(SIZE):
            for x in range(SIZE):
                u, v = (x + 0.5) / SIZE, (y + 0.5) / SIZE
                # 0 at the flame's base, near the bottom, and 1 at its tip, near the top.
                height = (0.92 - v) / 0.82
                if height < 0.0 or height > 1.0:
                    continue
                half_width = 0.32 * math.sin(math.pi * min(1.0, height * 1.15 + 0.08)) ** 0.8
                across = abs(u - 0.5) / max(half_width, 1e-3)
                lumps = sum(noise(u, (v + rise) % 1.0) * w for noise, w in octaves)
                edge = 1.0 - across - (lumps - 0.5) * 0.9 * (0.3 + height)
                if edge <= 0.0:
                    continue
                alpha = min(1.0, edge * 2.2) * min(1.0, (1.0 - height) * 3.0 + 0.2)
                # Hottest, so whitest, low in the middle.
                core = max(0.0, 1.0 - across) * (1.0 - height)
                shade = 0.65 + 0.35 * core
                level = int(round(255 * shade))
                pixels[top + y][left + x] = (level, level, level, int(round(255 * alpha)))
    rows = [bytes(channel for pixel in row for channel in pixel) for row in pixels]
    return png(size, size, rows)


def main() -> None:
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    OUTPUT.write_bytes(smoke())
    print(f"Wrote {OUTPUT}")
    FLAME_OUTPUT.write_bytes(flame_sheet())
    print(f"Wrote {FLAME_OUTPUT}")


if __name__ == "__main__":
    main()
