"""Generate the LaneTag Hub logos from LaneTag's (the ESP32 Wi-Fi reader).

Usage: python make_logo.py LANETAG_LOGO_DIR Poppins-Bold.ttf OUTPUT_DIR

LANETAG_LOGO_DIR is LaneTag's docs/logo (lanetag-logo.svg). The hub's mark
is a four-lane filament unit in the style of an AFC Box Turtle: four of
LaneTag's spools (mirrored, front spool on the left) standing in a box with
a lane module and status LED per spool, and LaneTag's ESP32 board beside
it with a USB cable into the box. Each spool has its own filament color,
the front one blue, the hub's accent. The "Tag" of the wordmark is blue and
a "HUB" tag sits under it (Poppins Bold, SIL OFL, converted to outlines
like LaneTag's). LaneTag's canvas and wordmark size are kept, so the family
logos line up. Needs fontTools. Tag and USB plug code from
lanetag-usb-bridge's docs/logo/make_logo.py.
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
SLATE = "#3a4e63"
PANEL = "#2c3c4e"
GREY = "#c8d0d8"
WHITE = "#ffffff"
DARK_TEXT = "#eef2f6"
BLUE = "#2f7fdc"            # the hub's accent (LaneTag's orange in its logo)
# Spools front (left) to back (right): filament fill, coil lines
SPOOLS = [(BLUE, "#1f5ca8"), ("#f5b301", "#c28a00"),
          ("#e5484d", "#b3303a"), ("#2fa24a", "#1f7a35")]

# LaneTag's spool: x of the front face's left edge, of the face's right
# edge, of the back flange's right edge; mid height
SP_FACE_L, SP_FACE_R, SP_BACK_R, SP_MID = 100, 324, 404, 197
SCALE = 0.54            # each spool, of LaneTag's
STEP = 46               # spool to spool, px
RISE = 0                # each spool further back sits this much higher (0: level row)
FRONT_MID = 196         # mid height of the front spool

# The box (canvas px)
BOX_L, BOX_R = 106, 424
PANEL_TOP = 66          # back panel
LIP_TOP, LIP_BOT = 238, 348     # front lip with the lane modules

# LaneTag's ESP32 board (LaneTag make_logo.py ESP_C...): centre, angle,
# size; and where it goes here
ESP_C, ESP_DEG, ESP_H = (108, 296), 5, 104
ESP_AT = (50, 186)
LINK_Y = 296            # board-to-box cable enters the box here
USB_END_Y = 318         # top of the USB plug hanging below the board


def f(v):
    s = "%.2f" % v
    s = s.rstrip("0").rstrip(".")
    return "0" if s == "-0" else s


def rot(px, py, cx, cy, deg):
    a = math.radians(deg)
    dx, dy = px - cx, py - cy
    return cx + dx * math.cos(a) - dy * math.sin(a), cy + dx * math.sin(a) + dy * math.cos(a)


# ---- wordmark tag -----------------------------------------------------------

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
    rect = '<rect x="%s" y="%s" width="%s" height="%d" rx="12" fill="%s"/>' % (f(x), f(top), f(tw), h, BLUE)
    return '<g id="%s-tag">\n%s\n%s\n</g>' % (word.lower(), rect, glyphs)


# ---- spools -----------------------------------------------------------------

def spool_group(src_svg):
    """LaneTag's <g id="spool"> (flanges, filament, windows, bore, sticker)."""
    start = src_svg.index('<g id="spool">')
    end = src_svg.index('<g id="hardware">')
    return src_svg[start:end].rstrip()


def face_right(k):
    """Right edge of spool k's (mirrored) front face; k 0 = front."""
    return BOX_L + 10 + (SP_BACK_R - SP_FACE_L) * SCALE + k * STEP


def face_centre(k):
    return face_right(k) - (SP_FACE_R - SP_FACE_L) / 2 * SCALE


