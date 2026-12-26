"""Nativ3DS' own icon: two screens on white, the upper one red and the lower one grey.
python make_logo.py <out.ico> [<out.png>]"""
import sys

from PIL import Image, ImageDraw

S = 1024
logo = Image.new('RGBA', (S, S))
d = ImageDraw.Draw(logo)
d.rounded_rectangle((16, 16, 1008, 1008), 224, fill=(244, 244, 246, 255))
for y, colour in ((156, (230, 0, 38, 255)), (528, (120, 122, 130, 255))):
    d.rounded_rectangle((292, y, 732, y + 340), 88, fill=colour)
    d.rounded_rectangle((364, y + 72, 660, y + 268), 26, fill=(244, 244, 246, 255))
sizes = (256, 128, 64, 48, 32, 24, 16)
pictures = [logo.resize((n, n), Image.LANCZOS) for n in sizes]
pictures[0].save(sys.argv[1], sizes=[(n, n) for n in sizes], append_images=pictures[1:])
if len(sys.argv) > 2:
    logo.resize((512, 512), Image.LANCZOS).save(sys.argv[2])
