#!/usr/bin/env python3
"""Download, verify and unpack checksum-pinned build inputs from deps.lock.json.

Usage:
  fetch_deps.py --dest DIR [--cache DIR] GROUP [GROUP ...]
  fetch_deps.py --list
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

LOCK = Path(__file__).with_name('deps.lock.json')


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def download(entry: dict, cache: Path) -> Path:
    target = cache / entry['sha256'] / entry['url'].rsplit('/', 1)[-1].replace('%2B', '+')
    if target.is_file() and target.stat().st_size == entry['size'] and sha256(target) == entry['sha256']:
        return target
    target.parent.mkdir(parents=True, exist_ok=True)
    partial = target.with_name(target.name + '.part')
    for attempt in range(4):
        try:
            req = urllib.request.Request(entry['url'], headers={'User-Agent': 'libfurry-build'})
            with urllib.request.urlopen(req, timeout=90) as resp, open(partial, 'wb') as out:
                shutil.copyfileobj(resp, out, 1 << 20)
            break
        except OSError as err:
            if attempt == 3:
                raise RuntimeError(f"{entry['name']}: download failed: {err}") from None
            time.sleep(5 * (attempt + 1))
    size, digest = partial.stat().st_size, sha256(partial)
    if size != entry['size'] or digest != entry['sha256']:
        partial.unlink(missing_ok=True)
        raise RuntimeError(
            f"{entry['name']}: got {size} bytes, sha256 {digest}; expected {entry['size']}, {entry['sha256']}"
        )
    os.replace(partial, target)
    return target


def install(entry: dict, archive: Path, dest: Path) -> None:
    kind, into = entry['install'], dest / entry['into']
    if kind == 'file':
        into.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(archive, into)
        into.chmod(0o755)
    elif kind == 'tree':
        into.mkdir(parents=True, exist_ok=True)
        tar = shutil.which('bsdtar') or ('/usr/bin/tar' if sys.platform == 'darwin' else None)
        if not tar:
            if archive.suffix == '.7z':
                raise RuntimeError('bsdtar (libarchive-tools) is required for .7z archives')
            tar = shutil.which('tar')
        strip = ['--strip-components', str(entry['strip'])] if entry.get('strip') else []
        subprocess.run([tar, '-x', *strip, '-f', str(archive), '-C', str(into)], check=True)
    else:
        raise RuntimeError(f"{entry['name']}: unknown install kind {kind}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--dest', type=Path)
    parser.add_argument('--cache', type=Path)
    parser.add_argument('--list', action='store_true')
    parser.add_argument('groups', nargs='*')
    args = parser.parse_args()
    lock = json.loads(LOCK.read_text())
    groups = sorted({a['group'] for a in lock['artifacts']})
    if args.list:
        for a in lock['artifacts']:
            print(a['group'], a['name'], a['size'], a['url'])
        return
    unknown = set(args.groups) - set(groups)
    if not args.dest or not args.groups or unknown:
        parser.error(f'--dest and valid groups required; groups: {", ".join(groups)}')
    dest = args.dest.resolve()
    cache = (args.cache or dest / '.downloads').resolve()
    dest.mkdir(parents=True, exist_ok=True)
    record_path = dest / 'deps-installed.json'
    record = json.loads(record_path.read_text()) if record_path.exists() else {}
    for entry in lock['artifacts']:
        if entry['group'] not in args.groups or entry['name'] in record:
            continue
        print(f"{entry['name']}: {entry['url']}", flush=True)
        archive = download(entry, cache)
        install(entry, archive, dest)
        record[entry['name']] = {k: entry[k] for k in ('url', 'size', 'sha256', 'into')}
        record_path.write_text(json.dumps(record, indent=2, sort_keys=True) + '\n')
    print(f'{len(record)} inputs installed in {dest}')


if __name__ == '__main__':
    main()
