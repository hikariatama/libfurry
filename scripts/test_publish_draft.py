import hashlib
import importlib.util
from pathlib import Path
import tempfile
import unittest

spec = importlib.util.spec_from_file_location('publish_draft', Path(__file__).with_name('publish-draft.py'))
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)
SHA = 'a' * 40
OLD = 'b' * 40


class FakeGitHub:
    def __init__(self, *, releases=None, head=SHA, tag=None):
        self.repository = 'hikariatama/libfurry'
        self.head = head
        self.tag = tag
        self.releases = {r['id']: dict(r) for r in (releases or [])}
        self.assets = {}
        self.next_id = 100
        self.mutations = []

    def add_release(self, *, id=1, draft=True, tag='v0.0.2', target=OLD, assets=()):
        self.releases[id] = {'id': id, 'tag_name': tag, 'draft': draft, 'target_commitish': target,
                             'name': 'edited title', 'body': 'edited notes', 'html_url': 'https://github.com/r',
                             'upload_url': f'https://uploads.github.com/releases/{id}/assets{{?name}}'}
        for name in assets:
            self.next_id += 1
            self.assets[self.next_id] = {'id': self.next_id, 'release': id, 'name': name, 'size': 1, 'state': 'uploaded'}

    def release_assets(self, release_id):
        return [a for a in self.assets.values() if a['release'] == int(release_id)]

    def pages(self, path):
        if path == '/releases':
            return iter(list(self.releases.values()))
        return iter(self.release_assets(path.split('/')[2]))

    def request(self, method, path, data=None, *, upload=None):
        if method == 'GET':
            if path == '/git/ref/heads/main':
                return {'object': {'sha': self.head, 'type': 'commit'}}
            if path.startswith('/git/ref/tags/'):
                return {'object': self.tag} if self.tag else None
            if path.startswith('/releases/'):
                return self.releases.get(int(path.split('/')[2]))
            raise AssertionError(path)
        self.mutations.append((method, path, data))
        if method == 'DELETE':
            del self.assets[int(path.rsplit('/', 1)[1])]
            return None
        if upload is not None:
            release_id = int(path.split('/releases/')[1].split('/')[0])
            self.next_id += 1
            asset = {'id': self.next_id, 'release': release_id, 'name': path.split('?name=')[1],
                     'size': upload.stat().st_size, 'state': 'uploaded',
                     'digest': 'sha256:' + hashlib.sha256(upload.read_bytes()).hexdigest()}
            self.assets[asset['id']] = asset
            return asset
        if method == 'POST' and path == '/releases':
            self.add_release(id=7, draft=data['draft'], tag=data['tag_name'], target=data['target_commitish'])
            self.releases[7].update(name=data['name'], body=data['body'])
            return self.releases[7]
        if method == 'PATCH':
            current = self.releases[int(path.split('/')[2])]
            current.update(data)
            if current['draft'] and 'tag_name' not in data:
                current['tag_name'] = 'untagged-0123456789abcdef'  # what GitHub does to drafts
            return current
        raise AssertionError((method, path))


def distribution(root, names=('libfurry-0.0.2-macos-arm64.dmg', 'libfurry-0.0.2-macos-x86_64.dmg')):
    for name in names:
        (Path(root) / name).write_bytes(b'build of ' + name.encode())
    return release.collect_artifacts(Path(root), list(names))


class FindTests(unittest.TestCase):
    def test_first_build_creates(self):
        self.assertEqual(release.find(FakeGitHub(), '0.0.2', SHA, 'refs/heads/main')['action'], 'create')

    def test_existing_draft_is_updated(self):
        github = FakeGitHub()
        github.add_release(id=5)
        target = release.find(github, '0.0.2', SHA, 'refs/heads/main')
        self.assertEqual((target['action'], target['release_id']), ('update', 5))

    def test_published_version_only_notices(self):
        github = FakeGitHub(tag={'sha': OLD, 'type': 'commit'})
        github.add_release(draft=False)
        self.assertEqual(release.find(github, '0.0.2', SHA, 'refs/heads/main')['action'], 'none')
        self.assertEqual(github.mutations, [])

    def test_tag_without_published_release_fails(self):
        github = FakeGitHub(tag={'sha': SHA, 'type': 'commit'})
        github.add_release()
        with self.assertRaisesRegex(RuntimeError, 'without a published release'):
            release.find(github, '0.0.2', SHA, 'refs/heads/main')

    def test_several_drafts_fail(self):
        github = FakeGitHub()
        github.add_release(id=1)
        github.add_release(id=2)
        with self.assertRaisesRegex(RuntimeError, 'Several drafts'):
            release.find(github, '0.0.2', SHA, 'refs/heads/main')

    def test_draft_whose_tag_github_dropped_is_recovered(self):
        github = FakeGitHub()
        github.add_release(id=5, tag='untagged-0123456789abcdef')
        github.releases[5]['name'] = 'libfurry v0.0.2'
        github.add_release(id=6, tag='untagged-fedcba9876543210')  # another draft with a different title
        target = release.find(github, '0.0.2', SHA, 'refs/heads/main')
        self.assertEqual((target['action'], target['release_id']), ('update', 5))
        with tempfile.TemporaryDirectory() as root:
            files = distribution(root)
            release.upload(github, 5, SHA, files, 'v0.0.2')
            release.check(github, 5, SHA, files, 'v0.0.2')
        self.assertEqual(github.releases[5]['tag_name'], 'v0.0.2')

    def test_check_rejects_a_draft_without_its_tag(self):
        github = FakeGitHub()
        github.add_release(id=5, tag='untagged-0123456789abcdef', target=SHA)
        with tempfile.TemporaryDirectory() as root:
            with self.assertRaisesRegex(RuntimeError, 'expected a draft of v0.0.2'):
                release.check(github, 5, SHA, distribution(root), 'v0.0.2')

    def test_only_latest_main_commit(self):
        with self.assertRaises(ValueError):
            release.find(FakeGitHub(), '0.0.2', SHA, 'refs/heads/feature')
        github = FakeGitHub(head=OLD)
        github.add_release(id=5)
        self.assertEqual(release.find(github, '0.0.2', SHA, 'refs/heads/main')['action'], 'none')
        self.assertEqual(github.mutations, [])


