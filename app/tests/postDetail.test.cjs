const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const os = require('node:os');
const path = require('node:path');
const { createHash } = require('node:crypto');
const { Downloads } = require('../electron/services/downloads.cjs');

const MD5 = createHash('md5').update(Buffer.alloc(64, 7)).digest('hex');
const ORIGINAL = `https://static1.e621.net/data/${MD5.slice(0, 2)}/${MD5.slice(2, 4)}/${MD5}.png`;

function clientFor(root) {
  const storageModule = require.resolve('../electron/services/storage.cjs');
  const apiModule = require.resolve('../electron/services/e621.cjs');
  require.cache[storageModule] = {
    id: storageModule,
    filename: storageModule,
    loaded: true,
    exports: { dataPath: relative => path.join(root, relative) },
  };
  delete require.cache[apiModule];
  return require('../electron/services/e621.cjs');
}

const flatPost = {
  id: 501,
  created_at: '2026-01-02T03:04:05.000-05:00',
  files: {
    meta: { md5: MD5, ext: 'png', size: 64, duration: null, has_sample: true },
    original: { width: 8, height: 8, url: ORIGINAL },
    preview: { width: 4, height: 4, jpg: 'https://static1.e621.net/data/preview/aa/bb/sample.jpg', webp: 'https://static1.e621.net/data/preview/aa/bb/sample.webp' },
    sample: { width: 6, height: 6, jpg: 'https://static1.e621.net/data/sample/aa/bb/sample.jpg', webp: 'https://static1.e621.net/data/sample/aa/bb/sample.webp' },
  },
  uploader_id: 9,
  uploader_name: 'sample_uploader',
  stats: { score: { up: 3, down: -1, total: 2 }, fav_count: 4, is_favorited: true, vote: 1, comment_count: 5 },
  pools: [7],
  rating: 's',
  sources: ['https://example.com/source'],
  tags: ['canid', 'sample_artist', 'solo'],
};

test('post details request the categorized shape and accept the current flat shape', async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'e322-detail-'));
  try {
    const { E621Client, normalizeDetail } = clientFor(root);
    const client = new E621Client();
    const routes = [];
    const legacy = { id: 501, file: { url: ORIGINAL, ext: 'png' }, tags: { artist: ['sample_artist'] } };
    client.request = async route => { routes.push(route); return new Response(JSON.stringify({ post: legacy })); };
    assert.deepEqual(await client.detail(501), legacy);
    assert.deepEqual(routes, ['/posts/501.json?v1=true']);

    client.request = async () => new Response(JSON.stringify(flatPost));
    const detail = await client.detail(501);
    assert.equal(detail.file.url, ORIGINAL);
    assert.equal(detail.file.ext, 'png');
    assert.equal(detail.file.size, 64);
    assert.equal(detail.file.md5, MD5);
    assert.equal(detail.sample.url, 'https://static1.e621.net/data/sample/aa/bb/sample.jpg');
    assert.equal(detail.preview.url, 'https://static1.e621.net/data/preview/aa/bb/sample.jpg');
    assert.deepEqual(detail.score, { up: 3, down: -1, total: 2 });
    assert.equal(detail.vote, 1);
    assert.equal(detail.is_favorited, true);
    assert.equal(detail.fav_count, 4);
    assert.equal(detail.comment_count, 5);
    assert.equal(detail.uploader_name, 'sample_uploader');
    assert.deepEqual(detail.tags, { general: ['canid', 'sample_artist', 'solo'] });
    assert.deepEqual(detail.pools, [7]);

    assert.throws(() => normalizeDetail({ id: 501 }), /Invalid e621 response/);
    assert.throws(() => normalizeDetail(null), /Invalid e621 response/);
  } finally {
    await fs.rm(root, { recursive: true, force: true });
  }
});

test('downloads save the original file from a flat post detail', async () => {
  const root = await fs.mkdtemp(path.join(os.tmpdir(), 'e322-detail-download-'));
  const folder = path.join(root, 'downloads');
  const originalFetch = global.fetch;
  const fetched = [];
  try {
    const { normalizeDetail } = clientFor(root);
    global.fetch = async url => {
      fetched.push(String(url));
      return new Response(Buffer.alloc(64, 7), { status: 200, headers: { 'content-length': '64' } });
    };
    let done;
    const finished = new Promise(resolve => { done = resolve; });
    const api = { detail: async () => normalizeDetail(flatPost) };
    const downloads = new Downloads(api, job => { if (['complete', 'failed'].includes(job.status)) done(job); });
    downloads.start({ id: 501 }, folder, false);
    const job = await finished;
    assert.equal(job.status, 'complete', job.result.join('; '));
    assert.deepEqual(job.result, ['Saved']);
    assert.deepEqual(fetched, [ORIGINAL]);
    assert.deepEqual(await fs.readdir(folder), ['sample_uploader_unknown_e621_501.png']);
  } finally {
    global.fetch = originalFetch;
    await fs.rm(root, { recursive: true, force: true });
  }
});
