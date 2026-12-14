// Apples-to-apples Qt6/C++ core benchmark matching scratch/bench_before.mjs (Electron/JS baseline).
#include "blacklist.h"
#include "cache_storage.h"
#include "search_logic.h"
#include "storage.h"
#include "types.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <cstdio>

using namespace libfurry;

static double currentRssMb() {
#ifdef Q_OS_LINUX
  QFile f(QStringLiteral("/proc/self/statm"));
  if (f.open(QIODevice::ReadOnly)) {
    const QList<QByteArray> parts = f.readAll().trimmed().split(' ');
    if (parts.size() >= 2) {
      const qint64 pages = parts[1].toLongLong();
      return double(pages * 4096LL) / (1024.0 * 1024.0);
    }
  }
#endif
  return 0.0;
}

static QVector<Post> makeSyntheticPosts(int count) {
  static const QString ratings[3] = {QStringLiteral("s"), QStringLiteral("q"), QStringLiteral("e")};
  static const QString exts[6] = {QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpg"),
                                  QStringLiteral("webp"), QStringLiteral("gif"), QStringLiteral("webm")};
  static const QString tagPool[35] = {
      QStringLiteral("fox"), QStringLiteral("wolf"), QStringLiteral("canine"), QStringLiteral("feline"),
      QStringLiteral("anthro"), QStringLiteral("feral"), QStringLiteral("solo"), QStringLiteral("duo"),
      QStringLiteral("male"), QStringLiteral("female"), QStringLiteral("hi_res"), QStringLiteral("digital_media_(artwork)"),
      QStringLiteral("clothed"), QStringLiteral("outside"), QStringLiteral("forest"), QStringLiteral("night"),
      QStringLiteral("moonlight"), QStringLiteral("blue_eyes"), QStringLiteral("red_fur"), QStringLiteral("tail"),
      QStringLiteral("ears"), QStringLiteral("smiling"), QStringLiteral("sitting"), QStringLiteral("standing"),
      QStringLiteral("portrait"), QStringLiteral("alpha_channel"), QStringLiteral("detailed_background"),
      QStringLiteral("cel_shading"), QStringLiteral("soft_shading"), QStringLiteral("gore_warning"),
      QStringLiteral("macro_size"), QStringLiteral("micro_size"), QStringLiteral("animated_loop"),
      QStringLiteral("comic_page"), QStringLiteral("sketch_wip"),
  };

  QVector<Post> posts;
  posts.reserve(count);
  for (int i = 0; i < count; ++i) {
    Post p;
    p.id = 5000000 + i;
    p.width = 800 + ((i * 137) % 2400);
    p.height = 600 + ((i * 251) % 2000);
    p.fileExt = exts[i % 6];
    p.fileUrl = QStringLiteral("https://static1.e621.net/data/ab/cd/hash%1.%2").arg(p.id).arg(p.fileExt);
    p.previewUrl = QStringLiteral("https://static1.e621.net/data/preview/ab/cd/hash%1.jpg").arg(p.id);
    p.previewWebp = QStringLiteral("https://static1.e621.net/data/preview/ab/cd/hash%1.webp").arg(p.id);
    p.sampleUrl = QStringLiteral("https://static1.e621.net/data/sample/ab/cd/hash%1.jpg").arg(p.id);
    QStringList tags;
    tags.reserve(18);
    for (int t = 0; t < 18; ++t) tags.push_back(tagPool[(i * 7 + t * 5) % 35]);
    p.tags = tags.join(QLatin1Char(' '));
    p.pools = (i % 10 == 0) ? QString::number(1000 + (i % 50)) : QString();
    p.rating = ratings[i % 3];
    p.score = (i % 400) - 50;
    p.favCount = (i * 3) % 500;
    p.isFavorited = (i % 19 == 0);
    p.vote = (i % 23 == 0) ? 1 : 0;
    p.size = 250000 + (i % 5000000);
    p.uploaderId = 10000 + (i % 500);
    p.flags = (i % 40 == 0) ? QStringLiteral("pending") : QString();
    p.uploader = QStringLiteral("artist_%1").arg(i % 200);
    posts.push_back(std::move(p));
  }
  return posts;
}

