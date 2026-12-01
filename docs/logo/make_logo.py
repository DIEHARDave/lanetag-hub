"""Generate the LaneTag Hub logos from LaneTag's (the ESP32 Wi-Fi reader).

Usage: python make_logo.py LANETAG_LOGO_DIR Poppins-Bold.ttf OUTPUT_DIR

LANETAG_LOGO_DIR is LaneTag's docs/logo (lanetag-logo.svg). The hub's mark
is four of LaneTag's spools in a row, like a multi-filament unit, each
with its own filament color (front spool blue, the hub's accent); no
reader card. The "Tag" of the wordmark is blue and a "HUB" tag sits under
it (Poppins Bold, SIL OFL, converted to outlines like LaneTag's).
LaneTag's canvas and wordmark size are kept, so the family logos line up.
Needs fontTools. Tag code from lanetag-usb-bridge's docs/logo/make_logo.py.
"""
import math
import os
import re
import sys

from fontTools.pens.boundsPen import BoundsPen
from fontTools.pens.svgPathPen import SVGPathPen
from fontTools.pens.transformPen import TransformPen
from fontTools.ttLib import TTFont

SRC, FONT, OUT = sys.argv[1], sys.argv[2], sys.argv[3]

INK = "#1b2632"
SLATE_D = "#243241"
GREY = "#c8d0d8"
WHITE = "#ffffff"
DARK_TEXT = "#eef2f6"
# LaneTag's orange -> blue for the hub
ACCENT = {"#f28a1e": "#2f7fdc", "#c9650f": "#1f5ca8"}
PURPLE = ACCENT["#f28a1e"]
# Filament in the spool windows (top, right, bottom, left): fill, coil lines
WINDOWS = [("#2f7fdc", "#1f5ca8"), ("#f5b301", "#c28a00"),
           ("#e5484d", "#b3303a"), ("#2fa24a", "#1f7a35")]
# Spools back (left) to front (right): filament fill, coil lines
SPOOLS = [("#2fa24a", "#1f7a35"), ("#e5484d", "#b3303a"),
          ("#f5b301", "#c28a00"), ("#2f7fdc", "#1f5ca8")]
SCALE = 0.80            # each spool, of LaneTag's
STEP = 52               # spool to spool, px
LEFT = 6                # left edge of the back spool's front face
RISE = 7                # each spool further back sits this much higher
SPOOL_LEFT, SPOOL_MID = 100, 197    # LaneTag's spool: face left edge, mid height


def f(v):
    s = "%.2f" % v
    s = s.rstrip("0").rstrip(".")
    return "0" if s == "-0" else s


def text_path(text, x, baseline, size, color, path_id, tracking=0.02):
    font = TTFont(FONT)
    gs, cmap = font.getGlyphSet(), font.getBestCmap()
    s = size / font["head"].unitsPerEm
    px, ds = x, []
    for ch in text:
        pen = SVGPathPen(gs, ntos=f)
        gs[cmap[ord(ch)]].draw(TransformPen(pen, (s, 0, 0, -s, px, baseline)))
        ds.append(pen.getCommands())
        px += gs[cmap[ord(ch)]].width * s + tracking * size
    return '<path id="%s" fill="%s" d="%s"/>' % (path_id, color, "".join(ds)), px - x - tracking * size



def wordmark_ink():
    """Ink box of LaneTag's wordmark (LaneTag make_logo.py: x 444,
    baseline 244, size 128, tracking -0.01)."""
    font = TTFont(FONT)
    gs, cmap = font.getGlyphSet(), font.getBestCmap()
    s = 128 / font["head"].unitsPerEm
    pen_x, box = 444, None
    for ch in "LaneTag":
        g = gs[cmap[ord(ch)]]
        bp = BoundsPen(gs)
        g.draw(TransformPen(bp, (s, 0, 0, -s, pen_x, 244)))
        if bp.bounds:
            b = bp.bounds
            box = b if box is None else (min(box[0], b[0]), min(box[1], b[1]), max(box[2], b[2]), max(box[3], b[3]))
        pen_x += g.width * s - 0.01 * 128
    return box


