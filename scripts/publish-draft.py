#!/usr/bin/env python3
"""Keep the GitHub draft release of VERSION in step with the latest main commit.

Each subcommand is one step of the "Draft release" job in .github/workflows/ci.yml:

  find    Find the draft of this version: create it, update it, or do nothing once the version is published
  create  Create the draft release (title and notes are written only here)
  upload  Upload the assets: replace them, remove stale ones and point the draft at this commit
  check   Check the draft: still a draft of the version tag, targets this commit, assets match the local ones

The script never publishes a release and never creates or moves a tag; publishing the draft stays manual.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import urllib.error
import urllib.parse
import urllib.request

ROOT = Path(__file__).resolve().parents[1]
SUMS = 'SHA256SUMS'


class GitHub:
    def __init__(self, repository, token, api_url='https://api.github.com'):
        self.repository = repository
        self.token = token
        self.api_url = api_url.rstrip('/')

    def request(self, method, path, data=None, *, upload=None):
        url = path if path.startswith('https://') else self.api_url + '/repos/' + self.repository + path
        headers = {'Authorization': 'Bearer ' + self.token, 'Accept': 'application/vnd.github+json',
                   'X-GitHub-Api-Version': '2022-11-28'}
        if upload is not None:
            payload = upload.read_bytes()
            headers['Content-Type'] = 'application/octet-stream'
        else:
            payload = json.dumps(data).encode() if data is not None else None
            headers['Content-Type'] = 'application/json'
        request = urllib.request.Request(url, data=payload, headers=headers, method=method)
        try:
            with urllib.request.urlopen(request, timeout=300) as response:
                raw = response.read()
                return json.loads(raw) if raw else None
        except urllib.error.HTTPError as error:
            if error.code == 404:
                return None
            raise RuntimeError(f'GitHub {method} request failed: HTTP {error.code}') from None

    def pages(self, path):
        page = 1
        while True:
            rows = self.request('GET', path + f'?per_page=100&page={page}')
            if not isinstance(rows, list):
                raise RuntimeError('GitHub did not return a list')
            yield from rows
            if len(rows) < 100:
                break
            page += 1


def app_name(github):
    return github.repository.rsplit('/', 1)[-1].lower()


def read_version(root=ROOT):
    version = (root / 'VERSION').read_text().strip()
    if not re.fullmatch(r'[0-9]+\.[0-9]+\.[0-9]+', version):
        raise ValueError('VERSION must be X.Y.Z')
    return version


def expected_assets(version, root=ROOT):
    return [x['name'].replace('{version}', version) for x in json.loads((root / 'scripts/release-assets.json').read_text())]


def collect_artifacts(directory, expected):
    """Verify the downloaded build artifacts and write SHA256SUMS next to them."""
    files = {}
    for path in directory.rglob('*'):
        if path.name == SUMS and path.parent == directory:
            continue
        if path.is_symlink():
            raise ValueError('Distribution contains symlinks')
        if not path.is_file():
            continue
        if path.name in files:
            raise ValueError('Distribution contains duplicate filenames')
        if path.stat().st_size == 0:
            raise ValueError('Distribution contains an empty file')
        files[path.name] = path
    if set(files) != set(expected):
        missing = sorted(set(expected) - set(files))
        extra = sorted(set(files) - set(expected))
        raise ValueError(f'Distribution mismatch: missing={missing}, unexpected={extra}')
    sums = directory / SUMS
    sums.write_text(''.join(hashlib.sha256(files[name].read_bytes()).hexdigest() + '  ' + name + '\n'
                            for name in sorted(files)))
    files[SUMS] = sums
    return files


def release_notes(app, version, sha, root=ROOT):
    template = (root / 'scripts/release-notes.md').read_text().strip()
    return template.format(app=app, version=version, short_sha=sha[:7])


def require_commit(sha):
    if not re.fullmatch(r'[0-9a-f]{40}', sha):
        raise ValueError('Invalid release commit')


def find(github, version, sha, ref):
    """Decide what this commit does to the draft (none, create or update) without changing anything."""
    require_commit(sha)
    tag = 'v' + version
    if ref != 'refs/heads/main':
        raise ValueError('Release drafts are built only from main')
    head = github.request('GET', '/git/ref/heads/main')
    if not head:
        raise RuntimeError('Could not read main')
    if head['object']['sha'] != sha:
        return {'action': 'none', 'release_id': None, 'tag': tag,
                'notice': f"main moved to {head['object']['sha'][:7]}; the run of that commit updates the draft"}
    title = app_name(github) + ' ' + tag
    # GitHub drops the tag of a draft that is updated without tag_name; such a draft keeps only its title.
    releases = [r for r in github.pages('/releases') if r['tag_name'] == tag
                or (r.get('draft') is True and r['tag_name'].startswith('untagged-') and r.get('name') == title)]
    if any(r.get('draft') is not True for r in releases):
        return {'action': 'none', 'release_id': None, 'tag': tag,
                'notice': f'{tag} is already published; bump VERSION to release this commit'}
    if github.request('GET', '/git/ref/tags/' + tag):
        raise RuntimeError(f'Tag {tag} exists without a published release')
    if len(releases) > 1:
        raise RuntimeError(f'Several drafts are named {tag}; delete all but one')
    if releases:
        return {'action': 'update', 'release_id': releases[0]['id'], 'tag': tag}
    return {'action': 'create', 'release_id': None, 'tag': tag}


def create(github, version, sha, notes):
    require_commit(sha)
    tag = 'v' + version
    payload = {'tag_name': tag, 'target_commitish': sha, 'name': app_name(github) + ' ' + tag,
               'body': notes, 'draft': True, 'prerelease': False}
    release = github.request('POST', '/releases', payload)
    if not release or release.get('draft') is not True:
        raise RuntimeError('GitHub did not create a draft release')
    return release


def require_draft(github, release_id):
    current = github.request('GET', '/releases/' + str(release_id))
    if not current or current.get('draft') is not True:
        raise RuntimeError('The release is no longer a draft; refusing further changes')
    return current


def upload(github, release_id, sha, files, tag):
    """Replace the draft's assets and target; never touch its title, notes or publication state."""
    require_commit(sha)
    release = require_draft(github, release_id)
    assets_path = '/releases/' + str(release_id) + '/assets'
    current = {a['name']: a for a in github.pages(assets_path)}
    uploaded = []
    for name, path in sorted(files.items()):
        require_draft(github, release_id)
        if name in current:
            github.request('DELETE', '/releases/assets/' + str(current.pop(name)['id']))
        url = release['upload_url'].split('{', 1)[0] + '?name=' + urllib.parse.quote(name)
        asset = github.request('POST', url, upload=path)
        digest = 'sha256:' + hashlib.sha256(path.read_bytes()).hexdigest()
        if not asset or asset.get('size') != path.stat().st_size or asset.get('digest', digest) != digest:
            raise RuntimeError('Uploaded asset verification failed: ' + name)
        uploaded.append(asset)
    for name, asset in sorted(current.items()):
        require_draft(github, release_id)
        print(f'removing stale asset {name}')
        github.request('DELETE', '/releases/assets/' + str(asset['id']))
    require_draft(github, release_id)
    # Only tag and target are sent: GitHub drops a draft's tag when tag_name is omitted, and sending
    # draft=true could undo a concurrent publication by the owner. Title and notes stay as edited.
    updated = github.request('PATCH', '/releases/' + str(release_id), {'tag_name': tag, 'target_commitish': sha})
    if not updated or updated.get('draft') is not True:
        raise RuntimeError('The release is no longer a draft')
    if updated.get('tag_name') != tag:
        raise RuntimeError(f"GitHub kept the draft at tag {updated.get('tag_name')}, expected {tag}")
    return uploaded


