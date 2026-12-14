#!/usr/bin/env python3
"""Build a Retina multi-resolution TIFF DMG background from dmg-background.png.

Source artwork: 1308x844 px (2x), visible Finder content area: 654x422 pt.
Preserves artwork without cropping, shifting, or overlays.
Uses macOS built-in sips and tiffutil -cathidpicheck with @2x naming so Finder
gets exact 72 DPI (654x422) and 144 DPI (1308x844) representations.

Usage: make_banner.py <source.png> <out_base>
Writes <out_base>.tiff.
"""
import argparse
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

WIDTH_PT = 654
HEIGHT_PT = 422
WIDTH_2X = WIDTH_PT * 2
HEIGHT_2X = HEIGHT_PT * 2


def image_dimensions(path: Path) -> tuple[int, int]:
    out = subprocess.run(
        ['sips', '-g', 'pixelWidth', '-g', 'pixelHeight', str(path)],
        capture_output=True,
        text=True,
        check=True,
    ).stdout
    w = int(re.search(r'pixelWidth:\s*(\d+)', out).group(1))
    h = int(re.search(r'pixelHeight:\s*(\d+)', out).group(1))
    return w, h


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('source', type=Path, help='Path to 1308x844 2x PNG artwork')
    parser.add_argument('out_base', type=Path, help='Output path without extension (writes <out_base>.tiff)')
    args = parser.parse_args()

    w, h = image_dimensions(args.source)
    if (w, h) != (WIDTH_2X, HEIGHT_2X):
        raise SystemExit(
            f'{args.source}: expected {WIDTH_2X}x{HEIGHT_2X} px (2x for {WIDTH_PT}x{HEIGHT_PT} pt), got {w}x{h}'
        )

    out_tiff = Path(str(args.out_base) + '.tiff')
    out_tiff.parent.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(prefix='libfurry-banner-') as tmp:
        tmp_dir = Path(tmp)
        one_x = tmp_dir / 'banner.png'
        two_x = tmp_dir / 'banner@2x.png'

        # Preserve exact 2x artwork; @2x suffix tells tiffutil -cathidpicheck to stamp 144 DPI.
        shutil.copyfile(args.source, two_x)

        # Downsample cleanly to 1x (654x422 px @ 72 DPI).
        subprocess.run(
            ['sips', '-z', str(HEIGHT_PT), str(WIDTH_PT), str(args.source), '--out', str(one_x)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        subprocess.run(
            ['tiffutil', '-cathidpicheck', str(one_x), str(two_x), '-out', str(out_tiff)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

    info = subprocess.run(['tiffutil', '-info', str(out_tiff)], capture_output=True, text=True, check=True).stdout
    if 'Resolution: 72, 72' not in info or 'Resolution: 144, 144' not in info:
        raise SystemExit(f'{out_tiff}: missing 72/144 DPI Retina directories\n{info}')
    print(f'Built Retina DMG banner: {out_tiff} ({WIDTH_PT}x{HEIGHT_PT} pt @ 1x/2x)')


if __name__ == '__main__':
    main()