static QVector<BlacklistRule> makeRules() {
  QStringList raw = {
      QStringLiteral("gore*"), QStringLiteral("*_warning"), QStringLiteral("macro_* ~micro_*"),
      QStringLiteral("rating:e feral"), QStringLiteral("score:<0"),
      QStringLiteral("type:video -animated_loop"), QStringLiteral("width:<900 height:<700"),
      QStringLiteral("filesize:>4mb"), QStringLiteral("user:artist_13"), QStringLiteral("userid:10042"),
      QStringLiteral("pool:1007"), QStringLiteral("status:pending -solo"), QStringLiteral("sketch* -hi_res"),
      QStringLiteral("*_wip"), QStringLiteral("tagcount:>25"), QStringLiteral("favcount:<5 rating:q"),
      QStringLiteral("comic_* -detailed_background"), QStringLiteral("alpha_* cel_*"),
      QStringLiteral("night -moonlight"), QStringLiteral("soft_* portrait"),
      QStringLiteral("clothed -outside"), QStringLiteral("feline canine -duo"),
  };
  for (int i = int(raw.size()); i < 50; ++i) {
    raw.push_back(i % 2 == 0 ? QStringLiteral("unwanted_tag_%1*").arg(i) : QStringLiteral("rare_tag_%1 -solo").arg(i));
  }
  QVector<BlacklistRule> out;
  for (const QString &t : raw) out.push_back({t, true});
  return out;
}

