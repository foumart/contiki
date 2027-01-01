#!/usr/bin/env python3
"""Turn a picture into a double lo-res page for the web browser.

   python pic2dgr.py picture index.php [title] [gamma] [preview.png]
                     [--dither N] [--strength N] [--saturation X]
                     [--contrast X] [--hue X] [--skip N,N] [--b2d [EXE] [--palette N]]
                     [--cells] [--gr] [--mix]

The page is a PHP file with two versions of the picture. A browser that
sends DGR16 in its user agent gets 16 colors and all 48 rows. An older one
gets black and white, 38 rows. preview.png shows the 16-color version.

Settings of the 16-color picture:
  gamma         below 1 brightens the middle tones (0.8; 1 with --b2d)
  --dither      1 Floyd-Steinberg, 2 Jarvis, 3 Stucki, 4 Atkinson (default),
                5 Burkes, 6 Sierra, 7 Sierra Two, 8 Sierra Lite
  --strength    how much of the dither: 0 none, 50 halfway, 100 all (default)
  --saturation  above 1 for stronger colors, 0 for gray (1)
  --contrast    above 1 for more contrast (1)
  --hue         how much the color counts against the brightness when the
                nearest of the 16 colors is picked (1.5). Not with --b2d.
  --skip        colors to leave out, such as 1,3,9,11 for no red or pink. Not
                with --b2d. 0 black, 1 red, 2 dark blue, 3 purple, 4 dark
                green, 5 and 10 gray, 6 medium blue, 7 light blue, 8 brown
                (olive), 9 orange, 11 pink, 12 green, 13 yellow, 14 aqua,
                15 white

--b2d lets Bill Buckels' bmp2dhr pick the colors, with --palette 0 to 16
(default 5 tohgr) and one more dither, 9 Buckels. Use the b2d.exe of
bmp2dhr; the one that comes with buckshot shows half of the picture.

--gr makes a 40x48 lo-res page (<gr16>) for browsers with GR16 in their user
agent, with the same settings but no --b2d. The others get black and white.

--mix makes a picture of 40 rows with four lines of text below it, for browsers
with MIX in their user agent. Write the text, links and forms into the page
where it says so. Not with --b2d. The others get the black and white picture
without the text.

An 80x48 picture (40x48 with --gr, 40 high with --mix) is used as it is, a pixel per cell. --cells does the same
with a narrower one of the same height and an even width. Needs Pillow.

Black and white: a text line per screen row, a hex digit per 2x2 cells, bit
3 left-top, bit 2 left-bottom, bit 1 right-top, bit 0 right-bottom, 1 is
white.

16 colors: 80 bytes per screen row, one per column, low nibble the top
block, high nibble the bottom, xor $55. Even columns are in aux memory
color order (rotated right one bit). With --gr it is 40 bytes, none rotated. The xor puts most of the bytes HTML
can not carry on pairs with gray, and gray has two equal codes.
"""
import argparse
import os
import subprocess
import tempfile
from PIL import Image, ImageEnhance, ImageFilter, ImageOps

COLS = 80
ROWS = 48
CELL = (4 / 80) / (3 / 48)  # width / height of one cell on a 4:3 screen
# Error diffusion by b2d's numbers: divisor, then (dx, dy, weight).
DITHERS = {
    1: (16, ((1, 0, 7), (-1, 1, 3), (0, 1, 5), (1, 1, 1))),  # Floyd-Steinberg
    2: (48, ((1, 0, 7), (2, 0, 5), (-2, 1, 3), (-1, 1, 5), (0, 1, 7), (1, 1, 5), (2, 1, 3),
             (-2, 2, 1), (-1, 2, 3), (0, 2, 5), (1, 2, 3), (2, 2, 1))),  # Jarvis
    3: (42, ((1, 0, 8), (2, 0, 4), (-2, 1, 2), (-1, 1, 4), (0, 1, 8), (1, 1, 4), (2, 1, 2),
             (-2, 2, 1), (-1, 2, 2), (0, 2, 4), (1, 2, 2), (2, 2, 1))),  # Stucki
    # Atkinson drops a quarter of the error, which keeps contrast.
    4: (8, ((1, 0, 1), (2, 0, 1), (-1, 1, 1), (0, 1, 1), (1, 1, 1), (0, 2, 1))),
    5: (32, ((1, 0, 8), (2, 0, 4), (-2, 1, 2), (-1, 1, 4), (0, 1, 8), (1, 1, 4),
             (2, 1, 2))),  # Burkes
    6: (32, ((1, 0, 5), (2, 0, 3), (-2, 1, 2), (-1, 1, 4), (0, 1, 5), (1, 1, 4), (2, 1, 2),
             (-1, 2, 2), (0, 2, 3), (1, 2, 2))),  # Sierra
    7: (16, ((1, 0, 4), (2, 0, 3), (-2, 1, 1), (-1, 1, 2), (0, 1, 3), (1, 1, 2),
             (2, 1, 1))),  # Sierra Two
    8: (4, ((1, 0, 2), (-1, 1, 1), (0, 1, 1))),  # Sierra Lite
}
PALETTE = ((0, 0, 0), (227, 30, 96), (96, 78, 189), (255, 68, 253),
           (0, 163, 96), (156, 156, 156), (20, 207, 253), (208, 195, 255),
           (96, 114, 3), (255, 106, 60), (156, 156, 156), (255, 160, 208),
           (20, 245, 60), (208, 221, 141), (114, 255, 208), (255, 255, 255))
