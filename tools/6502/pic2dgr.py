#!/usr/bin/env python3
"""Turn a picture into a double lo-res page for the web browser.

   python pic2dgr.py picture index.php [title] [gamma]

The page is a PHP file with two versions of the picture. A browser that
sends DGR16 in its user agent gets 16 colors and all 48 rows. An older one
gets black and white, 38 rows. gamma below 1 brightens the middle tones
(default 0.8). A fifth argument names a file for a preview of the 16-color
version. Needs Pillow.

Black and white: a text line per screen row, a hex digit per 2x2 cells, bit
3 left-top, bit 2 left-bottom, bit 1 right-top, bit 0 right-bottom, 1 is
white.

16 colors: 80 bytes per screen row, one per column, low nibble the top
block, high nibble the bottom, xor $55. Even columns are in aux memory
color order (rotated right one bit). The xor puts most of the bytes HTML
can not carry on pairs with gray, and gray has two equal codes.
"""
import sys
from PIL import Image, ImageEnhance, ImageFilter, ImageOps

COLS = 80
CELL = (4 / 80) / (3 / 48)  # width / height of one cell on a 4:3 screen
ATKINSON = ((1, 0), (2, 0), (-1, 1), (0, 1), (1, 1), (0, 2))
PALETTE = ((0, 0, 0), (227, 30, 96), (96, 78, 189), (255, 68, 253),
           (0, 163, 96), (156, 156, 156), (20, 207, 253), (208, 195, 255),
           (96, 114, 3), (255, 106, 60), (156, 156, 156), (255, 160, 208),
           (20, 245, 60), (208, 221, 141), (114, 255, 208), (255, 255, 255))
BAD = {0x00, 0x09, 0x0a, 0x0d, 0x20, 0x26, 0x3c}  # NUL, blanks, & and <


def load(path):
    im = Image.open(path).convert("RGBA")
    return Image.alpha_composite(Image.new("RGBA", im.size, "white"), im).convert("RGB")


def fit(im, rows):
    scale = min(rows / im.height, COLS * CELL / im.width)
    h = max(1, min(rows, round(im.height * scale)))
    w = max(2, min(COLS, 2 * round(im.width * scale / CELL / 2)))
    return im.resize((w, h), Image.LANCZOS)


def spread(a, x, y, err):
    """Atkinson dither: drops a quarter of the error, which keeps contrast."""
    for dx, dy in ATKINSON:
        if 0 <= x + dx < len(a[0]) and y + dy < len(a):
            t = a[y + dy][x + dx]
            for i, e in enumerate(err):
                t[i] += e / 8


def center(cells, rows, fill):
    h, w = len(cells), len(cells[0])
    left, top = (COLS - w) // 4 * 2, (rows - h) // 2
    out = [[fill] * COLS for _ in range(rows)]
    for y in range(h):
        out[top + y][left:left + w] = cells[y]
    return out


def bw_lines(im, gamma):
    im = fit(ImageOps.autocontrast(im.convert("L"), cutoff=2), 38)
    im = im.filter(ImageFilter.UnsharpMask(1.2, 130, 0))
    a = [[[(im.getpixel((x, y)) / 255) ** gamma] for x in range(im.width)]
         for y in range(im.height)]
    for y in range(im.height):
        for x in range(im.width):
            v = a[y][x][0]
            a[y][x][0] = int(v > 0.5)
            spread(a, x, y, [v - a[y][x][0]])
    p = center([[c[0] for c in r] for r in a], 38, 1)
    lines = []
    for y in range(0, 38, 2):
        s = "".join("%x" % (p[y][x] * 8 + p[y + 1][x] * 4 + p[y][x + 1] * 2 + p[y + 1][x + 1])
                    for x in range(0, COLS, 2))
        # The browser fills the rest white, but drops empty lines.
        lines.append(s.rstrip("f") or "f")
    return lines