def spool_copy(group, k, fill, coil):
    """Spool k recolored, ids made unique, mirrored and placed in the row."""
    g = group.replace("#f28a1e", fill).replace("#c9650f", coil)
    g = re.sub(r'id="([^"]+)"', lambda m: 'id="h%d-%s"' % (k, m.group(1)), g)
    g = re.sub(r"url\(#([^)]+)\)", lambda m: "url(#h%d-%s)" % (k, m.group(1)), g)
    if k:   # the tag sticker on the front spool only
        g = re.sub(r'<g id="h%d-nfc-sticker">.*?</g>\s*</g>' % k, "", g, flags=re.S)
    # mirrored: x' = tx - SCALE * x, so the face's left edge lands at face_right
    tx = face_right(k) + SP_FACE_L * SCALE
    ty = FRONT_MID - k * RISE - SP_MID * SCALE
    return '<g transform="translate(%s %s) scale(%s %s)">\n%s\n</g>' % (
        f(tx), f(ty), f(-SCALE), SCALE, g)


def spools(src_svg):
    group = spool_group(src_svg)
    # back to front, so the front spool is drawn last
    return '<g id="spools">\n%s\n</g>' % "\n".join(
        spool_copy(group, k, *SPOOLS[k]) for k in reversed(range(len(SPOOLS))))


# ---- box --------------------------------------------------------------------

def box_back():
    """Back panel and floor the spools stand in."""
    return ('<g id="box-back">\n'
            '<rect x="%s" y="%s" width="%s" height="%s" rx="14" fill="%s" stroke="%s" stroke-width="3"/>\n'
            '<rect x="%s" y="%s" width="%s" height="10" rx="5" fill="%s"/>\n'
            '</g>' % (f(BOX_L + 8), PANEL_TOP, f(BOX_R - BOX_L - 16), LIP_TOP + 20 - PANEL_TOP,
                      PANEL, INK, f(BOX_L + 20), PANEL_TOP + 10, f(BOX_R - BOX_L - 40), SLATE))


def box_front():
    """Front lip with a lane module and status LED under each spool."""
    o = ['<g id="box-front">',
         '<rect x="%s" y="%s" width="%s" height="%s" rx="14" fill="%s" stroke="%s" stroke-width="3"/>'
         % (BOX_L, LIP_TOP, BOX_R - BOX_L, LIP_BOT - LIP_TOP, SLATE_D, INK)]
    for foot in (BOX_L + 22, BOX_R - 62):
        o.append('<rect x="%s" y="%s" width="40" height="14" rx="4" fill="%s" stroke="%s" stroke-width="3"/>'
                 % (foot, LIP_BOT - 3, INK, INK))
    mw, mh, top = 40, 58, LIP_TOP + 22
    for k, (fill, coil) in enumerate(SPOOLS):
        cx = face_centre(k)
        x = cx - mw / 2
        # filament from the spool down into its lane module
        o.append('<path d="M%s %sV%s" stroke="%s" stroke-width="5" stroke-linecap="round"/>'
                 % (f(cx), LIP_TOP - 6, top + 6, fill))
        o.append('<rect x="%s" y="%s" width="%d" height="%d" rx="8" fill="%s" stroke="%s" stroke-width="3"/>'
                 % (f(x), top, mw, mh, SLATE, INK))
        o.append('<circle cx="%s" cy="%s" r="9" fill="%s" stroke="%s" stroke-width="2.5"/>'
                 % (f(cx), top + 20, fill, INK))
        o.append('<circle cx="%s" cy="%s" r="3" fill="%s" opacity="0.8"/>'
                 % (f(cx - 3), top + 17, WHITE))
        o.append('<rect x="%s" y="%s" width="%d" height="6" rx="3" fill="%s"/>'
                 % (f(x + 9), top + mh - 16, mw - 18, PANEL))
    o.append("</g>")
    return "\n".join(o)


