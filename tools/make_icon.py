"""Turns a picture on a white background into assets/brender.ico: python tools/make_icon.py picture.png"""
import sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter

image = Image.open(sys.argv[1]).convert("RGB")
w, h = image.size
# The background is what can be reached from the corners, and the gap inside the handle.
marked = image.copy()
for seed in ((0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1), (int(w * .652), int(h * .30))):
    ImageDraw.floodfill(marked, seed, (255, 0, 255), thresh=30)
background = Image.new("RGB", image.size, (255, 0, 255))
alpha = ImageChops.difference(marked, background).convert("L").point(lambda v: 255 if v else 0)
alpha = alpha.filter(ImageFilter.MinFilter(3)).filter(ImageFilter.GaussianBlur(.7))
image.putalpha(alpha)
image = image.crop(alpha.getbbox())
side = int(max(image.size) * 1.03)
icon = Image.new("RGBA", (side, side))
icon.paste(image, ((side - image.width) // 2, (side - image.height) // 2))
sizes = [256, 128, 64, 48, 40, 32, 24, 20, 16]
frames = [icon.resize((s, s), Image.LANCZOS) for s in sizes]
frames[0].save("assets/brender.ico", sizes=[(s, s) for s in sizes], append_images=frames[1:])
frames[0].save("assets/brender.png")