def linear(c):
    c /= 255
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def oklab(rgb):
    r, g, b = (max(0.0, min(1.0, v)) for v in rgb)
    l = (0.4122 * r + 0.5363 * g + 0.0515 * b) ** (1 / 3)
    m = (0.2119 * r + 0.6807 * g + 0.1074 * b) ** (1 / 3)
    s = (0.0883 * r + 0.2817 * g + 0.6300 * b) ** (1 / 3)
    return (0.2105 * l + 0.7936 * m - 0.0041 * s,
            1.9780 * l - 2.4286 * m + 0.4506 * s,
            0.0259 * l + 0.7828 * m - 0.8087 * s)


def color_cells(im, gamma):
    im = fit(ImageOps.autocontrast(im, cutoff=1), 48)
    pal = [[linear(v) for v in c] for c in PALETTE]
    labs = [oklab(c) for c in pal]
    a = [[[linear(255 * (v / 255) ** gamma) for v in im.getpixel((x, y))]
          for x in range(im.width)] for y in range(im.height)]
    out = []
    for y in range(im.height):
        row = []
        for x in range(im.width):
            v = [max(0.0, min(1.0, t)) for t in a[y][x]]
            l = oklab(v)
            c = min(range(16), key=lambda i: (labs[i][0] - l[0]) ** 2 +
                    2.25 * ((labs[i][1] - l[1]) ** 2 + (labs[i][2] - l[2]) ** 2))
            row.append(c)
            spread(a, x, y, [p - q for p, q in zip(v, pal[c])])
        out.append(row)
    return center(out, 48, 0)


def encode(top, bottom, aux):
    codes = lambda c: (5, 10) if c in (5, 10) else (c,)
    # Two pairs per color order have no usable code; swap their blocks.
    for t, b in ((top, bottom), (bottom, top)):
        for i in codes(t):
            for j in codes(b):
                if aux:
                    i2, j2 = ((n >> 1) | (n << 3 & 8) for n in (i, j))
                else:
                    i2, j2 = i, j
                v = (i2 | j2 << 4) ^ 0x55
                if v not in BAD:
                    return v
    raise ValueError("no code for colors %d, %d" % (top, bottom))


def page(color, bw, title):
    text = title.replace("&", "").replace("<", "").replace("?>", "")
    text = text.encode("ascii", "ignore").decode()
    out = ["<?php",
           "/* Made by pic2dgr.py. A browser with DGR16 in its user agent gets 16 colors,",
           "   80 raw bytes per screen row, written here as hex. Older ones get black and",
           "   white. A word holds up to 79 characters, so each row is sent in two halves. */",
           "$agent = isset($_SERVER['HTTP_USER_AGENT']) ? $_SERVER['HTTP_USER_AGENT'] : '';",
           "header('Content-Type: text/html; charset=iso-8859-1');",
           "header('Cache-Control: no-cache, max-age=0');",
           "header('Vary: User-Agent');",
           "?>", "<html>", "<head>", "<title>%s</title>" % text, "</head>", "<body>", "<dgr>",
           "<?php if (strpos($agent, 'DGR16') !== false) {", "foreach (array("]
    for y in range(0, 48, 2):
        h = "".join("%02x" % encode(color[y][x], color[y + 1][x], x % 2 == 0) for x in range(COLS))
        out.append("'%s'," % h)
    out += [") as $row) {", "  echo implode(' ', str_split(pack('H*', $row), 40)), \"\\n\";", "}",
            "} else { ?>"]
    out += [l + "<br>" for l in bw]
    return "\n".join(out + ["<?php } ?>", "</body>", "</html>", ""])


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    arg = sys.argv + [""] * 4
    gamma = float(arg[4] or 0.8)
    picture = load(arg[1])
    cells = color_cells(picture, gamma)
    with open(arg[2], "w", encoding="ascii", newline="\n") as f:
        f.write(page(cells, bw_lines(picture, gamma), arg[3] or "FoumartGames"))
    if arg[5]:
        im = Image.new("RGB", (COLS, 48))
        im.putdata([PALETTE[c] for r in cells for c in r])
        im.resize((COLS * 8, 480), Image.NEAREST).save(arg[5])