def tag(word):
    """Blue tag under the wordmark, right-aligned with its ink; the
    canvas and the wordmark stay exactly LaneTag's."""
    size, pad_x, h, gap = 40, 16, 56, 18
    x0, _, x1, y1 = wordmark_ink()      # y1: bottom of the "g"
    _, w = text_path(word, 0, 0, size, WHITE, "word-tag")
    tw = w + 2 * pad_x
    x, top = x1 - tw, y1 + gap
    # cap height of Poppins Bold ~0.7 em: centre the letters in the tag
    glyphs, _ = text_path(word, x + pad_x, top + h / 2 + 0.35 * size, size, WHITE,
                          "word-" + word.lower())
    rect = '<rect x="%s" y="%s" width="%s" height="%d" rx="12" fill="%s"/>' % (f(x), f(top), f(tw), h, PURPLE)
    return '<g id="%s-tag">\n%s\n%s\n</g>' % (word.lower(), rect, glyphs)



def spool_group(src_svg):
    """LaneTag's <g id="spool"> (flanges, filament, windows, bore, sticker)."""
    start = src_svg.index('<g id="spool">')
    end = src_svg.index('<g id="hardware">')
    return src_svg[start:end].rstrip()


def spool_copy(group, k, fill, coil, sticker):
    """Spool k (0 = back), recolored, ids made unique, placed in the row."""
    g = group.replace("#f28a1e", fill).replace("#c9650f", coil)
    g = re.sub(r'id="([^"]+)"', lambda m: 'id="h%d-%s"' % (k, m.group(1)), g)
    g = re.sub(r"url\(#([^)]+)\)", lambda m: "url(#h%d-%s)" % (k, m.group(1)), g)
    if not sticker:
        g = re.sub(r'<g id="h%d-nfc-sticker">.*?</g>\s*</g>' % k, "", g, flags=re.S)
    x = LEFT + k * STEP - SPOOL_LEFT * SCALE
    y = 200 - SPOOL_MID * SCALE - (len(SPOOLS) - 1 - k) * RISE
    return '<g transform="translate(%s %s) scale(%s)">\n%s\n</g>' % (f(x), f(y), SCALE, g)


def spools(src_svg):
    group = spool_group(src_svg)
    last = len(SPOOLS) - 1
    return '<g id="spools">\n%s\n</g>' % "\n".join(
        spool_copy(group, k, fill, coil, k == last) for k, (fill, coil) in enumerate(SPOOLS))


def lockup(src_svg, lane_color):
    head = src_svg[:src_svg.index('<g id="spool">')]
    word = src_svg[src_svg.index('<g id="wordmark"'):src_svg.index("</svg>")]
    word = word.replace("#f28a1e", PURPLE)
    word = re.sub(r'(<path id="word-lane" fill=")[^"]+', r"\g<1>" + lane_color, word)
    head = head.replace("<title>LaneTag</title>", "<title>LaneTag Hub (lanetag-hub)</title>")
    return head + spools(src_svg) + "\n" + word + tag("HUB") + "\n</svg>\n"


def mark(src_svg):
    """The four spools alone on a square canvas."""
    w = LEFT * 2 + (len(SPOOLS) - 1) * STEP + 304 * SCALE
    pad = (w - 400) / 2
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 %s %s %s" width="512" height="512">\n'
            '<title>LaneTag Hub (lanetag-hub)</title>\n%s\n</svg>\n'
            % (f(-pad), f(w), f(w), spools(src_svg)))


src = open(os.path.join(SRC, "lanetag-logo.svg"), encoding="utf-8").read()
for name, lane in (("lanetag-hub-logo.svg", SLATE_D),
                   ("lanetag-hub-logo-dark.svg", DARK_TEXT)):
    open(os.path.join(OUT, name), "w", encoding="utf-8").write(lockup(src, lane))
open(os.path.join(OUT, "lanetag-hub-mark.svg"), "w", encoding="utf-8").write(mark(src))
