#!/usr/bin/env python3
"""Makes a font file for a small display from a bitmap font, and shows text with such a file.

    mkfont.py make FONT OUT [--size 12] [--height 12]     make the file OUT from the font FONT
    mkfont.py show FILE TEXT [--pitch 12] [--width 128]   print TEXT as dots, with the font file FILE

FONT is a font that FreeType can read (PCF, BDF, or TrueType with bitmaps of that size). --size is its size in
pixels. The font is not a part of esp-lain: get one with a license that you accept. The file from `make` contains the
pictures of the characters of that font, so the license of the font applies to it. The test used the 12-pixel font of
WenQuanYi Bitmap Song (wenquanyi_9pt.pcf from the Debian package xfonts-wqy, GPL 2 with the font exception).

Copy the file to the board with tools/files.py. A script on the board reads the records with fs.read(name, offset,
length), so the file does not have to fit into the memory of the script.

The format of the file (all numbers are little-endian):

    offset 0   4 bytes   "LFN1"
           4   1 byte    H: the height of a character in rows
           5   1 byte    C: the number of columns in a record
           6   1 byte    B: the number of bytes of one column (2 when H is larger than 8)
           7   1 byte    N: the number of ranges
           8   N * 12    the ranges, in the sequence of the code points. One range:
                             4 bytes   the first code point
                             4 bytes   the number of code points
                             4 bytes   the offset in the file of the record of the first code point
    Then the records. Each record has 1 + C * B bytes:
           0   1 byte    the width of the character in pixels (the distance to the next character);
                         0: the font does not have this character
           1   C * B     the columns from the left. One column is a number of B bytes: bit 0 is the top row.

The record of the code point `cp` in a range is at offset + (cp - first) * (1 + C * B).

This program needs Pillow (python3 -m pip install pillow) with FreeType.
"""
import argparse
import struct
import sys

# The code points that go into the file: (first, last).
RANGES = [
    (0x0020, 0x007E),  # ASCII
    (0x00A0, 0x00FF),  # Latin-1
    (0x2010, 0x203B),  # dashes, quotation marks, ellipsis
    (0x2100, 0x214F),  # letter-like signs (degree Celsius)
    (0x2190, 0x21FF),  # arrows
    (0x2200, 0x22FF),  # mathematical signs
    (0x2460, 0x24FF),  # numbers in circles
    (0x25A0, 0x25FF),  # squares, triangles, circles
    (0x2600, 0x266F),  # stars and other signs
    (0x3000, 0x303F),  # Chinese and Japanese punctuation
    (0x3040, 0x30FF),  # hiragana and katakana
    (0x3100, 0x312F),  # bopomofo
    (0x4E00, 0x9FFF),  # Chinese characters
    (0xFF00, 0xFF5F),  # full-width forms of ASCII
    (0xFFE0, 0xFFE6),  # full-width money signs
]


