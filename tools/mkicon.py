#!/usr/bin/env python3
"""Draws icon.png (256 x 256): a speech bubble with a fruit's stem and leaf. Run it to redo the icon."""
from PIL import Image, ImageDraw
S = 4; N = 256 * S
im = Image.new('RGBA', (N, N), (0, 0, 0, 0)); d = ImageDraw.Draw(im)
# background: a rounded square, indigo to violet top to bottom
bg = Image.new('RGBA', (N, N)); bd = ImageDraw.Draw(bg)
for y in range(N):
    t = y / (N - 1); bd.line([(0, y), (N, y)], fill=(int(72 + 40 * t), int(84 - 20 * t), int(214 - 30 * t), 255))
mask = Image.new('L', (N, N), 0); ImageDraw.Draw(mask).rounded_rectangle([0, 0, N - 1, N - 1], radius=56 * S, fill=255)
im.paste(bg, (0, 0), mask)
# the bubble (a round fruit with a tail), white
cx, cy, r = 128 * S, 138 * S, 74 * S
d.ellipse([cx - r, cy - r * 0.86, cx + r, cy + r * 0.86], fill=(255, 255, 255, 255))
d.polygon([(cx - 46 * S, cy + 44 * S), (cx - 70 * S, cy + 92 * S), (cx - 6 * S, cy + 60 * S)], fill=(255, 255, 255, 255))
# stem and leaf
d.line([(cx, cy - r * 0.86 + 6 * S), (cx + 6 * S, cy - r * 0.86 - 22 * S)], fill=(255, 255, 255, 255), width=9 * S)
leaf = Image.new('RGBA', (N, N), (0, 0, 0, 0)); ld = ImageDraw.Draw(leaf)
ld.ellipse([cx + 4 * S, cy - r * 0.86 - 44 * S, cx + 64 * S, cy - r * 0.86 - 12 * S], fill=(110, 231, 150, 255))
im.alpha_composite(leaf.rotate(18, center=(cx + 6 * S, cy - r * 0.86 - 22 * S), resample=Image.BICUBIC))
# three dots: someone is typing
for k in (-1, 0, 1): d.ellipse([cx + k * 36 * S - 11 * S, cy - 11 * S, cx + k * 36 * S + 11 * S, cy + 11 * S], fill=(88, 80, 200, 255))
im.resize((256, 256), Image.LANCZOS).save(__file__.replace('tools/mkicon.py', 'icon.png').replace('tools\\mkicon.py', 'icon.png'))
