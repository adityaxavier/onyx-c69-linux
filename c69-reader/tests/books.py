"""Writes a small EPUB and PDF to test with."""
import io, math, sys, zipfile
from PIL import Image, ImageDraw

P = ("Alice was beginning to get very tired of sitting by her sister on the bank, and of having "
     "nothing to do: once or twice she had peeped into the book her sister was reading, but it had "
     "no pictures or conversations in it, “and what is the use of a book,” thought Alice "
     "“without pictures or conversations?”")


def gradient():
    im = Image.new("L", (500, 300))
    im.putdata([int(x / 500 * 255) for _ in range(300) for x in range(500)])
    ImageDraw.Draw(im).ellipse((150, 50, 350, 250), fill=90)
    return im


def main(out):
    b = io.BytesIO()
    gradient().save(b, "PNG")
    with zipfile.ZipFile(out + "/Alice.epub", "w") as z:
        z.writestr("mimetype", "application/epub+zip")
        z.writestr("META-INF/container.xml", '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        z.writestr("c.opf", '<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="i"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Alice’s Adventures in Wonderland</dc:title><dc:creator>Lewis Carroll</dc:creator><dc:identifier id="i">t</dc:identifier><dc:language>en</dc:language></metadata><manifest><item id="a" href="a.html" media-type="application/xhtml+xml"/><item id="g" href="g.png" media-type="image/png"/></manifest><spine><itemref idref="a"/></spine></package>')
        body = "".join(f"<h2>Chapter {c}</h2>" + ('<p><img src="g.png" alt=""/></p>' if c == 2 else "") + f"<p>{P}</p>" * 9 for c in range(1, 7))
        z.writestr("a.html", f'<html xmlns="http://www.w3.org/1999/xhtml"><head><title>a</title></head><body>{body}</body></html>')
        z.writestr("g.png", b.getvalue())
    pages = []
    for n in range(1, 4):
        im = Image.new("L", (900, 1200), 255)
        d = ImageDraw.Draw(im)
        d.text((80, 80), f"PDF page {n}", fill=0, font_size=60)
        im.paste(gradient(), (200, 400))
        pages.append(im)
    pages[0].save(out + "/Sample.pdf", save_all=True, append_images=pages[1:])


def scene(n=0):
    """A landscape with soft shades, as a photo would have."""
    w, h = 600, 800
    im = Image.new("L", (w, h))
    d = ImageDraw.Draw(im)
    for y in range(h):
        d.line((0, y, w, y), fill=min(250, 110 + y // 4))
    d.ellipse((380 - 90 * n, 90, 500 - 90 * n, 210), fill=250)
    for k, shade in enumerate((150, 100, 40)):
        base = 420 + 110 * k
        d.polygon([(0, h), (0, base)] + [(x, base + 60 * math.sin(x / (70 + 20 * k) + k + n)) for x in range(0, w + 1, 10)] + [(w, h)], fill=shade)
    return im


def pictures(out):
    for ext in ("png", "jpg", "gif", "webp", "tiff"):
        scene().convert("RGB" if ext != "gif" else "L").save(f"{out}/photo.{ext}")
    with zipfile.ZipFile(out + "/comic.cbz", "w") as z:
        for n in range(3):
            b = io.BytesIO()
            scene(n).save(b, "JPEG")
            z.writestr(f"{n}.jpg", b.getvalue())


(pictures if len(sys.argv) > 2 else main)(sys.argv[1])