class DraftTests(unittest.TestCase):
    def test_create_writes_title_and_notes_as_draft(self):
        github = FakeGitHub()
        notes = release.release_notes('libfurry', '0.0.2', SHA)
        created = release.create(github, '0.0.2', SHA, notes)
        self.assertTrue(created['draft'])
        self.assertEqual(created['name'], 'libfurry v0.0.2')
        self.assertEqual(created['target_commitish'], SHA)
        self.assertTrue(notes.startswith('See the assets to download this version and install.'))
        self.assertIn('sudo xattr -cr /Applications/libfurry.app', notes)
        self.assertNotIn('{', notes)

    def test_update_replaces_assets_and_target_but_keeps_title_and_notes(self):
        github = FakeGitHub()
        github.add_release(id=5, assets=['libfurry-0.0.2-macos-arm64.dmg', 'libfurry-macos-x64.dmg', 'SHA256SUMS.txt'])
        with tempfile.TemporaryDirectory() as root:
            files = distribution(root)
            release.upload(github, 5, SHA, files, 'v0.0.2')
            release.check(github, 5, SHA, files, 'v0.0.2')
        names = {a['name'] for a in github.release_assets(5)}
        self.assertEqual(names, {'libfurry-0.0.2-macos-arm64.dmg', 'libfurry-0.0.2-macos-x86_64.dmg', 'SHA256SUMS'})
        current = github.releases[5]
        self.assertEqual((current['name'], current['body'], current['draft']), ('edited title', 'edited notes', True))
        self.assertEqual(current['target_commitish'], SHA)
        self.assertEqual(current['tag_name'], 'v0.0.2')
        patches = [data for method, _, data in github.mutations if method == 'PATCH']
        self.assertEqual(patches, [{'tag_name': 'v0.0.2', 'target_commitish': SHA}])
        self.assertFalse(any(path.startswith('/git/') for _, path, _ in github.mutations))

    def test_published_meanwhile_stops_changes(self):
        github = FakeGitHub()
        github.add_release(id=5, draft=False)
        with tempfile.TemporaryDirectory() as root:
            with self.assertRaisesRegex(RuntimeError, 'no longer a draft'):
                release.upload(github, 5, SHA, distribution(root), 'v0.0.2')
        self.assertEqual(github.mutations, [])

    def test_check_rejects_wrong_target_or_assets(self):
        github = FakeGitHub()
        github.add_release(id=5)
        with tempfile.TemporaryDirectory() as root:
            files = distribution(root)
            with self.assertRaises(RuntimeError):
                release.check(github, 5, SHA, files, 'v0.0.2')
            release.upload(github, 5, SHA, files, 'v0.0.2')
            github.add_release(id=6, target=SHA)
            with self.assertRaisesRegex(RuntimeError, 'differ'):
                release.check(github, 6, SHA, files, 'v0.0.2')


class ArtifactTests(unittest.TestCase):
    def test_missing_or_extra_files_fail(self):
        with tempfile.TemporaryDirectory() as root:
            with self.assertRaises(ValueError):
                release.collect_artifacts(Path(root), ['missing.dmg'])
            (Path(root) / 'extra.zip').write_bytes(b'x')
            with self.assertRaises(ValueError):
                release.collect_artifacts(Path(root), [])

    def test_checksums_are_stable_and_listed(self):
        with tempfile.TemporaryDirectory() as root:
            first = distribution(root)[release.SUMS].read_text()
            second = distribution(root)[release.SUMS].read_text()
        self.assertEqual(first, second)
        self.assertEqual(len(first.splitlines()), 2)

    def test_asset_names_follow_the_standard(self):
        names = release.expected_assets('1.2.3')
        self.assertIn('libfurry-1.2.3-macos-arm64.dmg', names)
        self.assertIn('libfurry-1.2.3-macos-arm64.update.tar.gz', names)
        self.assertIn('libfurry-1.2.3-macos-x86_64.dmg', names)
        self.assertIn('libfurry-1.2.3-macos-x86_64.update.tar.gz', names)
        self.assertIn('libfurry-1.2.3-linux-x86_64.AppImage', names)
        self.assertIn('libfurry_1.2.3_amd64.deb', names)
        self.assertIn('libfurry-1.2.3-linux-x86_64.tar.gz', names)
        self.assertIn('libfurry-1.2.3-linux-x86_64.update.tar.gz', names)
        self.assertIn('libfurry-1.2.3-windows-x86_64-setup.exe', names)
        self.assertIn('libfurry-1.2.3-windows-x86_64-portable.zip', names)
        self.assertIn('libfurry-1.2.3-windows-x86_64.update.tar.gz', names)
        self.assertIn('libfurry-1.2.3-android.apk', names)
        self.assertIn('qt-update.json', names)
        self.assertIn('qt-update.json.minisig', names)
        self.assertIn('trust-public-key.txt', names)
        self.assertEqual(len(names), 17)


if __name__ == '__main__':
    unittest.main()
