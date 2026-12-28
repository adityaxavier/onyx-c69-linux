"""library.py DIR: fills DIR/books and DIR/sd with a varied test library."""
import io, os, random, subprocess, sys, zipfile
from PIL import Image, ImageDraw, ImageFilter

BOOKS = [("Moby-Dick", "Herman Melville", "sea"), ("Pride and Prejudice", "Jane Austen", "half"),
         ("Frankenstein; or, The Modern Prometheus", "Mary Shelley", None), ("The Time Machine", "H. G. Wells", "rings"),
         ("Dracula", "Bram Stoker", "moon"), ("A Study in Scarlet", "Arthur Conan Doyle", None),
         ("War and Peace", "Leo Tolstoy", "bars"), ("गोदान", "प्रेमचंद", None), ("吾輩は猫である", "夏目漱石", None),
         ("The Strange Case of Dr Jekyll and Mr Hyde, with Other Fables and a Rather Long Subtitle",
          "Robert Louis Stevenson", None)]


def art(kind, title, w=600, h=900):
    im = Image.new("RGB", (w, h), dict(sea="#c9d8dc", half="#e8d9b5", rings="#d8b48a", moon="#331a22", bars="#7a2a24")[kind])
    d = ImageDraw.Draw(im)
    if kind == "sea":
        for i in range(9):
            d.rectangle((0, 430 + i * 55, w, h), fill=(150 - i * 14, 175 - i * 14, 190 - i * 12))
        d.polygon([(300, 470), (200, 260), (290, 320), (310, 320), (400, 260)], fill="#14252c")
    elif kind == "half":
        d.pieslice((100, 160, 500, 560), 90, 270, fill="#7d4a3a")
        d.pieslice((100, 160, 500, 560), 270, 90, fill="#a8b596")
    elif kind == "rings":
        for i in range(8):
            r = 240 - i * 30
            d.ellipse((300 - r, 330 - r, 300 + r, 330 + r), fill=("#5b3a22" if i % 2 else "#efe0c2"))
    elif kind == "moon":
        d.ellipse((150, 120, 450, 420), fill="#f2e6cf")
        d.polygon([(0, 900), (0, 640), (130, 560), (220, 650), (360, 480), (470, 620), (600, 560), (600, 900)], fill="#0d0508")
    else:
        for i in range(9):
            d.rectangle((50 + i * 58, 520 - abs(4 - i) * -40 - 260, 80 + i * 58, 620), fill="#e8c37a")
    d.text((40, 690), title.replace(" and", "\nand"), font_size=64, fill="#ffffff" if kind in ("moon", "bars", "sea") else "#111111")
    return im


def epub(path, title, author, cover):
    man = meta = ""
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip")
        z.writestr("META-INF/container.xml", '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        if cover:
            b = io.BytesIO()
            art(cover, title).save(b, "JPEG")
            z.writestr("cover.jpg", b.getvalue())
            man, meta = '<item id="cov" href="cover.jpg" media-type="image/jpeg"/>', '<meta name="cover" content="cov"/>'
        z.writestr("c.opf", f'<package xmlns="http://www.idpf.org/2007/opf" version="2.0" unique-identifier="i"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>{title}</dc:title><dc:creator>{author}</dc:creator><dc:identifier id="i">t</dc:identifier>{meta}</metadata><manifest><item id="a" href="a.html" media-type="application/xhtml+xml"/>{man}</manifest><spine><itemref idref="a"/></spine></package>')
        z.writestr("a.html", '<html xmlns="http://www.w3.org/1999/xhtml"><body>' + "<p>Words to turn pages with. </p>" * 400 + "</body></html>")


def main(out):
    here = os.path.dirname(os.path.abspath(__file__))
    os.makedirs(out + "/books")
    os.makedirs(out + "/sd/DCIM")
    for mode, d in ((), out + "/books"), (("pictures",), out + "/sd/DCIM"):
        subprocess.check_call([sys.executable, here + "/books.py", d, *mode])
    os.rename(out + "/sd/DCIM/comic.cbz", out + "/books/Little Nemo.cbz")
    for i, (t, a, c) in enumerate(BOOKS):
        epub(f"{out}/books/{i:02}.epub", t, a, c)
    rnd = random.Random(1)
    for name in "Old notes.epub", "Receipts.pdf":  # not really: must not upset anything
        open(f"{out}/books/{name}", "wb").write(rnd.randbytes(5000))


if __name__ == "__main__":
    main(sys.argv[1])
