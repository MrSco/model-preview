"""Generates the app icon and installer images: a shaded cube.

    python tools/make-brand.py

Writes installer/brand/: ModelPreview.ico, icon-512.png, wizard-large-*.bmp, wizard-small-*.bmp. Needs Pillow.
"""
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "installer" / "brand"
INK = (16, 16, 18)
CREAM = (243, 239, 230)
FACES = ((126, 214, 200), (31, 138, 128), (18, 84, 80))  # top, left, right


def cube(size):
    """A cube seen from above one corner, on a transparent square."""
    ss = 4
    c = r = size * ss / 2
    img = Image.new("RGBA", (size * ss, size * ss), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    p = [(c + r * math.sin(math.radians(60 * k)), c - r * math.cos(math.radians(60 * k))) for k in range(6)]
    for colour, quad in zip(FACES, ((p[0], p[1], (c, c), p[5]), (p[5], (c, c), p[3], p[4]), (p[1], p[2], p[3], (c, c)))):
        d.polygon(quad, fill=colour + (255,))
    return img.resize((size, size), Image.LANCZOS)


def tile(size):
    """Rounded black tile with the cube: the app icon."""
    ss = 4
    big = size * ss
    img = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    ImageDraw.Draw(img).rounded_rectangle([0, 0, big - 1, big - 1], radius=big * 0.22, fill=INK + (255,))
    inner = int(big * 0.7)
    m = cube(inner)
    img.paste(m, ((big - inner) // 2, (big - inner) // 2), m)
    return img.resize((size, size), Image.LANCZOS)


def font(size, bold=False):
    name = "segoeuib.ttf" if bold else "segoeui.ttf"
    return ImageFont.truetype(str(Path("C:/Windows/Fonts") / name), size)


def wizard_large(w, h):
    """Left panel of the welcome and finish pages: cream, cube, name."""
    img = Image.new("RGB", (w, h), CREAM)
    s = w / 164
    m = int(84 * s)
    mark = cube(m)
    img.paste(mark, ((w - m) // 2, int(h * 0.30)), mark)
    d = ImageDraw.Draw(img)
    for text, f, y in (("Model Preview", font(int(17 * s), True), 0.62),
                       ("STL · 3MF · STEP", font(int(11 * s)), 0.70),
                       ("MrSco's fork", font(int(10 * s)), 0.90)):
        tw = d.textlength(text, font=f)
        d.text(((w - tw) / 2, h * y), text, font=f, fill=INK)
    return img


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    sizes = [16, 20, 24, 32, 40, 48, 64, 256]
    icons = [tile(s) for s in sizes]
    icons[-1].save(OUT / "ModelPreview.ico", sizes=[(s, s) for s in sizes], append_images=icons[:-1])
    tile(512).save(OUT / "icon-512.png")
    # Inno Setup picks the best match for the display scale from these lists.
    for i, (w, h) in enumerate([(164, 314), (205, 393), (246, 471), (328, 628)]):
        wizard_large(w, h).save(OUT / f"wizard-large-{i}.bmp")
    for i, s in enumerate([55, 69, 83, 110]):
        bg = Image.new("RGB", (s, s), (255, 255, 255))
        t = tile(s)
        bg.paste(t, (0, 0), t)
        bg.save(OUT / f"wizard-small-{i}.bmp")
    print("wrote", OUT)


if __name__ == "__main__":
    main()
