#!/usr/bin/env python3
"""Draws icon.png (256 x 256): a fruit with a chat mascot's face (a wink at Discord's, not its logo: a round-eyed
orange with a stem, a leaf and a grin, as wide as a gamepad). Run it to redo the icon."""
import os
from PIL import Image, ImageDraw, ImageFilter, ImageChops
S = 4; N = 256 * S
BLURPLE, DEEP, WHITE, LEAF = (96, 104, 246), (70, 74, 206), (255, 255, 255, 255), (96, 224, 138, 255)
def p(*v): return [x * S for x in v]
bg = Image.new('RGBA', (N, N)); bd = ImageDraw.Draw(bg)
for y in range(N):
    t = y / (N - 1); bd.line([(0, y), (N, y)], fill=tuple(int(a + (b - a) * t) for a, b in zip(BLURPLE, DEEP)) + (255,))
tile = Image.new('L', (N, N), 0); ImageDraw.Draw(tile).rounded_rectangle([0, 0, N - 1, N - 1], radius=56 * S, fill=255)
im = Image.new('RGBA', (N, N), (0, 0, 0, 0)); im.paste(bg, (0, 0), tile)
# the fruit: an orange gone wide like a gamepad (ellipses run together: blurred, then cut at half)
b = Image.new('L', (N, N), 0); d = ImageDraw.Draw(b)
d.rounded_rectangle(p(44, 88, 212, 190), 50 * S, fill=255)
for box in ((30, 124, 96, 216), (160, 124, 226, 216)): d.ellipse(p(*box), fill=255)         # a pad's grips
b = b.filter(ImageFilter.GaussianBlur(8 * S)).point(lambda v: 255 if v > 128 else 0)
im.paste(Image.new('RGBA', (N, N), WHITE), (0, 0), b)
d = ImageDraw.Draw(im); ink = DEEP + (255,)
# the face: eyes, a grin
for x in (94, 162): d.ellipse(p(x - 16, 120, x + 16, 158), fill=ink)
for x in (89, 157): d.ellipse(p(x - 2, 126, x + 8, 137), fill=WHITE)
d.chord(p(106, 140, 150, 184), 10, 170, fill=ink)
# stem and leaf
d.line(p(126, 96, 130, 60), fill=WHITE, width=11 * S); d.ellipse(p(124.5, 54.5, 135.5, 65.5), fill=WHITE)
a = Image.new('L', (N, N), 0); ImageDraw.Draw(a).ellipse(p(134, 22, 210, 98), fill=255)
c = Image.new('L', (N, N), 0); ImageDraw.Draw(c).ellipse(p(134, -18, 210, 58), fill=255)
leaf = ImageChops.multiply(a, c).rotate(14, center=(172 * S, 40 * S), resample=Image.BICUBIC)
im.paste(Image.new('RGBA', (N, N), LEAF), (-6 * S, 12 * S), leaf)
im.resize((256, 256), Image.LANCZOS).save(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'icon.png'))