# ---- ESP32 and USB ----------------------------------------------------------

def esp32(src_svg):
    """LaneTag's ESP32 board, moved to ESP_AT."""
    start = src_svg.index('<g id="esp32"')
    end = src_svg.index('<g id="nfc-card"')
    dx, dy = ESP_AT[0] - ESP_C[0], ESP_AT[1] - ESP_C[1]
    return '<g transform="translate(%s %s)">\n%s\n</g>' % (dx, dy, src_svg[start:end].rstrip())


def usb_plug(ax, ay, deg, scale):
    """USB-A plug whose cable end is (ax, ay), drawn hanging down and then
    rotated deg about that point."""
    bw, bh = 50, 62          # overmold
    sw, sh = 40, 46          # metal shell
    x, y = ax - bw / 2, ay - 4
    cx, ty = ax, y + 12
    o = ['<g id="usb-plug" transform="rotate(%s %s %s) translate(%s %s) scale(%s) translate(%s %s)">'
         % (deg, f(ax), f(ay), f(ax), f(ay), scale, f(-ax), f(-ay))]
    o.append('<rect x="%s" y="%s" width="18" height="16" rx="5" fill="%s" stroke="%s" stroke-width="3"/>'
             % (f(ax - 9), f(y - 10), SLATE_D, INK))
    o.append('<rect x="%s" y="%s" width="%d" height="%d" rx="10" fill="%s" stroke="%s" stroke-width="3"/>'
             % (f(x), f(y), bw, bh, SLATE_D, INK))
    o.append('<g id="usb-symbol" fill="none" stroke="%s" stroke-width="3.2" stroke-linecap="round" '
             'stroke-linejoin="round">' % GREY)
    o.append('<path d="M%s %sV%s"/>' % (f(cx), f(ty + 34), f(ty + 4)))
    o.append('<path d="M%s %sL%s %sV%s"/>' % (f(cx), f(ty + 27), f(cx - 11), f(ty + 18), f(ty + 12)))
    o.append('<path d="M%s %sL%s %sV%s"/>' % (f(cx), f(ty + 22), f(cx + 11), f(ty + 14), f(ty + 9)))
    o.append("</g>")
    o.append('<path d="M%s %sL%s %sL%s %sZ" fill="%s"/>'
             % (f(cx - 5), f(ty + 6), f(cx), f(ty - 2), f(cx + 5), f(ty + 6), GREY))
    o.append('<circle cx="%s" cy="%s" r="3.4" fill="%s"/>' % (f(cx - 11), f(ty + 11), GREY))
    o.append('<rect x="%s" y="%s" width="6.8" height="6.8" fill="%s"/>' % (f(cx + 7.6), f(ty + 5.6), GREY))
    o.append('<circle cx="%s" cy="%s" r="3.6" fill="%s"/>' % (f(cx), f(ty + 36), GREY))
    sx, sy = ax - sw / 2, y + bh - 3
    o.append('<rect x="%s" y="%s" width="%d" height="%d" rx="3" fill="%s" stroke="%s" stroke-width="3"/>'
             % (f(sx), f(sy), sw, sh, GREY, INK))
    o.append('<rect x="%s" y="%s" width="9" height="7" rx="1" fill="%s"/>' % (f(sx + 7), f(sy + 8), INK))
    o.append('<rect x="%s" y="%s" width="9" height="7" rx="1" fill="%s"/>' % (f(sx + sw - 16), f(sy + 8), INK))
    o.append('<rect x="%s" y="%s" width="%d" height="16" rx="2" fill="%s" stroke="%s" stroke-width="2"/>'
             % (f(sx + 5), f(sy + 22), sw - 10, WHITE, INK))
    o.append("</g>")
    return "\n".join(o)


def cable(path_id, d, color=GREY):
    return ('<g id="%s" fill="none" stroke-linecap="round">'
            '<path d="%s" stroke="%s" stroke-width="10"/><path d="%s" stroke="%s" stroke-width="5"/></g>'
            % (path_id, d, INK, d, color))


