# SPDX-License-Identifier: GPL-3.0-or-later
"""Render original Windows icons using a 24-unit drawing grid.

Run without arguments to rewrite the .ico files in src/icons. Pass
``--png PATH [--size N]`` to write the application icon as a PNG instead,
which is what the Linux AppImage build does.
"""

from pathlib import Path
import struct
import sys
import zlib


INK = 0x34485C
TEAL = 0x008879
BLUE = 0x246CB4
ORANGE = 0xB3503D


def polygon(color, points):
    def covers(x, y):
        inside = False
        for (a, b), (c, d) in zip(points, points[1:] + points[:1]):
            if (b > y) != (d > y) and x < (c - a) * (y - b) / (d - b) + a:
                inside = not inside
        return inside
    return color, covers


def rectangle(color, x, y, width, height):
    return polygon(color, [(x, y), (x + width, y), (x + width, y + height), (x, y + height)])


def disk(color, x, y, radius):
    return color, lambda a, b: (a - x) ** 2 + (b - y) ** 2 <= radius ** 2


def stroke(color, width, points):
    def covers(x, y):
        for (a, b), (c, d) in zip(points, points[1:]):
            dx, dy = c - a, d - b
            t = max(0, min(1, ((x - a) * dx + (y - b) * dy) / (dx * dx + dy * dy)))
            if (x - a - t * dx) ** 2 + (y - b - t * dy) ** 2 <= (width / 2) ** 2:
                return True
        return False
    return color, covers