int main(int argc, char **argv) {
  QCoreApplication app(argc, argv);

  const auto posts10k = makeSyntheticPosts(10000);
  const auto rules = makeRules();

  // 1. Blacklist benchmark
  QElapsedTimer timer;
  timer.start();
  const auto compiled = CompiledBlacklist::compile(rules);
  int allowed = 0;
  for (const auto &p : posts10k) {
    if (compiled.isAllowed(p)) ++allowed;
  }
  const double blacklistMs = timer.nsecsElapsed() / 1e6;

  // 2. Grid layout benchmark (10,000 slots across apple, square, masonry)
  std::vector<double> ratios(10000);
  for (int i = 0; i < 10000; ++i) ratios[size_t(i)] = posts10k[i].ratio();
  timer.restart();
  for (int run = 0; run < 20; ++run) {
    volatile auto a = computeGridLayout(ratios, 8, 1400.0, GridStyle::Apple).contentHeight;
    volatile auto s = computeGridLayout(ratios, 8, 1400.0, GridStyle::Square).contentHeight;
    volatile auto m = computeGridLayout(ratios, 8, 1400.0, GridStyle::Masonry).contentHeight;
    (void)a; (void)s; (void)m;
  }
  const double layoutMs = (timer.nsecsElapsed() / 1e6) / 20.0;

  // 3. CacheStorage write + read + verify (200 pages x 160 posts)
  QTemporaryDir tmpDir;
  CacheStorage cache(tmpDir.path());
  QVector<QVector<Post>> pages;
  pages.reserve(200);
  for (int p = 0; p < 200; ++p) {
    const int base = (p * 50) % 9840;
    QVector<Post> slice;
    slice.reserve(160);
    for (int j = 0; j < 160; ++j) slice.push_back(posts10k[base + j]);
    pages.push_back(std::move(slice));
  }

  timer.restart();
  QStringList keys;
  keys.reserve(200);
  for (int p = 0; p < 200; ++p) {
    const QByteArray raw = serializePostsJson(pages[p]);
    const QString key = cache.writeSnapshot(raw);
    keys.push_back(key);
    cache.writeSearchCache(QString(), QStringLiteral("order:hot"), QString::number(p + 1),
                           {key, QStringLiteral("\"e%1\"").arg(p), QDateTime::currentMSecsSinceEpoch()});
  }
  const double cacheWriteMs = timer.nsecsElapsed() / 1e6;

  timer.restart();
  int verified = 0;
  for (const QString &key : keys) {
    auto raw = cache.readSnapshot(key);
    if (raw && QJsonDocument::fromJson(*raw).isArray()) ++verified;
  }
  const double cacheReadMs = timer.nsecsElapsed() / 1e6;

  // 4. Settings + SearchSession round-trip
  Settings settings;
  settings.columns = 8;
  settings.gridStyle = GridStyle::Apple;
  settings.theme = ThemeMode::Dark;
  settings.rating = RatingFilter::All;
  for (int i = 0; i < 50; ++i) {
    settings.history.push_back(QStringLiteral("fox wolf order:hot page_%1").arg(i));
    WatchedTag w;
    w.name = QStringLiteral("tag_%1").arg(i);
    for (int j = 0; j < 200; ++j) w.seen.push_back(5000000 + i * 1000 + j);
    for (int j = 0; j < 20; ++j) w.unseen.push_back(6000000 + i * 1000 + j);
    w.checkpoint = 5000000 + i * 1000 + 199;
    settings.watched.push_back(std::move(w));
  }
  settings.disabledBlacklist = {QStringLiteral("gore*"), QStringLiteral("feral")};
  settings.downloadFolder = QStringLiteral("/tmp/downloads");

  SearchSession session;
  session.query = QStringLiteral("order:hot");
  session.draft = QStringLiteral("order:hot");
  session.accountId = 12345;
  for (int p = 0; p < 50; ++p) {
    SessionPage sp;
    sp.cursor = p == 0 ? QString() : QString::number(p + 1);
    sp.snapshotKey = keys[p];
    for (int j = 0; j < 160; ++j) {
      const auto &post = posts10k[p * 160 + j];
      sp.items.push_back({post.id, post.ratio(), post.isFavorited});
    }
    session.pages.push_back(std::move(sp));
  }
  session.nextCursor = QStringLiteral("51");
  session.hasNextCursor = true;
  session.anchor = {posts10k[0].id, -12.5, true};
  session.counts = {8000, 7900, 80, 20};
  for (int i = 0; i < 500; ++i) session.reactions.push_back({5000000 + i, 1, true});

  timer.restart();
  for (int i = 0; i < 10; ++i) {
    saveSettings(tmpDir.path(), settings, true);
    auto loaded = loadSettings(tmpDir.path());
    if (!loaded.issue.isEmpty()) return 2;
  }
  const double settingsMs = (timer.nsecsElapsed() / 1e6) / 10.0;

  timer.restart();
  for (int i = 0; i < 10; ++i) {
    saveSearchSession(tmpDir.path(), session, true);
    auto loaded = loadSearchSession(tmpDir.path());
    if (!loaded.issue.isEmpty() || !loaded.value.has_value()) return 3;
  }
  const double sessionMs = (timer.nsecsElapsed() / 1e6) / 10.0;

  QJsonObject out{
      {QStringLiteral("blacklist_10k_posts_50_rules_ms"), std::round(blacklistMs * 100.0) / 100.0},
      {QStringLiteral("blacklist_allowed_count"), allowed},
      {QStringLiteral("grid_layout_10k_all3modes_ms"), std::round(layoutMs * 100.0) / 100.0},
      {QStringLiteral("cache_write_200pages_ms"), std::round(cacheWriteMs * 100.0) / 100.0},
      {QStringLiteral("cache_read_verify_200pages_ms"), std::round(cacheReadMs * 100.0) / 100.0},
      {QStringLiteral("cache_verified_pages"), verified},
      {QStringLiteral("settings_roundtrip_ms"), std::round(settingsMs * 100.0) / 100.0},
      {QStringLiteral("session_roundtrip_50pages_ms"), std::round(sessionMs * 100.0) / 100.0},
      {QStringLiteral("qt_core_process_rss_mb"), std::round(currentRssMb() * 10.0) / 10.0},
  };
  fprintf(stdout, "%s\n", QJsonDocument(out).toJson(QJsonDocument::Indented).constData());
  return 0;
}