BAD = {0x00, 0x09, 0x0a, 0x0d, 0x20, 0x26, 0x3c}  # NUL, blanks, & and <


def load(path):
    im = Image.open(path).convert("RGBA")
    return Image.alpha_composite(Image.new("RGBA", im.size, "white"), im).convert("RGB")


def fit(im, rows, cells=False):
    if cells or im.size == (COLS, ROWS):  # drawn for the screen: a pixel per cell
        return im if rows == ROWS else im.resize((2 * round(im.width * rows / ROWS / 2), rows), Image.LANCZOS)
    scale = min(rows / im.height, COLS * CELL / im.width)
    h = max(1, min(rows, round(im.height * scale)))
    w = max(2, min(COLS, 2 * round(im.width * scale / CELL / 2)))
    return im.resize((w, h), Image.LANCZOS)


def spread(a, x, y, err, dither=4, strength=100):
    div, cells = DITHERS[dither]
    for dx, dy, n in cells:
        if 0 <= x + dx < len(a[0]) and y + dy < len(a):
            t = a[y + dy][x + dx]
            for i, e in enumerate(err):
                t[i] += e * n / div * strength / 100


def tune(im, saturation, contrast, cells=False):
    """The color picture at its cell size, black and white stretched to full."""
    im = fit(ImageOps.autocontrast(im, cutoff=1), ROWS, cells)
    if saturation != 1:
        im = ImageEnhance.Color(im).enhance(saturation)
    if contrast != 1:
        im = ImageEnhance.Contrast(im).enhance(contrast)
    return im


def center(cells, rows, fill):
    h, w = len(cells), len(cells[0])
    left, top = (COLS - w) // 4 * 2, (rows - h) // 2
    out = [[fill] * COLS for _ in range(rows)]
    for y in range(h):
        out[top + y][left:left + w] = cells[y]
    return out


def bw_lines(im, gamma, cells=False):
    im = fit(ImageOps.autocontrast(im.convert("L"), cutoff=2), 38, cells)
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


def color_cells(im, gamma, dither, strength, hue, skip=()):
    use = [i for i in range(16) if i not in skip]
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
            c = min(use, key=lambda i: (labs[i][0] - l[0]) ** 2 +
                    hue * hue * ((labs[i][1] - l[1]) ** 2 + (labs[i][2] - l[2]) ** 2))
            row.append(c)
            spread(a, x, y, [p - q for p, q in zip(v, pal[c])], dither, strength)
        out.append(row)
    return center(out, ROWS, 0)