def pixels(size, layers):
    step = 24 / size
    subsamples = (0.17, 0.5, 0.83)
    image = bytearray()
    mask = bytearray()
    for y in reversed(range(size)):
        mask_row = bytearray(((size + 31) // 32) * 4)
        for x in range(size):
            colors = []
            for dy in subsamples:
                for dx in subsamples:
                    point = ((x + dx) * step, (y + dy) * step)
                    for color, covers in reversed(layers):
                        if covers(*point):
                            colors.append(color)
                            break
            if colors:
                for shift in (0, 8, 16):
                    image.append(sum((color >> shift) & 255 for color in colors) // len(colors))
                image.append(255 * len(colors) // (len(subsamples) ** 2))
            else:
                image.extend(b"\0" * 4)
                mask_row[x // 8] |= 0x80 >> (x % 8)
        mask.extend(mask_row)
    header = struct.pack("<IiiHHIIIIII", 40, size, size * 2, 1, 32, 0,
                         len(image), 0, 0, 0, 0)
    return header + image + mask


def png_bytes(size, layers):
    """Encode the same drawing as an RGBA PNG, standard library only."""
    bitmap = pixels(size, layers)
    image = bitmap[40:40 + size * size * 4]
    rows = []
    for y in range(size):
        row = bytearray()
        for x in range(size):
            blue, green, red, alpha = image[(y * size + x) * 4:(y * size + x) * 4 + 4]
            row += bytes((red, green, blue, alpha))
        rows.append(bytes(row))
    rows.reverse()  # the bitmap is stored bottom-up, PNG is top-down

    def chunk(tag, payload):
        return (struct.pack(">I", len(payload)) + tag + payload
                + struct.pack(">I", zlib.crc32(tag + payload)))

    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(b"".join(b"\0" + row for row in rows), 9))
            + chunk(b"IEND", b""))


def write_icon(path, sizes, layers):
    offset = 6 + 16 * len(sizes)
    directory = bytearray(struct.pack("<HHH", 0, 1, len(sizes)))
    images = []
    for size in sizes:
        bitmap = pixels(size, layers)
        directory.extend(struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32,
                                    len(bitmap), offset))
        offset += len(bitmap)
        images.append(bitmap)
    path.write_bytes(directory + b"".join(images))


def main():
    png_path = None
    png_size = 256
    arguments = sys.argv[1:]
    while arguments:
        argument = arguments.pop(0)
        if argument == "--png":
            if not arguments:
                raise SystemExit("--png needs an output path")
            png_path = arguments.pop(0)
        elif argument == "--size":
            if not arguments:
                raise SystemExit("--size needs a pixel count")
            png_size = int(arguments.pop(0))
        else:
            raise SystemExit("unknown option: " + argument)

    folder = Path(__file__).resolve().parents[1] / "src" / "icons"
    frame = polygon(0x12283B, [(5, 1), (19, 1), (23, 5), (23, 19), (19, 23),
                               (5, 23), (1, 19), (1, 5)])
    app = [frame,
           stroke(0x39546B, 0.8, [(4, 8), (20, 8)]),
           stroke(0x39546B, 0.8, [(4, 16), (20, 16)]),
           stroke(0x5CDEC3, 2.0, [(5, 13), (8, 13), (10, 6), (13, 18), (16, 10), (19, 10)]),
           rectangle(0xFFC370, 17, 16, 3, 2)]
    if png_path:
        Path(png_path).write_bytes(png_bytes(png_size, app))
        return

    folder.mkdir(exist_ok=True)
    write_icon(folder / "app.ico", (16, 24, 32, 48, 64, 128, 256), app)
    glyphs = {
        "start": [polygon(TEAL, [(6, 3), (21, 12), (6, 21)])],
        "stop": [rectangle(ORANGE, 5, 5, 14, 14)],
        "scope": [stroke(INK, 1.3, [(3, 4), (3, 20), (21, 20)]),
                  stroke(TEAL, 2, [(5, 16), (8, 15), (11, 6), (14, 16), (17, 11), (21, 13)])],
        "calls": [stroke(INK, 1.7, [(5, 3), (19, 3), (19, 21), (5, 21), (5, 3)]),
                  rectangle(BLUE, 8, 7, 8, 2), rectangle(BLUE, 8, 11, 8, 2),
                  rectangle(BLUE, 8, 15, 5, 2)],
        "blind": [stroke(INK, 1.6, [(2, 12), (6, 7), (12, 5), (18, 7), (22, 12),
                                   (18, 17), (12, 19), (6, 17), (2, 12)]),
                  disk(BLUE, 12, 12, 3), stroke(ORANGE, 2.2, [(4, 20), (20, 4)])],
        "waterfall": [stroke(INK, 1.8, [(3, 4), (21, 4)]), stroke(INK, 1.8, [(3, 12), (21, 12)]),
                      stroke(INK, 1.8, [(3, 20), (21, 20)]), disk(TEAL, 8, 4, 2.7),
                      disk(TEAL, 15, 12, 2.7), disk(TEAL, 11, 20, 2.7)],
        "radio": [stroke(INK, 1.8, [(3, 7), (21, 7), (21, 20), (3, 20), (3, 7)]),
                  stroke(INK, 1.8, [(6, 7), (18, 2)]), rectangle(BLUE, 6, 10, 8, 5),
                  disk(TEAL, 17, 14, 2.1), rectangle(INK, 6, 17, 6, 1)],
        "read": [stroke(INK, 1.8, [(3, 4), (21, 4), (21, 20), (3, 20), (3, 4)]),
                 stroke(TEAL, 1.8, [(6, 14), (9, 14), (11, 9), (14, 15), (16, 11), (18, 11)])],
        "tune": [stroke(BLUE, 1.8, [(12, 2), (12, 7)]), stroke(BLUE, 1.8, [(12, 17), (12, 22)]),
                 stroke(BLUE, 1.8, [(2, 12), (7, 12)]), stroke(BLUE, 1.8, [(17, 12), (22, 12)]),
                 stroke(INK, 1.5, [(12, 5), (17, 7), (19, 12), (17, 17), (12, 19),
                                   (7, 17), (5, 12), (7, 7), (12, 5)]), disk(TEAL, 12, 12, 2.3)],
        "clear": [stroke(ORANGE, 2.3, [(6, 6), (18, 18)]), stroke(ORANGE, 2.3, [(6, 18), (18, 6)])],
    }
    for name, layers in glyphs.items():
        write_icon(folder / f"{name}.ico", (16, 20, 24, 32), layers)


if __name__ == "__main__":
    main()