def make(args):
    from PIL import ImageFont

    font = ImageFont.truetype(args.font, args.size)
    height, cols = args.height, args.size
    nbytes = 2 if height > 8 else 1
    glyphs = {}  # code point -> (width, {(x, y), ...}) with y in the rows of the font
    used = [0] * 64  # used[y]: the number of characters with a dot in the row y of the font
    for first, last in RANGES:
        for cp in range(first, last + 1):
            ch = chr(cp)
            mask = font.getmask(ch, mode="1")
            width = int(round(font.getlength(ch)))
            box = mask.getbbox()
            if width <= 0 or (box is None and not ch.isspace() and cp != 0x3000):
                continue
            x0, y0 = font.getbbox(ch)[:2]
            dots = set()
            if box is not None:
                w = mask.size[0]
                for y in range(box[1], box[3]):
                    for x in range(box[0], box[2]):
                        if mask[y * w + x]:
                            dots.add((x0 + x, y0 + y))
                for y in {y for _, y in dots}:
                    if 0 <= y < len(used):
                        used[y] += 1
            glyphs[cp] = (min(width, cols), dots)
    # The rows of the font that go into the file: the `height` rows that cut the smallest number of characters.
    top = min(range(len(used) - height), key=lambda t: sum(used[:t]) + sum(used[t + height:]))
    cut = 0
    size = 1 + cols * nbytes
    offset = 8 + 12 * len(RANGES)
    head = b"LFN1" + bytes([height, cols, nbytes, len(RANGES)])
    body = bytearray()
    for first, last in RANGES:
        head += struct.pack("<III", first, last - first + 1, offset + len(body))
        for cp in range(first, last + 1):
            rec = bytearray(size)
            if cp in glyphs:
                width, dots = glyphs[cp]
                rec[0] = width
                lost = False
                for x, y in dots:
                    if 0 <= x < cols and top <= y < top + height:
                        bit = y - top
                        rec[1 + x * nbytes + bit // 8] |= 1 << (bit % 8)
                    else:
                        lost = True
                cut += lost
            body += rec
    with open(args.out, "wb") as f:
        f.write(head + body)
    total = sum(last - first + 1 for first, last in RANGES)
    print("%s: %d bytes, %d of %d code points have a character, records of %d bytes" %
          (args.out, len(head) + len(body), len(glyphs), total, size))
    print("rows %d to %d of the font; %d characters lost dots at the edges" % (top, top + height - 1, cut))


class Font:
    """Reads a file that `make` wrote. The script on the board does the same with fs.read."""

    def __init__(self, path):
        self.f = open(path, "rb")
        head = self.f.read(8)
        if head[:4] != b"LFN1":
            sys.exit("%s is not a font file of mkfont.py" % path)
        self.height, self.cols, self.nbytes, n = head[4:8]
        self.size = 1 + self.cols * self.nbytes
        self.ranges = [struct.unpack("<III", self.f.read(12)) for _ in range(n)]

    def glyph(self, cp):
        """Returns (width, [column numbers]), or None when the file does not have the character."""
        for first, count, offset in self.ranges:
            if first <= cp < first + count:
                self.f.seek(offset + (cp - first) * self.size)
                rec = self.f.read(self.size)
                if rec[0] == 0:
                    return None
                step = self.nbytes
                return rec[0], [int.from_bytes(rec[1 + i * step:1 + (i + 1) * step], "little") for i in range(self.cols)]
        return None


def show(args):
    font = Font(args.file)
    lines, row, x = [], {}, 0
    for ch in args.text:
        g = font.glyph(ord(ch)) or font.glyph(ord("?"))
        if ch == "\n" or x + g[0] > args.width:
            lines.append(row)
            row, x = {}, 0
            if ch == "\n":
                continue
        for i in range(g[0]):
            row[x + i] = g[1][i]
        x += g[0]
    lines.append(row)
    for row in lines:
        for y in range(args.pitch):
            print("".join("#" if row.get(x, 0) >> y & 1 else "." for x in range(args.width)))


def main():
    ap = argparse.ArgumentParser(description="Font files for a small display.")
    sub = ap.add_subparsers(dest="cmd", required=True)
    m = sub.add_parser("make")
    m.add_argument("font")
    m.add_argument("out")
    m.add_argument("--size", type=int, default=12, help="the size of the font in pixels (default 12)")
    m.add_argument("--height", type=int, default=12, help="the rows of one character in the file (default 12)")
    s = sub.add_parser("show")
    s.add_argument("file")
    s.add_argument("text")
    s.add_argument("--pitch", type=int, default=12, help="the rows from one line to the next (default 12)")
    s.add_argument("--width", type=int, default=128, help="the width of the display in pixels (default 128)")
    args = ap.parse_args()
    if args.cmd == "make":
        if not 1 <= args.height <= 16 or not 1 <= args.size <= 16:
            sys.exit("the size and the height must be 1 to 16")
        make(args)
    else:
        show(args)


if __name__ == "__main__":
    main()
