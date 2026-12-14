#!/usr/bin/env python3
"""Create a read-only macOS DMG with exact Retina banner and Finder icon layout.

Usage: make_dmg.py <App.app> <banner.tiff> <out.dmg> <volume_name>

Layout specification:
- Source banner: 1308x844 px (2x), visible content area: 654x422 pt
- Finder window: 654x444 pt including 22 pt title bar (compensates title bar without shift/crop)
- Icons: 140 pt, labels: 12 pt below icons
- Fixed icon positions (1x content area coordinates):
    App center: (197, 195)
    /Applications symlink center: (473, 195)
- Chrome hidden: no sidebar, toolbar, tab bar, path bar, or status bar
"""
import sys
from pathlib import Path
import dmgbuild


def main() -> None:
    if len(sys.argv) != 5:
        raise SystemExit('Usage: make_dmg.py <App.app> <banner.tiff> <out.dmg> <volume_name>')
    app, banner, out, volume = sys.argv[1:5]
    app_name = Path(app).name
    settings = {
        'format': 'ULMO',
        'filesystem': 'HFS+',
        'files': [app],
        'symlinks': {'Applications': '/Applications'},
        'background': banner,
        'show_status_bar': False,
        'show_tab_view': False,
        'show_toolbar': False,
        'show_pathbar': False,
        'show_sidebar': False,
        'sidebar_width': 0,
        'window_rect': ((120, 120), (654, 444)),
        'default_view': 'icon-view',
        'arrange_by': None,
        'icon_size': 140,
        'text_size': 12,
        'icon_locations': {
            app_name: (197, 195),
            'Applications': (473, 195),
        },
    }
    dmgbuild.build_dmg(out, volume, settings=settings)


if __name__ == '__main__':
    main()