def check(github, release_id, sha, files, tag):
    release = github.request('GET', '/releases/' + str(release_id))
    if (not release or release.get('draft') is not True or release.get('target_commitish') != sha
            or release.get('tag_name') != tag):
        raise RuntimeError(f"Release {release_id}: draft={release and release.get('draft')} "
                           f"tag={release and release.get('tag_name')} target={release and release.get('target_commitish')}, "
                           f"expected a draft of {tag} at {sha}")
    remote = {a['name']: (a['size'], a.get('state')) for a in github.pages('/releases/' + str(release_id) + '/assets')}
    local = {name: (path.stat().st_size, 'uploaded') for name, path in files.items()}
    if remote != local:
        raise RuntimeError(f'Draft assets differ from the local ones: remote={sorted(remote.items())} '
                           f'local={sorted(local.items())}')
    return release


def write_output(**values):
    output = os.environ.get('GITHUB_OUTPUT')
    if output:
        with open(output, 'a') as handle:
            for key, value in values.items():
                handle.write(f'{key}={"" if value is None else value}\n')


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('command', choices=['find', 'create', 'upload', 'check'])
    parser.add_argument('directory', nargs='?', default='artifacts', help='downloaded build artifacts')
    args = parser.parse_args(argv)
    version = read_version()
    sha = os.environ['GITHUB_SHA']
    github = GitHub(os.environ['GITHUB_REPOSITORY'], os.environ['GH_TOKEN'])
    if args.command == 'find':
        target = find(github, version, sha, os.environ['GITHUB_REF'])
        if target['action'] == 'none':
            print(f"::notice::{target['notice']}")
        else:
            print(f"{target['action']} draft {target['tag']} at {sha}")
        write_output(action=target['action'], release_id=target['release_id'])
        return
    if args.command == 'create':
        release = create(github, version, sha, release_notes(app_name(github), version, sha))
        print(f"created draft {release['tag_name']} ({release['id']}) at {sha}")
        write_output(release_id=release['id'])
        return
    release_id = os.environ['RELEASE_ID']
    if not release_id.isdigit():
        raise ValueError('RELEASE_ID is not set')
    files = collect_artifacts(Path(args.directory), expected_assets(version))
    if args.command == 'upload':
        assets = upload(github, release_id, sha, files, 'v' + version)
        print(f'uploaded {len(assets)} verified assets')
        return
    release = check(github, release_id, sha, files, 'v' + version)
    summary = os.environ.get('GITHUB_STEP_SUMMARY')
    if summary:
        with open(summary, 'a') as output:
            output.write(f"### [{release['name']}]({release['html_url']}) · draft at `{sha[:7]}`\n\n")
            output.write('| Asset | Bytes |\n| --- | ---: |\n')
            for name, path in sorted(files.items()):
                output.write(f'| {name} | {path.stat().st_size} |\n')
    print(f"draft {release['tag_name']} at {sha}: {len(files)} assets")


if __name__ == '__main__':
    try:
        main()
    except (RuntimeError, ValueError) as error:
        print(f'::error::{error}', file=sys.stderr)
        sys.exit(1)
