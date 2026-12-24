#!/usr/bin/env python3
"""Draws the OptiRemote icon: an O with a gap, and the other computer as a dot in that gap.

Writes windows/Packaging/TailRemote.ico (host, tray, installer, viewer), web/icon.svg and web/icon-180.png.
Usage: py scripts/make-icon.py [preview.png]      (needs Pillow)
"""
import io, math, struct, sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
TOP, BOTTOM = (0x7C, 0x4D, 0xFF), (0x4B, 0x1F, 0xC4)
RING, DOT = (0xFF, 0xFF, 0xFF), (0xFF, 0xC8, 0x3D)
CORNER = 0.225


def shape(size):
    """Centre, ring radius, ring width, dot centre, dot radius and gap, in units of the icon's side."""
    # Little icons get a larger, heavier drawing, so that the gap and the dot still cover whole pixels.
    k = 1.2 if size <= 20 else 1.12 if size <= 32 else 1.0
    cx, cy, r, w = 0.5 - 0.018 * k, 0.5 + 0.018 * k, 0.25 * k, 0.118 * k
    d = (r + 0.012 * k) * math.sqrt(0.5)
    return cx, cy, r, w, cx + d, cy - d, 0.112 * k, 0.052 * k


def draw(size, corner=CORNER):
    n = size * (16 if size <= 64 else 4)
    cx, cy, r, w, dx, dy, dr, gap = (v * n for v in shape(size))
    circle = lambda x, y, q: (x - q, y - q, x + q, y + q)

    ramp = Image.linear_gradient('L').resize((n, n))
    tile = Image.composite(Image.new('RGB', (n, n), BOTTOM), Image.new('RGB', (n, n), TOP), ramp)
    ring = Image.new('L', (n, n), 0)
    pen = ImageDraw.Draw(ring)
    pen.ellipse(circle(cx, cy, r + w / 2), fill=255)
    pen.ellipse(circle(cx, cy, r - w / 2), fill=0)
    pen.ellipse(circle(dx, dy, dr + gap), fill=0)
    tile.paste(RING, mask=ring)
    ImageDraw.Draw(tile).ellipse(circle(dx, dy, dr), fill=DOT)
    alpha = Image.new('L', (n, n), 255)
    if corner:
        alpha.paste(0, (0, 0, n, n))
        ImageDraw.Draw(alpha).rounded_rectangle((0, 0, n - 1, n - 1), corner * n, fill=255)
    # The colour goes on under the rounded corners, so shrinking it cannot leave a dark edge there.
    small = tile.resize((size, size), Image.BOX)
    small.putalpha(alpha.resize((size, size), Image.BOX))
    return small


def png(image):
    out = io.BytesIO()
    image.save(out, 'PNG', optimize=True)
    return out.getvalue()


def bmp(image):
    """A 32-bit icon bitmap: header with doubled height, rows from the bottom, then the 1-bit mask."""
    n = image.width
    rows = image.tobytes('raw', 'BGRA', 0, -1)
    stride = (n + 31) // 32 * 4
    mask = bytearray()
    for y in range(n - 1, -1, -1):
        line = bytearray(stride)
        for x in range(n):
            if image.getpixel((x, y))[3] == 0:
                line[x // 8] |= 0x80 >> (x % 8)
        mask += line
    return struct.pack('<IiiHHIIiiII', 40, n, n * 2, 1, 32, 0, len(rows) + len(mask), 0, 0, 0, 0) + rows + mask


def ico(sizes):
    images = [(n, png(draw(n)) if n >= 256 else bmp(draw(n))) for n in sizes]
    at = 6 + 16 * len(images)
    head = struct.pack('<HHH', 0, 1, len(images))
    for n, data in images:
        head += struct.pack('<BBBBHHII', n % 256, n % 256, 0, 0, 1, 32, len(data), at)
        at += len(data)
    return head + b''.join(data for _, data in images)


def svg():
    cx, cy, r, w, dx, dy, dr, gap = (round(v * 512, 1) for v in shape(256))
    color = lambda c: '#%02x%02x%02x' % c
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 512 512">
  <defs>
    <linearGradient id="g" x1="0" y1="0" x2="0" y2="1">
      <stop offset="0" stop-color="{color(TOP)}"/>
      <stop offset="1" stop-color="{color(BOTTOM)}"/>
    </linearGradient>
    <mask id="m">
      <rect width="512" height="512" fill="#fff"/>
      <circle cx="{dx}" cy="{dy}" r="{round(dr + gap, 1)}" fill="#000"/>
    </mask>
  </defs>
  <rect width="512" height="512" rx="{round(CORNER * 512)}" fill="url(#g)"/>
  <circle cx="{cx}" cy="{cy}" r="{r}" fill="none" stroke="{color(RING)}" stroke-width="{w}" mask="url(#m)"/>
  <circle cx="{dx}" cy="{dy}" r="{dr}" fill="{color(DOT)}"/>
</svg>
'''


def preview(path):
    sizes = (16, 32, 256)
    zoom = 8
    width = 32 + 16 * zoom + 24 + sum(sizes) + 24 * 2 + 32
    sheet = Image.new('RGB', (width, 2 * 320), (0xF3, 0xF3, 0xF3))
    ImageDraw.Draw(sheet).rectangle((0, 320, width, 640), fill=(0x20, 0x20, 0x20))
    font = ImageFont.load_default(12)
    for row, ink in ((0, (60, 60, 60)), (320, (210, 210, 210))):
        x, base = 32, row + 288
        for n in (*sizes, -16):
            image = draw(abs(n))
            if n < 0:
                image = image.resize((16 * zoom, 16 * zoom), Image.NEAREST)
            sheet.paste(image, (x, base - image.height), image)
            ImageDraw.Draw(sheet).text((x, base + 6), f'{n}px' if n > 0 else f'16px x{zoom}', fill=ink, font=font)
            x += image.width + 24
    sheet.save(path)


if __name__ == '__main__':
    (ROOT / 'windows/Packaging/TailRemote.ico').write_bytes(ico((16, 20, 24, 32, 48, 256)))
    (ROOT / 'web/icon.svg').write_text(svg(), encoding='utf-8', newline='\n')
    # iOS rounds the corners itself and shows transparent ones as black.
    (ROOT / 'web/icon-180.png').write_bytes(png(draw(180, corner=0).convert('RGB')))
    if len(sys.argv) > 1:
        preview(sys.argv[1])