def usb_down():
    """USB cable from the board's port (bottom edge) down to a plug that
    hangs below the box: the link to the Klipper host."""
    cx, cy = ESP_AT
    port = rot(cx, cy + ESP_H / 2, cx, cy, ESP_DEG)
    # a loose S: out of the port, swing right, back left into the plug,
    # which hangs a little tilted along the cable
    end = (port[0] - 14, USB_END_Y)
    tilt = 14
    d = "M%s %sC%s %s %s %s %s %s" % (
        f(port[0]), f(port[1]), f(port[0] + 4), f(port[1] + 34),
        f(end[0] + 48), f(end[1] - 52), f(end[0]), f(end[1]))
    return cable("usb-cable", d) + "\n" + usb_plug(end[0], end[1], tilt, 0.6)


def box_link():
    """Cable from the board's right edge into a connector on the box's
    left side: the link to the IFS units."""
    cx, cy = ESP_AT
    start = rot(cx + 34, cy + 22, cx, cy, ESP_DEG)
    end = (BOX_L - 8, LINK_Y)
    d = "M%s %sC%s %s %s %s %s %s" % (f(start[0]), f(start[1]), f(start[0] + 26), f(start[1]),
                                      f(end[0] - 22), f(end[1]), f(end[0]), f(end[1]))
    plug = ('<rect x="%s" y="%s" width="16" height="24" rx="3" fill="%s" stroke="%s" stroke-width="3"/>'
            % (f(BOX_L - 12), f(LINK_Y - 12), SLATE, INK))
    return cable("box-cable", d, BLUE) + "\n" + plug


# ---- output -----------------------------------------------------------------

def unit(src_svg):
    """Board, cables, box and spools (left half of the lockup)."""
    return "\n".join(['<g id="hub-unit">', box_back(), spools(src_svg), box_front(),
                      box_link(), usb_down(), esp32(src_svg), "</g>"])


def lockup(src_svg, lane_color):
    head = src_svg[:src_svg.index('<g id="spool">')]
    word = src_svg[src_svg.index('<g id="wordmark"'):src_svg.index("</svg>")]
    word = word.replace("#f28a1e", BLUE)
    word = re.sub(r'(<path id="word-lane" fill=")[^"]+', r"\g<1>" + lane_color, word)
    head = head.replace("<title>LaneTag</title>", "<title>LaneTag Hub (lanetag-hub)</title>")
    return head + unit(src_svg) + "\n" + word + tag("HUB") + "\n</svg>\n"


def mark(src_svg):
    """The unit alone on a square canvas."""
    size, cx, cy = 444, (0 + BOX_R) / 2, (PANEL_TOP + LIP_BOT + 11) / 2
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="%s %s %s %s" width="512" height="512">\n'
            '<title>LaneTag Hub (lanetag-hub)</title>\n%s\n</svg>\n'
            % (f(cx - size / 2), f(cy - size / 2), size, size, unit(src_svg)))


src = open(os.path.join(SRC, "lanetag-logo.svg"), encoding="utf-8").read()
# LaneTag's own tag and Wi-Fi arcs belong to LaneTag Station Wi-Fi only
src = re.sub(r'<g id="(?:esp32-tag|wifi)"[^>]*>.*?</g>\n?', "", src, flags=re.S)
src = re.sub(r"<title>[^<]*</title>", "<title>LaneTag</title>", src)
for name, lane in (("lanetag-hub-logo.svg", SLATE_D),
                   ("lanetag-hub-logo-dark.svg", DARK_TEXT)):
    open(os.path.join(OUT, name), "w", encoding="utf-8").write(lockup(src, lane))
open(os.path.join(OUT, "lanetag-hub-mark.svg"), "w", encoding="utf-8").write(mark(src))
