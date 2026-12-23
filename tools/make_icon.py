"""Turns a picture of a cube on a white background into assets/brender.ico: python tools/make_icon.py picture.png"""
import os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

image = Image.open(sys.argv[1]).convert("RGB")
w, h = image.size
cube = np.asarray(image).max(2) < 215

# The outline of a cube has six straight edges. Each is fitted to where the background ends, without the specks that
# compression leaves around it.
rows, columns = np.arange(h), np.arange(w)
first = lambda mask, axis: np.argmax(mask, axis)
last = lambda mask, axis: mask.shape[axis] - 1 - np.argmax(np.flip(mask, axis), axis)


def fit(t, v, begin, end):
    t, v = t[int(begin):int(end)].astype(float), v[int(begin):int(end)].astype(float)
    for _ in range(8):
        a, b = np.polyfit(t, v, 1)
        off = np.abs(v - a * t - b)
        keep = off <= max(np.median(off) * 2.5, 0.5)
        t, v = t[keep], v[keep]
    return a, b


INSET = 1.2  # Pixels of the blurry border that are cut off.
left, right = fit(rows, first(cube, 1), h * .25, h * .68), fit(rows, last(cube, 1), h * .25, h * .68)
sides = [(1, -left[0], left[1] + INSET), (1, -right[0], right[1] + 1 - INSET)]             # x + b y = c
slopes = [fit(columns, first(cube, 0), w * .06, w * .46), fit(columns, first(cube, 0), w * .58, w * .94),
          fit(columns, last(cube, 0), w * .58, w * .92), fit(columns, last(cube, 0), w * .10, w * .42)]
edges = [(-a, 1, b + s) for (a, b), s in zip(slopes, (INSET, INSET, 1 - INSET, 1 - INSET))]  # a x + y = c
cross = lambda p, q: tuple(np.linalg.solve([p[:2], q[:2]], [p[2], q[2]]))
corners = [cross(edges[0], edges[1]), cross(edges[1], sides[1]), cross(sides[1], edges[2]), cross(edges[2], edges[3]), cross(edges[3], sides[0]), cross(sides[0], edges[0])]

S = 8
mask = Image.new("L", (w * S, h * S))
ImageDraw.Draw(mask).polygon([(x * S, y * S) for x, y in corners], fill=255)
image.putalpha(mask.resize((w, h), Image.BOX))
image = image.crop(image.getchannel("A").getbbox())
side = max(image.size)
icon = Image.new("RGBA", (side, side))
icon.paste(image, ((side - image.width) // 2, (side - image.height) // 2))


def scaled(size):
    # Colors are weighted by the opacity, so that nothing of the background comes back. Small sizes are sharpened.
    r = icon.convert("RGBa").resize((size, size), Image.LANCZOS).convert("RGBA")
    if size <= 64:
        alpha = r.getchannel("A")
        r = r.convert("RGB").filter(ImageFilter.UnsharpMask(0.8, 70, 0))
        r.putalpha(alpha)
    return r


out = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "assets")
sizes = [256, 128, 64, 48, 40, 32, 24, 20, 16]
frames = [scaled(s) for s in sizes]
frames[0].save(os.path.join(out, "brender.ico"), sizes=[(s, s) for s in sizes], append_images=frames[1:])
frames[0].save(os.path.join(out, "brender.png"))
print("corners", [(round(float(x), 1), round(float(y), 1)) for x, y in corners])
