"""Build src/platform/win32/icon.ico from src/platform/win32/icon.svg.

The .ico is committed, so this only needs to run when the SVG changes:

    python tools/make_icon.py

Needs PyMuPDF (renders the SVG) and Pillow (writes the .ico); neither is a dependency of the port.
Each icon size is rendered from the SVG at 1024 px and scaled down, so small sizes stay smooth.
"""

import io
import pathlib
import sys

import fitz  # PyMuPDF
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parent.parent
SVG = ROOT / "src" / "platform" / "win32" / "icon.svg"
ICO = ROOT / "src" / "platform" / "win32" / "icon.ico"
SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
RENDER = 1024


def render(svg: pathlib.Path, size: int) -> Image.Image:
    doc = fitz.open(stream=svg.read_bytes(), filetype="svg")
    page = doc[0]
    zoom = size / max(page.rect.width, page.rect.height)
    pix = page.get_pixmap(matrix=fitz.Matrix(zoom, zoom), alpha=True)
    img = Image.open(io.BytesIO(pix.tobytes("png"))).convert("RGBA")
    # Centre on a square canvas in case the viewBox is not exactly square.
    canvas = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    canvas.paste(img, ((size - img.width) // 2, (size - img.height) // 2))
    return canvas


def main() -> int:
    big = render(SVG, RENDER)
    images = [big.resize((s, s), Image.LANCZOS) for s in SIZES]
    largest = images[-1]
    largest.save(ICO, format="ICO", sizes=[(s, s) for s in SIZES], append_images=images[:-1])
    print(f"wrote {ICO.relative_to(ROOT)} ({ICO.stat().st_size} bytes, sizes {SIZES})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