def b2d_cells(im, gamma, exe, dither, palette, strength):
    im = im.point(lambda v: round(255 * (v / 255) ** gamma))
    full = Image.new("RGB", (COLS, 48))
    full.paste(im, ((COLS - im.width) // 4 * 2, (48 - im.height) // 2))
    opts = ["DL", "P%d" % palette]
    if strength > 0:
        opts.append("D%d" % dither)
        if strength < 100:
            opts.append("R%d" % (100 - strength))
    with tempfile.TemporaryDirectory() as d:
        full.save(os.path.join(d, "pic.bmp"))
        run = subprocess.run([exe, "pic.bmp"] + opts, cwd=d, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            with open(os.path.join(d, "PIC.DLO"), "rb") as f:
                data = f.read()[2:]
        except FileNotFoundError:
            raise SystemExit("b2d failed:\n" + run.stdout.decode("latin1"))
    # Per text row 40 aux bytes (even columns), then 40 main bytes.
    cells = [[0] * COLS for _ in range(48)]
    for y in range(48):
        for x in range(COLS):
            v = data[y // 2 * 80 + x % 2 * 40 + x // 2] >> (y % 2 * 4) & 15
            cells[y][x] = v if x % 2 else (v << 1 & 15) | v >> 3
    return cells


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


def page(color, bw, title, gr=False, mix=False):
    text = title.replace("&", "").replace("<", "").replace("?>", "")
    text = text.encode("ascii", "ignore").decode()
    if gr:
        about = ["/* Made by pic2dgr.py --gr. A browser with GR16 in its user agent gets 16 colors,",
                 "   40 raw bytes per screen row, written here as hex. Others get black and white.",
                 "   The space in ' GR16' matters, as DGR16 has GR16 in it. */"]
        word, tag, end = " GR16", "<gr16>", "<br>\\n"
    else:
        about = ["/* Made by pic2dgr.py. A browser with DGR16 in its user agent gets 16 colors,",
                 "   80 raw bytes per screen row, written here as hex. Older ones get black and",
                 "   white. A word holds up to 39 characters in the 40-column browser, so each row",
                 "   is sent in four pieces. <gr> before <dgr> tells that browser it is color. */"]
        word, tag, end = "DGR16", "<gr><dgr>", "\\n"
    if mix:
        about = ["/* Made by pic2dgr.py --mix. A browser with MIX in its user agent gets 16 colors",
                 "   and four lines of text, others black and white. Each string is one of the 20",
                 "   picture rows as raw bytes in hex. <gr2> tells the browser that text follows. */"]
        word, tag = " MIX ", "<gr2><gr16>" if gr else "<gr2><dgr>"
    out = ["<?php"] + about + [
           "$agent = isset($_SERVER['HTTP_USER_AGENT']) ? $_SERVER['HTTP_USER_AGENT'] : '';",
           "header('Content-Type: text/html; charset=iso-8859-1');",
           "header('Cache-Control: no-cache, max-age=0');",
           "header('Vary: User-Agent');",
           "?>", "<html>", "<head>", "<title>%s</title>" % text, "</head>", "<body>",
           "<?php if (strpos($agent, '%s') !== false) {" % word, "echo '%s';" % tag, "foreach (array("]
    for y in range(0, len(color), 2):
        h = "".join("%02x" % encode(color[y][x], color[y + 1][x], not gr and x % 2 == 0)
                    for x in range(len(color[y])))
        out.append("'%s'," % h)
    out += [") as $row) {", "  echo implode(' ', str_split(pack('H*', $row), 20)), \"%s\";" % end, "}",
            "} else { ?>", "<dgr>"]
    if mix:
        out[-2:-1] = ["?>", "<?php /* four lines of text, links and forms */ ?>",
                      "%s<br>" % text, '<a href="/">Home</a>', "<?php } else { ?>"]
    out += [l + "<br>" for l in bw]
    return "\n".join(out + ["<?php } ?>", "</body>", "</html>", ""])


def color_list(text):
    colors = {int(n) for n in text.split(",")}
    if not colors <= set(range(16)) or len(colors) == 16:
        raise ValueError
    return colors


def main():
    global COLS, CELL, ROWS
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("picture")
    ap.add_argument("page")
    ap.add_argument("title", nargs="?", default="FoumartGames")
    ap.add_argument("gamma", nargs="?", type=float)
    ap.add_argument("preview", nargs="?")
    ap.add_argument("--b2d", nargs="?", metavar="EXE", const="C:/Standalone/bmp2dhr/b2d.exe")
    ap.add_argument("--dither", type=int, default=4, choices=range(1, 10), metavar="N")
    ap.add_argument("--saturation", type=float, default=1.0, metavar="X")
    ap.add_argument("--contrast", type=float, default=1.0, metavar="X")
    ap.add_argument("--hue", type=float, default=1.5, metavar="X")
    ap.add_argument("--skip", type=color_list, default=(), metavar="N,N")
    ap.add_argument("--palette", type=int, default=5, choices=range(17), metavar="N")
    ap.add_argument("--strength", type=int, default=100, choices=range(101), metavar="N")
    ap.add_argument("--cells", action="store_true")
    ap.add_argument("--gr", action="store_true")
    ap.add_argument("--mix", action="store_true")
    a = ap.parse_args()
    if a.gr and a.b2d:
        ap.error("--gr does not work with --b2d")
    if a.mix and a.b2d:
        ap.error("--mix does not work with --b2d")
    if a.mix:
        ROWS = 40
    if a.dither == 9 and not a.b2d:
        ap.error("--dither 9 needs --b2d")
    picture = plain = load(a.picture)
    if a.gr:
        COLS, CELL = 40, CELL * 2
        if picture.size == (80, ROWS):  # drawn for double lo-res
            picture = picture.resize((40, ROWS), Image.BOX)
        elif a.cells or picture.size == (40, ROWS):  # the fallback has twice the columns
            plain = picture.resize((picture.width * 2, picture.height), Image.NEAREST)
    if a.cells and (picture.height != ROWS or picture.width > COLS or picture.width % 2):
        ap.error("--cells needs a picture %d high, at most %d wide, an even width" % (ROWS, COLS))
    tuned = tune(picture, a.saturation, a.contrast, a.cells)
    if a.b2d:
        cells = b2d_cells(tuned, a.gamma or 1.0, a.b2d, a.dither, a.palette, a.strength)
    else:
        cells = color_cells(tuned, a.gamma or 0.8, a.dither, a.strength, a.hue, a.skip)
    width, COLS, CELL = COLS, 80, (4 / 80) / (3 / 48)
    with open(a.page, "w", encoding="ascii", newline="\n") as f:
        f.write(page(cells, bw_lines(plain, 0.8, a.cells), a.title, a.gr, a.mix))
    if a.preview:
        im = Image.new("RGB", (width, ROWS))
        im.putdata([PALETTE[c] for r in cells for c in r])
        im.resize((640, ROWS * 10), Image.NEAREST).save(a.preview)


if __name__ == "__main__":
    main()
