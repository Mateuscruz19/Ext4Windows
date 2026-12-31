"""Build assets/ext4windows.ico from the SVG artwork.

Large sizes use the full logo. Small ones use logo-icone-pequeno.svg: the same
pose and wave with bigger, simpler details. Both get a white outline so the
navy stays visible on a dark taskbar.

Needs Pillow and Microsoft Edge (used to draw the SVG):  python scripts/make_icon.py
"""
import os
import subprocess
import tempfile
from pathlib import Path

from PIL import Image

ASSETS = Path(__file__).resolve().parent.parent / "assets"
EDGE = Path(os.environ["ProgramFiles(x86)"]) / "Microsoft/Edge/Application/msedge.exe"
CANVAS = 1024

# file, area of the drawing to use (x, y, side), outline width, icon sizes
VERSIONS = [
    ("logo-icone-pequeno.svg", (215, 85, 594), 15.0, [16, 20, 24, 32]),
    ("logo-sem-fundo.svg", (211, 81, 604), 9.0, [48, 64, 128, 256]),
]


def draw(svg_name, area, outline, folder):
    """Return the artwork as a CANVAS x CANVAS image with a white outline."""
    svg = (ASSETS / svg_name).read_text(encoding="utf-8")
    inner = svg[svg.index(">", svg.index("<svg")) + 1:svg.rindex("</svg>")]
    x, y, side = area
    # Blur the silhouette, then push its alpha up: that grows it evenly.
    page = f"""<!doctype html><style>*{{margin:0}}body{{overflow:hidden}}svg{{display:block}}</style>
    <svg width="{CANVAS}" height="{CANVAS}" viewBox="{x} {y} {side} {side}">
      <filter id="o" x="-10%" y="-10%" width="120%" height="120%" color-interpolation-filters="sRGB">
        <feGaussianBlur in="SourceAlpha" stdDeviation="{outline}"/>
        <feColorMatrix values="0 0 0 0 1  0 0 0 0 1  0 0 0 0 1  0 0 0 40 -4"/>
        <feMerge><feMergeNode/><feMergeNode in="SourceGraphic"/></feMerge>
      </filter>
      <g filter="url(#o)">{inner}</g>
    </svg>"""
    html, png = Path(folder, "icon.html"), Path(folder, svg_name + ".png")
    html.write_text(page, encoding="utf-8")
    subprocess.run([str(EDGE), "--headless", "--disable-gpu", "--default-background-color=00000000",
                    f"--user-data-dir={folder}/profile", f"--window-size={CANVAS},{CANVAS}",
                    f"--screenshot={png}", html.as_uri()], check=True, capture_output=True, timeout=60)
    with Image.open(png) as image:
        return image.convert("RGBA")


def main():
    frames = []
    # Edge may still hold its profile for a moment, hence ignore_cleanup_errors
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as folder:
        for svg_name, area, outline, sizes in VERSIONS:
            art = draw(svg_name, area, outline, folder)
            frames += [art.resize((s, s), Image.LANCZOS) for s in sizes]
    target = ASSETS / "ext4windows.ico"
    frames[-1].save(target, sizes=[f.size for f in frames], append_images=frames[:-1])
    print(target, [f.width for f in frames])


if __name__ == "__main__":
    main()
