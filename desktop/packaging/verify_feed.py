#!/usr/bin/env python3
"""Verify a signed libfurry qt-update.json feed, its minisig signature, and every referenced payload.

Usage:
  verify_feed.py FEED.json PUBKEY_FILE PAYLOAD_DIR [--url-prefix PREFIX] [--require-platforms]
"""
import argparse
import base64
import hashlib
import json
from pathlib import Path
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

REQUIRED_PLATFORMS = (
    'darwin-aarch64',
    'darwin-x86_64',
    'linux-x86_64',
    'linux-appimage-x86_64',
    'windows-x86_64',
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def verify_minisig(pub_line: str, data: bytes, sig_text: str) -> str:
    pub_raw = base64.b64decode(pub_line.strip(), validate=True)
    if len(pub_raw) != 42 or pub_raw[:2] != b'Ed':
        raise ValueError('invalid minisign public key')
    pub_id, pub_bytes = pub_raw[2:10], pub_raw[10:42]
    pub = Ed25519PublicKey.from_public_bytes(pub_bytes)

    lines = sig_text.splitlines()
    if len(lines) < 4 or not lines[0].startswith('untrusted comment: ') or not lines[2].startswith('trusted comment: '):
        raise ValueError('invalid minisign signature structure')
    sig_raw = base64.b64decode(lines[1].strip(), validate=True)
    glob_raw = base64.b64decode(lines[3].strip(), validate=True)
    if len(sig_raw) != 74 or len(glob_raw) != 64:
        raise ValueError('invalid minisign signature lengths')
    if sig_raw[:2] != b'ED':
        raise ValueError('legacy minisign signature rejected')
    if sig_raw[2:10] != pub_id:
        raise ValueError('minisign key id mismatch')

    sig = sig_raw[10:74]
    digest = hashlib.blake2b(data, digest_size=64).digest()
    pub.verify(sig, digest)
    trusted = lines[2][len('trusted comment: '):]
    pub.verify(glob_raw, sig + trusted.encode('utf-8'))
    return trusted


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('feed', type=Path)
    p.add_argument('pubkey', type=Path)
    p.add_argument('payload_dir', type=Path)
    p.add_argument('--url-prefix', default='')
    p.add_argument('--require-platforms', action='store_true')
    a = p.parse_args()

    raw = a.feed.read_bytes()
    sig_path = Path(str(a.feed) + '.minisig')
    pub_line = a.pubkey.read_text(encoding='ascii').strip().splitlines()[-1]
    trusted = verify_minisig(pub_line, raw, sig_path.read_text(encoding='utf-8'))

    doc = json.loads(raw.decode('utf-8'))
    version = doc['version']
    if trusted != f'version:{version}':
        raise SystemExit(f'trusted comment mismatch: {trusted!r} != version:{version!r}')

    platforms = doc['platforms']
    if a.require_platforms:
        missing = [k for k in REQUIRED_PLATFORMS if k not in platforms]
        if missing:
            raise SystemExit('missing platforms in feed: ' + ', '.join(missing))

    for key, entry in sorted(platforms.items()):
        url = entry['url']
        if a.url_prefix and not url.startswith(a.url_prefix):
            raise SystemExit(f'{key}: url {url!r} does not start with {a.url_prefix!r}')
        fname = url.rsplit('/', 1)[-1]
        fpath = a.payload_dir / fname
        if not fpath.is_file():
            raise SystemExit(f'{key}: payload file missing: {fpath}')
        actual_size = fpath.stat().st_size
        if actual_size != entry['size']:
            raise SystemExit(f'{key}: size mismatch ({actual_size} != {entry["size"]})')
        actual_sha = sha256_file(fpath)
        if actual_sha != entry['sha256']:
            raise SystemExit(f'{key}: sha256 mismatch ({actual_sha} != {entry["sha256"]})')
    print(f'Verified signed feed {a.feed.name} v{version} ({len(platforms)} platforms)')


if __name__ == '__main__':
    main()
