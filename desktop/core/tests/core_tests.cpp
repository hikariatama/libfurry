#include "blacklist.h"
#include "cache_storage.h"
#include "downloads.h"
#include "e621_client.h"
#include "network.h"
#include "search_logic.h"
#include "storage.h"
#include "types.h"
#include "update.h"
#include "video_stream_proxy.h"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QTimer>
#include <cstring>
#include <monocypher-ed25519.h>
#include <monocypher.h>
#include <zlib.h>

using namespace libfurry;

// Tiny deterministic loopback HTTP server for unit-testing E621Client & DownloadManager without real network.
class MockHttpServer : public QObject {
  Q_OBJECT
public:
  struct Request {
    QByteArray method;
    QByteArray path;
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
  };
  struct Response {
    int status = 200;
    QByteArray statusText = "OK";
    QMap<QByteArray, QByteArray> headers;
    QByteArray body;
  };
  using Handler = std::function<Response(const Request &)>;

  explicit MockHttpServer(Handler handler, QObject *parent = nullptr) : QObject(parent), handler_(std::move(handler)) {
    server_.listen(QHostAddress::LocalHost, 0);
    connect(&server_, &QTcpServer::newConnection, this, &MockHttpServer::onConnection);
  }

  QUrl baseUrl() const { return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort())); }
  int requestCount() const { return requests_.size(); }
  const QVector<Request> &requests() const { return requests_; }

private:
  void onConnection() {
    while (QTcpSocket *sock = server_.nextPendingConnection()) {
      auto buf = std::make_shared<QByteArray>();
      connect(sock, &QTcpSocket::readyRead, this, [this, sock, buf]() {
        buf->append(sock->readAll());
        const int sep = buf->indexOf("\r\n\r\n");
        if (sep < 0) return;
        const QByteArray head = buf->left(sep);
        const QList<QByteArray> lines = head.split('\n');
        if (lines.isEmpty()) return;
        const QList<QByteArray> parts = lines[0].trimmed().split(' ');
        if (parts.size() < 2) return;
        Request req;
        req.method = parts[0];
        req.path = parts[1];
        int contentLen = 0;
        for (int i = 1; i < lines.size(); ++i) {
          const QByteArray line = lines[i].trimmed();
          const int col = line.indexOf(':');
          if (col > 0) {
            const QByteArray k = line.left(col).trimmed().toLower();
            const QByteArray v = line.mid(col + 1).trimmed();
            req.headers.insert(k, v);
            if (k == "content-length") contentLen = v.toInt();
          }
        }
        const QByteArray body = buf->mid(sep + 4);
        if (body.size() < contentLen) return;
        req.body = body.left(contentLen);
        requests_.push_back(req);
        const Response resp = handler_(req);

        QByteArray wire = "HTTP/1.1 " + QByteArray::number(resp.status) + " " + resp.statusText + "\r\n";
        wire += "Connection: close\r\n";
        if (!resp.headers.contains("Content-Length") && !resp.headers.contains("content-length")) {
          wire += "Content-Length: " + QByteArray::number(resp.body.size()) + "\r\n";
        }
        for (auto it = resp.headers.begin(); it != resp.headers.end(); ++it) {
          wire += it.key() + ": " + it.value() + "\r\n";
        }
        wire += "\r\n";
        wire += resp.body;
        sock->write(wire);
        sock->flush();
        sock->disconnectFromHost();
        sock->deleteLater();
      });
    }
  }

  QTcpServer server_;
  Handler handler_;
  QVector<Request> requests_;
};

static QByteArray makePostsJson(int count, qint64 startId = 1000) {
  QJsonArray arr;
  for (int i = 0; i < count; ++i) {
    Post p;
    p.id = startId - i;
    p.width = 1200;
    p.height = 900;
    p.fileExt = QStringLiteral("png");
    p.fileUrl = QStringLiteral("https://static1.e621.net/data/ab/cd/%1.png").arg(p.id);
    p.previewUrl = QStringLiteral("https://static1.e621.net/data/preview/ab/cd/%1.jpg").arg(p.id);
    p.sampleUrl = QStringLiteral("https://static1.e621.net/data/sample/ab/cd/%1.jpg").arg(p.id);
    p.tags = QStringLiteral("fox solo");
    p.rating = QStringLiteral("s");
    arr.push_back(p.toJson());
  }
  return QJsonDocument(arr).toJson(QJsonDocument::Compact);
}

class CoreTests : public QObject {
  Q_OBJECT

private slots:
  void testNetworkPolicyAndRedirects() {
    QVERIFY(isAllowedApiUrlDefault(QUrl(QStringLiteral("https://e621.net/posts.json"))));
    QVERIFY(!isAllowedApiUrlDefault(QUrl(QStringLiteral("http://e621.net/posts.json"))));
    QVERIFY(!isAllowedApiUrlDefault(QUrl(QStringLiteral("https://e621.net:8443/posts.json"))));
    QVERIFY(!isAllowedApiUrlDefault(QUrl(QStringLiteral("https://user@e621.net/posts.json"))));
    QVERIFY(!isAllowedApiUrlDefault(QUrl(QStringLiteral("https://@e621.net/posts.json"))));
    QVERIFY(!isAllowedApiUrlDefault(QUrl(QStringLiteral("https://evil.example/posts.json"))));

    QVERIFY(isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://static1.e621.net/data/ab/cd/x.png"))));
    QVERIFY(isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://e926.net/data/sample/x.jpg"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://static1.e621.net/posts/1"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://static1.e621.net/data/../posts/1"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://static1.e621.net/data/%2e%2e/posts/1"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://static1.e621.net/data/a%5cb.png"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://static1.e621.net/data/a%2fb.png"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://@static1.e621.net/data/x.png"))));
    QVERIFY(!isAllowedMediaUrlDefault(QUrl(QStringLiteral("https://evil.com/data/x.png"))));

    NetworkPolicy policy;
    QUrl resolved;
    // Mutation redirects are strictly forbidden
    QVERIFY(!validateRedirect(QUrl(QStringLiteral("https://e621.net/favorites.json")),
                              QUrl(QStringLiteral("/favorites.json")), "POST", false, 0, policy, &resolved).isEmpty());
    // Valid API GET redirect allowed
    QVERIFY(validateRedirect(QUrl(QStringLiteral("https://e621.net/posts.json")),
                             QUrl(QStringLiteral("/posts.json?page=2")), "GET", false, 0, policy, &resolved).isEmpty());
    QCOMPARE(resolved.toString(), QStringLiteral("https://e621.net/posts.json?page=2"));
    // Cross-origin API redirect blocked
    QVERIFY(!validateRedirect(QUrl(QStringLiteral("https://e621.net/posts.json")),
                              QUrl(QStringLiteral("https://evil.net/posts.json")), "GET", false, 0, policy, &resolved).isEmpty());
    // Max 5 redirects enforced
    QVERIFY(!validateRedirect(QUrl(QStringLiteral("https://e621.net/posts.json")),
                              QUrl(QStringLiteral("/posts.json")), "GET", false, kMaxRedirects, policy, &resolved).isEmpty());
    // Media redirect to non-e621 blocked
    QVERIFY(!validateRedirect(QUrl(QStringLiteral("https://static1.e621.net/data/a.png")),
                              QUrl(QStringLiteral("https://cdn.other.com/data/a.png")), "GET", true, 0, policy, &resolved).isEmpty());
  }

  void testRetryAfterParsing() {
    QCOMPARE(parseRetryAfterMs("2"), 2000);
    QCOMPARE(parseRetryAfterMs("0"), 500);
    QCOMPARE(parseRetryAfterMs("120"), 5000);
    QCOMPARE(parseRetryAfterMs("1e300"), 5000);
    QCOMPARE(parseRetryAfterMs("-999999999999"), 500);
    // HTTP-date format must NOT produce NaN or 0ms!
    const qint64 now = QDateTime(QDate(2026, 12, 12), QTime(20, 0, 0), QTimeZone::utc()).toSecsSinceEpoch();
    QCOMPARE(parseRetryAfterMs("Sat, 12 Dec 2026 20:00:03 GMT", now), 3000);
    QCOMPARE(parseRetryAfterMs("invalid-garbage", now), 1000);
  }

  void testBlacklistEngine() {
    Post p;
    p.id = 42;
    p.width = 1920;
    p.height = 1080;
    p.fileExt = QStringLiteral("webp");
    p.tags = QStringLiteral("fox red_fur gore_mild solo");
    p.pools = QStringLiteral("101 202");
    p.rating = QStringLiteral("q");
    p.score = -5;
    p.favCount = 12;
    p.size = 2 * 1024 * 1024;
    p.uploaderId = 77;
    p.uploader = QStringLiteral("ArtistOne");
    p.flags = QStringLiteral("pending");

    // Wildcards, negation, OR-optional, inline comments
    QVERIFY(!allowedPost(p, {{QStringLiteral("gore* # comment"), true}}));
    QVERIFY(allowedPost(p, {{QStringLiteral("gore* -solo"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("~wolf ~fox"), true}}));
    QVERIFY(allowedPost(p, {{QStringLiteral("~wolf ~cat"), true}}));
    QVERIFY(allowedPost(p, {{QStringLiteral("gore*"), false}}));

    // Metatags
    QVERIFY(!allowedPost(p, {{QStringLiteral("rating:questionable"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("score:<0"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("width:1000..2000"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("filesize:>=2mb"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("user:artistone"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("user:!77"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("pool:202"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("status:pending"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("tagcount:4"), true}}));

    // Bug #27 fix: webp is image, NOT animation; swf and empty ext are NOT images!
    QVERIFY(allowedPost(p, {{QStringLiteral("type:animation"), true}}));
    QVERIFY(!allowedPost(p, {{QStringLiteral("type:image"), true}}));
    Post swf = p;
    swf.fileExt = QStringLiteral("swf");
    QVERIFY(allowedPost(swf, {{QStringLiteral("type:image"), true}}));
    Post noExt = p;
    noExt.fileExt.clear();
    QVERIFY(allowedPost(noExt, {{QStringLiteral("type:image"), true}}));

    // Duplicate rule deduplication
    const auto parsed = parseBlacklist(QStringLiteral("gore\nGORE\nferal\n"), {QStringLiteral("feral"), QStringLiteral("extra")});
    QCOMPARE(parsed.size(), 3);
    QCOMPARE(parsed[0].enabled, true);
    QCOMPARE(parsed[1].enabled, false);
    QCOMPARE(parsed[2].text, QStringLiteral("extra"));
    QCOMPARE(parsed[2].enabled, false);

    // Inactive blacklist matching (for highlighting bypassed tiles when paused or individual rules disabled)
    const QVector<BlacklistRule> mixed = {
        {QStringLiteral("fox"), true},
        {QStringLiteral("gore*"), false},
        {QStringLiteral("rating:questionable"), false},
        {QStringLiteral("dragon"), false},
    };
    const auto disabledOnly = CompiledBlacklist::compileInactive(mixed, false);
    QCOMPARE(disabledOnly.matchingRules(p), QStringList({QStringLiteral("gore*"), QStringLiteral("rating:questionable")}));
    const auto allPaused = CompiledBlacklist::compileInactive(mixed, true);
    QCOMPARE(allPaused.matchingRules(p),
             QStringList({QStringLiteral("fox"), QStringLiteral("gore*"), QStringLiteral("rating:questionable")}));
  }

  void testSearchLogicPaginationAndDimming() {
    QCOMPARE(composeSearchQuery(QString(), RatingFilter::All), QStringLiteral("order:hot"));
    QCOMPARE(composeSearchQuery(QString(), RatingFilter::Safe), QStringLiteral("order:hot rating:s"));
    QCOMPARE(composeSearchQuery(QStringLiteral("fox rating:e"), RatingFilter::Safe), QStringLiteral("fox rating:e"));
    // Long draft must never drop the explicit rating:s filter when clamped to 1000 chars!
    const QString longDraft(1040, QLatin1Char('a'));
    const QString composedLong = composeSearchQuery(longDraft, RatingFilter::Safe);
    QVERIFY(composedLong.size() <= 1000);
    QVERIFY(composedLong.endsWith(QStringLiteral(" rating:s")));

    // Reaction visibility & Bug #13 dimming fix
    QVERIFY(requestsReactedPosts(QStringLiteral("fav:me fox")));
    QVERIFY(requestsReactedPosts(QStringLiteral("votedup:alice")));
    QVERIFY(!requestsReactedPosts(QStringLiteral("-fav:me fox")));
    QVERIFY(!shouldDimReactedSlot(true, QStringLiteral("fav:me")));
    QVERIFY(shouldDimReactedSlot(true, QStringLiteral("order:hot")));

    // Pagination cursors
    QVector<Post> fullPage(kSearchPageSize);
    for (int i = 0; i < kSearchPageSize; ++i) fullPage[i].id = 5000 - i;
    QCOMPARE(cursorAfter(QStringLiteral("fox"), QString(), fullPage), std::optional<QString>(QStringLiteral("b4841")));
    // Non-decreasing b<id> cursor must terminate pagination instead of looping forever.
    QCOMPARE(cursorAfter(QStringLiteral("fox"), QStringLiteral("b4841"), fullPage), std::nullopt);
    QCOMPARE(cursorAfter(QStringLiteral("order:hot"), QString(), fullPage), std::optional<QString>(QStringLiteral("2")));
    QCOMPARE(cursorAfter(QStringLiteral("order:hot"), QStringLiteral("not-a-number"), fullPage), std::nullopt);
    QCOMPARE(cursorAfter(QStringLiteral("order:hot"), QStringLiteral("750"), fullPage), std::nullopt);
    QVector<Post> shortPage(10);
    QCOMPARE(cursorAfter(QStringLiteral("order:hot"), QString(), shortPage), std::nullopt);

    // Resident page pruning keeps [first - margin, last + margin]
    QVector<StoredPage> pages(30);
    for (int i = 0; i < 30; ++i) pages[i].posts = QVector<std::optional<Post>>(1);
    const int evicted = pruneResidentPages(pages, 10, 12, 10, 3);
    QCOMPARE(evicted, 20);
    for (int i = 7; i <= 15; ++i) QVERIFY(pages[i].posts.has_value());

    // Nearest surviving scroll anchor
    QCOMPARE(nearestSurvivingId({10, 20, 30, 40}, {10, 30, 40}, 20), 30);
    QCOMPARE(nearestSurvivingId({10, 20, 30, 40}, {10, 20}, 30), 20);
  }

  void testGridLayoutAndMasonryNavigation() {
    std::vector<double> ratios = {1.0, 0.5, 2.0, 1.5, 0.75, 1.25, 0.6, 1.8, 1.0, 0.8};
    const auto masonry = computeGridLayout(ratios, 4, 1000.0, GridStyle::Masonry);
    QCOMPARE(masonry.columns, 4);
    QCOMPARE(int(masonry.tiles.size()), 10);
    // Navigating Down from lane 0's first tile stays in lane 0!
    const int downIdx = navigateGridIndex(masonry, 0, 0, 1);
    QCOMPARE(masonry.tiles[size_t(downIdx)].lane, masonry.tiles[0].lane);
    QVERIFY(downIdx > 0);
  }

  void testWatchlistSemantics() {
    WatchedTag w;
    w.name = QStringLiteral("fox wolf");
    Post p1; p1.id = 100; p1.tags = QStringLiteral("fox wolf solo");
    Post p2; p2.id = 105; p2.tags = QStringLiteral("fox wolf");
    // First sync sets checkpoint without flooding unseen
    applyWatchedPage(w, {p1}, true);
    QCOMPARE(w.checkpoint, 100);
    QVERIFY(w.unseen.isEmpty());
    // Subsequent sync detects new unseen post
    applyWatchedPage(w, {p2, p1}, false);
    QCOMPARE(w.unseen, QVector<qint64>({105}));
    // Marking post seen clears unseen and advances checkpoint
    QVector<WatchedTag> list = {w};
    QVERIFY(markWatchedPostSeen(list, p2));
    QVERIFY(list[0].unseen.isEmpty());
    QCOMPARE(list[0].checkpoint, 105);
    // Uninitialized watched tag (checkpoint == 0) must not advance checkpoint before first sync
    WatchedTag uninit;
    uninit.name = QStringLiteral("fox");
    QVector<WatchedTag> list2 = {uninit};
    QVERIFY(!markWatchedPostSeen(list2, p2));
    QCOMPARE(list2[0].checkpoint, 0);
    // Draining unseen must not fold a newer unsynced seen ID into checkpoint
    WatchedTag w3;
    w3.name = QStringLiteral("fox");
    w3.checkpoint = 100;
    w3.unseen = {105};
    w3.seen = {200};
    QVector<WatchedTag> list3 = {w3};
    QVERIFY(markWatchedPostSeen(list3, p2));
    QCOMPARE(list3[0].checkpoint, 105);
    QCOMPARE(list3[0].seen, QVector<qint64>({200}));
  }

  void testCacheStorageLruAndProtectedSnapshots() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QSet<QString> pinned;
    CacheStorage cache(dir.path(), [&]() { return pinned; }, {1024 * 1024, 3, 1024 * 1024});

    const QString k1 = cache.writeSnapshot(QByteArray("[{\"id\":1}]"));
    QVERIFY(CacheStorage::isValidSha256Hex(k1));
    pinned.insert(k1);
    const QString k2 = cache.writeSnapshot(QByteArray("[{\"id\":2}]"));
    const QString k3 = cache.writeSnapshot(QByteArray("[{\"id\":3}]"));
    // Writing 4th entry must evict k2 (oldest unpinned), preserving pinned k1!
    const QString k4 = cache.writeSnapshot(QByteArray("[{\"id\":4}]"));
    QVERIFY(!k4.isEmpty());
    QVERIFY(cache.readSnapshot(k1).has_value());
    QVERIFY(!cache.readSnapshot(k2).has_value());
    QVERIFY(cache.readSnapshot(k3).has_value());
    QVERIFY(cache.readSnapshot(k4).has_value());

    // Tampered snapshot fails SHA-256 verification and is purged
    QFile f(cache.snapshotPath(k4));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("[{\"id\":999}]");
    f.close();
    QVERIFY(!cache.readSnapshot(k4).has_value());
    QVERIFY(!QFile::exists(cache.snapshotPath(k4)));

    // Overwriting an existing search cache entry must not corrupt accounting or self-evict
    CacheStorage::SearchCacheEntry sc1{k1, QStringLiteral("\"e1\""), 1000};
    CacheStorage::SearchCacheEntry sc2{k1, QStringLiteral("\"e2\""), 2000};
    QVERIFY(cache.writeSearchCache(QString(), QStringLiteral("fox"), QString(), sc1));
    QVERIFY(cache.writeSearchCache(QString(), QStringLiteral("fox"), QString(), sc2));
    const auto sc = cache.readSearchCache(QString(), QStringLiteral("fox"), QString());
    QVERIFY(sc.has_value());
    QCOMPARE(sc->etag, QStringLiteral("\"e2\""));
  }

  void testStorageCorruptBackupAndCredentialsIntent() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    // Corrupt settings.json must be backed up to .damaged-*
    const QString settingsPath = QDir(dir.path()).filePath(QStringLiteral("settings.json"));
    {
      QFile f(settingsPath);
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("{invalid json");
    }
    const auto loaded = loadSettings(dir.path());
    QVERIFY(!loaded.issue.isEmpty());
    QVERIFY(loaded.writable);
    const QStringList backups = QDir(dir.path()).entryList({QStringLiteral("settings.json.damaged-*")}, QDir::Files);
    QCOMPARE(backups.size(), 1);

    // Valid round-trip
    Settings s;
    s.columns = 10;
    s.gridStyle = GridStyle::Masonry;
    s.rating = RatingFilter::Safe;
    s.history = {QStringLiteral("fox")};
    QVERIFY(saveSettings(dir.path(), s, true));
    const auto reloaded = loadSettings(dir.path());
    QVERIFY(reloaded.issue.isEmpty());
    QCOMPARE(reloaded.value.columns, 10);
    QCOMPARE(reloaded.value.gridStyle, GridStyle::Masonry);
    QCOMPARE(reloaded.value.rating, RatingFilter::Safe);

    // Native preferences live outside settings.json, round-trip, and preserve corrupt originals.
    QVERIFY(!settingsToJson(s).contains(QStringLiteral("blacklistPaused")));
    QVERIFY(!loadUiPreferences(dir.path()).value.blacklistPaused);
    QVERIFY(saveUiPreferences(dir.path(), UiPreferences{true}, true));
    QVERIFY(loadUiPreferences(dir.path()).value.blacklistPaused);
    {
      QFile f(QDir(dir.path()).filePath(QStringLiteral("preferences.json")));
      QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
      f.write("{\"blacklistPaused\":\"yes\"}");
    }
    const auto badPrefs = loadUiPreferences(dir.path());
    QVERIFY(!badPrefs.issue.isEmpty());
    QVERIFY(!badPrefs.value.blacklistPaused);
    QCOMPARE(QDir(dir.path()).entryList({QStringLiteral("preferences.json.damaged-*")}, QDir::Files).size(), 1);

    // CredentialStore stale-intent guard blocks late commit
    CredentialStore store(dir.path(), CredentialStore::Backend::FileOnly);
    QVERIFY(!store.save({QStringLiteral("alice"), QStringLiteral("secret")}, []() { return false; }));
    QVERIFY(!store.load().has_value());
    QVERIFY(store.save({QStringLiteral("alice"), QStringLiteral("secret")}, []() { return true; }));
    const auto creds = store.load();
    QVERIFY(creds.has_value());
    QCOMPARE(creds->username, QStringLiteral("alice"));
    QCOMPARE(creds->apiKey, QStringLiteral("secret"));
  }

  void testE621ClientEtagRetryAndStaleAuth() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CacheStorage cache(dir.path());

    int postsHits = 0;
    int voteHits = 0;
    MockHttpServer server([&](const MockHttpServer::Request &req) -> MockHttpServer::Response {
      if (req.path.startsWith("/posts.json")) {
        ++postsHits;
        if (postsHits == 1) {
          return {200, "OK", {{"ETag", "\"etag-1\""}}, makePostsJson(3, 500)};
        }
        if (req.headers.value("if-none-match") == "\"etag-1\"") {
          return {304, "Not Modified", {}, {}};
        }
        // Return 503 once, then 200 on retry
        if (postsHits == 3) {
          return {503, "Service Unavailable", {{"Retry-After", "0"}}, "busy"};
        }
        return {200, "OK", {}, makePostsJson(2, 600)};
      }
      if (req.path.startsWith("/posts/500/votes.json")) {
        ++voteHits;
        return {200, "OK", {}, R"({"our_score":0})"};
      }
      if (req.path == "/posts/500.json") {
        return {200, "OK", {}, R"({"post":{"id":500,"vote":1,"is_favorited":true}})"};
      }
      if (req.path == "/favorites/500.json" && req.method == "DELETE") {
        return {500, "Server Error", {}, "error code 40404"};
      }
      return {404, "Not Found", {}, {}};
    });

    E621Client client(&cache);
    NetworkPolicy policy;
    policy.apiBaseOverride = server.baseUrl();
    policy.mediaBaseOverride = server.baseUrl();
    client.setNetworkPolicy(policy);
    client.setRateIntervalMs(5);

    auto runSearch = [&](bool refresh) {
      QEventLoop loop;
      std::optional<SearchPage> out;
      QString err;
      client.search(QStringLiteral("fox"), QString(), refresh, false, [&](std::optional<SearchPage> p, const QString &e) {
        out = std::move(p);
        err = e;
        loop.quit();
      });
      loop.exec();
      return std::pair{out, err};
    };

    // 1st search caches snapshot + ETag
    auto [p1, e1] = runSearch(false);
    QVERIFY2(e1.isEmpty(), qPrintable(e1));
    QVERIFY(p1.has_value());
    QCOMPARE(p1->posts.size(), 3);
    QVERIFY(!p1->fromCache);

    // 2nd guest search sends If-None-Match -> 304 -> served from cache!
    auto [p2, e2] = runSearch(false);
    QVERIFY2(e2.isEmpty(), qPrintable(e2));
    QVERIFY(p2.has_value());
    QVERIFY(p2->fromCache);
    QCOMPARE(p2->snapshotKey, p1->snapshotKey);

    // 3rd search with refresh=true hits 503 then retries to 200
    auto [p3, e3] = runSearch(true);
    QVERIFY2(e3.isEmpty(), qPrintable(e3));
    QVERIFY(p3.has_value());
    QCOMPARE(p3->posts.size(), 2);

    // Upvote with our_score==0 confirms via /posts/500.json
    client.setCredentials({QStringLiteral("tester"), QStringLiteral("apikey")});
    {
      QEventLoop loop;
      QString err;
      client.upvote(500, [&](const QString &e) { err = e; loop.quit(); });
      loop.exec();
      QVERIFY2(err.isEmpty(), qPrintable(err));
    }

    // Bug #6 fix: HTTP 500 with body containing "404" must NOT succeed on unfavorite!
    {
      QEventLoop loop;
      QString err;
      client.favorite(500, false, [&](const QString &e) { err = e; loop.quit(); });
      loop.exec();
      QVERIFY(!err.isEmpty());
    }

    // Stale auth cancels queued authenticated request
    client.setRateIntervalMs(50);
    {
      QEventLoop loop;
      QString err;
      client.upvote(500, [&](const QString &e) { err = e; loop.quit(); });
      client.invalidateCredentials();
      loop.exec();
      QVERIFY(err.contains(QLatin1String("Account changed")));
    }
  }

  void testDownloadManagerRemoveFinished() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    CacheStorage cache(dir.path());
    E621Client api(&cache);
    DownloadManager dm(&api, []() { return QString(); });
    QVector<DownloadJob> jobs(3);
    jobs[0].id = QStringLiteral("a");
    jobs[0].postId = 1;
    jobs[0].status = DownloadStatus::Failed;
    jobs[1].id = QStringLiteral("b");
    jobs[1].postId = 2;
    jobs[1].status = DownloadStatus::Running;
    jobs[2].id = QStringLiteral("c");
    jobs[2].postId = 3;
    jobs[2].status = DownloadStatus::Complete;
    dm.setInitialJobs(jobs);
    QVERIFY(!dm.removeFinished(QStringLiteral("b")));
    QVERIFY(dm.removeFinished(QStringLiteral("a")));
    QVERIFY(!dm.removeFinished(QStringLiteral("a")));
    QCOMPARE(dm.clearFinished(), 1);
    QCOMPARE(dm.jobs().size(), 1);
    QCOMPARE(dm.jobs().first().id, QStringLiteral("b"));
  }

  void testDownloadManagerVerificationAndCombined() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dlDir = QDir(dir.path()).filePath(QStringLiteral("downloads"));
    QDir().mkpath(dlDir);

    const QByteArray payload("fake-png-media-payload-1234567890");
    const QString md5Hex = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Md5).toHex());

    MockHttpServer server([&](const MockHttpServer::Request &req) -> MockHttpServer::Response {
      if (req.path == "/posts/777.json") {
        QJsonObject detail{
            {QStringLiteral("id"), 777},
            {QStringLiteral("file"), QJsonObject{
                {QStringLiteral("url"), server.baseUrl().toString() + QStringLiteral("/data/ab/cd/777.png")},
                {QStringLiteral("ext"), QStringLiteral("png")},
                {QStringLiteral("size"), int(payload.size())},
                {QStringLiteral("md5"), md5Hex},
            }},
            {QStringLiteral("tags"), QJsonObject{{QStringLiteral("species"), QJsonArray{QStringLiteral("fox")}}}},
            {QStringLiteral("uploader_name"), QStringLiteral("NiceUploader")},
        };
        return {200, "OK", {}, QJsonDocument(QJsonObject{{QStringLiteral("post"), detail}}).toJson(QJsonDocument::Compact)};
      }
      if (req.path == "/data/ab/cd/777.png") {
        return {200, "OK", {{"Content-Type", "image/png"}}, payload};
      }
      if (req.path.startsWith("/posts/777/votes.json")) {
        return {200, "OK", {}, R"({"our_score":1})"};
      }
      if (req.path == "/favorites.json" && req.method == "POST") {
        return {201, "Created", {}, R"({"post":{"id":777}})"};
      }
      return {404, "Not Found", {}, {}};
    });

    CacheStorage cache(dir.path());
    E621Client api(&cache);
    NetworkPolicy policy;
    policy.apiBaseOverride = server.baseUrl();
    policy.mediaBaseOverride = server.baseUrl();
    api.setNetworkPolicy(policy);
    api.setRateIntervalMs(5);
    api.setCredentials({QStringLiteral("alice"), QStringLiteral("key")});

    QString acctToken = QStringLiteral("1:42");
    DownloadManager dm(&api, [&]() { return acctToken; });

    QEventLoop loop;
    DownloadJob finalJob;
    bool reactionEmitted = false;
    connect(&dm, &DownloadManager::jobReactionApplied, this, [&](qint64 pid, qint64 rev, bool up, bool fav) {
      if (pid == 777 && rev == 1 && up && fav) reactionEmitted = true;
    });
    connect(&dm, &DownloadManager::jobUpdated, this, [&](const DownloadJob &job) {
      if (!job.isActive()) {
        finalJob = job;
        loop.quit();
      }
    });

    const QString id = dm.enqueue(777, dlDir, true, 1);
    QVERIFY(!id.isEmpty());
    loop.exec();

    QCOMPARE(finalJob.status, DownloadStatus::Complete);
    QVERIFY(reactionEmitted);
    QVERIFY(finalJob.result.contains(QStringLiteral("Downloaded")));
    QVERIFY(finalJob.result.contains(QStringLiteral("Upvoted")));
    QVERIFY(finalJob.result.contains(QStringLiteral("Favorited")));

    // Bug #1 fix: filename must use uploader_name ("NiceUploader") instead of "unknown"!
    const QString expectedFile = QDir(dlDir).filePath(QStringLiteral("NiceUploader_fox_e621_777.png"));
    QVERIFY2(QFile::exists(expectedFile), qPrintable(expectedFile));

    // Re-downloading same post detects verified existing file -> "Already saved"
    QEventLoop loop2;
    DownloadJob dupJob;
    auto conn = connect(&dm, &DownloadManager::jobUpdated, this, [&](const DownloadJob &job) {
      if (job.id != id && !job.isActive()) {
        dupJob = job;
        loop2.quit();
      }
    });
    dm.enqueue(777, dlDir, false, 1);
    loop2.exec();
    disconnect(conn);
    QCOMPARE(dupJob.status, DownloadStatus::Complete);
    QVERIFY(dupJob.result.contains(QStringLiteral("Already saved")));
  }

  void testRound2SecurityAndSearchRegressions() {
    // 1. Blacklist glob matcher must resist pathological ReDoS patterns & handle Unicode whitespace
    {
      QVector<BlacklistRule> rules;
      rules.push_back({QStringLiteral("*a*a*a*a*a*a*a*a*a*a*a*a*b"), true});
      rules.push_back({QStringLiteral("***fox***\u00A0wolf"), true});
      const CompiledBlacklist cb = CompiledBlacklist::compile(rules);

      Post redosPost;
      redosPost.id = 1;
      redosPost.tags = QString(120, QLatin1Char('a'));
      QElapsedTimer t;
      t.start();
      QVERIFY(cb.isAllowed(redosPost));
      QVERIFY2(t.elapsed() < 50, "Blacklist glob matching took too long (ReDoS regression)");

      Post nbspMatch;
      nbspMatch.id = 2;
      nbspMatch.tags = QStringLiteral("red_fox_tail wolf");
      QVERIFY(!cb.isAllowed(nbspMatch));
    }

    // 2. Long queries must stay <= 500 chars WITHOUT silently dropping rating:s
    {
      const QString longDraft = QString(495, QLatin1Char('a'));
      const QString composed = composeSearchQuery(longDraft, RatingFilter::Safe);
      QVERIFY(composed.size() <= 500);
      QVERIFY(composed.contains(QLatin1String("rating:s")));

      const QString multiToken = QStringLiteral("fox ") + QString(495, QLatin1Char('b'));
      const QString composedAll = composeSearchQuery(multiToken, RatingFilter::All);
      QVERIFY(composedAll.size() <= 500);
    }

    // 3. ~fav: / ~votedup: count as reacted queries; cursor rejects trailing newline
    QVERIFY(requestsReactedPosts(QStringLiteral("~fav:alice")));
    QVERIFY(requestsReactedPosts(QStringLiteral("~votedup:alice")));
    QVERIFY(!requestsReactedPosts(QStringLiteral("-fav:alice")));
    QVERIFY(isValidCursor(QStringLiteral("b12345")));
    QVERIFY(!isValidCursor(QStringLiteral("b12345\n")));

    // 4. markWatchedTagAllRead preserves seen IDs above the new checkpoint
    {
      WatchedTag w;
      w.name = QStringLiteral("fox");
      w.checkpoint = 100;
      w.unseen = {110, 120};
      w.seen = {105, 130, 140};
      markWatchedTagAllRead(w);
      QCOMPARE(w.checkpoint, 120);
      QVERIFY(w.unseen.isEmpty());
      QCOMPARE(w.seen, QVector<qint64>({130, 140}));
    }

    // 5. loadSearchSession treats top-level JSON null as empty session (never .damaged-*)
    {
      QTemporaryDir dir;
      QVERIFY(dir.isValid());
      QFile f(QDir(dir.path()).filePath(QStringLiteral("session.json")));
      QVERIFY(f.open(QIODevice::WriteOnly));
      f.write("null");
      f.close();
      auto res = loadSearchSession(dir.path());
      QVERIFY(!res.value.has_value());
      QVERIFY(res.writable);
      QVERIFY2(res.issue.isEmpty(), qPrintable(res.issue));
      const QStringList damaged = QDir(dir.path()).entryList({QStringLiteral("session.json.damaged-*")});
      QVERIFY(damaged.isEmpty());
    }

    // 6. E621Client percent-encodes '+' as %2B in query params and blacklist form bodies
    {
      QString capturedSearchPath;
      QByteArray capturedPatchBody;
      MockHttpServer server([&](const MockHttpServer::Request &req) -> MockHttpServer::Response {
        if (req.path.startsWith("/posts.json")) {
          capturedSearchPath = req.path;
          return {200, "OK", {}, "[]"};
        }
        if (req.path == "/users/42.json" && req.method == "PATCH") {
          capturedPatchBody = req.body;
          return {200, "OK", {}, R"({"id":42,"name":"alice","blacklisted_tags":"c++\na+b"})"};
        }
        return {404, "Not Found", {}, {}};
      });
      QTemporaryDir dir;
      QVERIFY(dir.isValid());
      CacheStorage cache(dir.path());
      E621Client client(&cache);
      NetworkPolicy policy;
      policy.apiBaseOverride = server.baseUrl();
      policy.mediaBaseOverride = server.baseUrl();
      client.setNetworkPolicy(policy);
      client.setRateIntervalMs(5);
      client.setCredentials({QStringLiteral("alice"), QStringLiteral("key")});

      {
        QEventLoop loop;
        QString err;
        client.search(QStringLiteral("c++ rating:s"), QString(), true, false,
                      [&](std::optional<SearchPage>, const QString &e) {
                        err = e;
                        loop.quit();
                      });
        loop.exec();
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY2(capturedSearchPath.contains(QLatin1String("%2B%2B")), qPrintable(capturedSearchPath));
      }
      {
        QEventLoop loop;
        QString err;
        client.updateBlacklist(42, QStringLiteral("c++\na+b"), [&](std::optional<Profile>, const QString &e) {
          err = e;
          loop.quit();
        });
        loop.exec();
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QVERIFY2(capturedPatchBody.contains("c%2B%2B") && capturedPatchBody.contains("a%2Bb"),
                 capturedPatchBody.constData());
      }
    }
  }

  void testRound3Regressions() {
    // 1. Search cache isolates anonymous guest from an e621 account literally named "guest"
    {
      QTemporaryDir dir;
      QVERIFY(dir.isValid());
      CacheStorage cache(dir.path());
      const QString anonSnap = cache.writeSnapshot(QByteArrayLiteral(R"([{"id":1}])"));
      const QString userSnap = cache.writeSnapshot(QByteArrayLiteral(R"([{"id":2}])"));
      QVERIFY(cache.writeSearchCache(QString(), QStringLiteral("fox"), QString(), {anonSnap, QStringLiteral("\"a\""), 1}));
      QVERIFY(cache.writeSearchCache(QStringLiteral("Guest"), QStringLiteral("fox"), QString(), {userSnap, QStringLiteral("\"b\""), 1}));
      auto rAnon = cache.readSearchCache(QString(), QStringLiteral("fox"), QString());
      auto rUser = cache.readSearchCache(QStringLiteral("guest"), QStringLiteral("fox"), QString());
      QVERIFY(rAnon.has_value() && rUser.has_value());
      QCOMPARE(rAnon->snapshotKey, anonSnap);
      QCOMPARE(rUser->snapshotKey, userSnap);
      QVERIFY(rAnon->snapshotKey != rUser->snapshotKey);
    }

    // 2. downloads.json with >400 queued entries loads cleanly without .damaged-* backup
    {
      QTemporaryDir dir;
      QVERIFY(dir.isValid());
      QVector<DownloadJob> many;
      many.reserve(450);
      for (int i = 0; i < 450; ++i) {
        DownloadJob j;
        j.id = QStringLiteral("job-%1").arg(i);
        j.postId = i + 1;
        j.status = DownloadStatus::Waiting;
        many.push_back(j);
      }
      QVERIFY(saveDownloads(dir.path(), many, true));
      auto loaded = loadDownloads(dir.path());
      QVERIFY(loaded.writable);
      QVERIFY2(loaded.issue.isEmpty(), qPrintable(loaded.issue));
      QCOMPARE(loaded.value.size(), kMaxFinishedDownloads);
      QVERIFY(QDir(dir.path()).entryList({QStringLiteral("downloads.json.damaged-*")}).isEmpty());
    }

    // 3. parseMetric rejects +inf overflow after unit scaling (e.g. filesize:<=1e305mb)
    {
      const CompiledBlacklist cb = CompiledBlacklist::compile({{QStringLiteral("filesize:<=1e305mb"), true}});
      Post p;
      p.id = 10;
      p.size = 1024;
      QVERIFY(cb.isAllowed(p));
    }

    // 4. clampQueryCleanly keeps intact token on exact whitespace boundary; empty/invalid rating: does not bypass Safe
    {
      const QString boundary = QStringLiteral("fox ") + QString(487, QLatin1Char('a')) + QStringLiteral(" wolf");
      const QString safe = composeSearchQuery(boundary, RatingFilter::Safe);
      QCOMPARE(safe, QStringLiteral("fox ") + QString(487, QLatin1Char('a')) + QStringLiteral(" rating:s"));
      QCOMPARE(composeSearchQuery(QStringLiteral("fox rating:"), RatingFilter::Safe),
               QStringLiteral("fox rating: rating:s"));
      QCOMPARE(composeSearchQuery(QStringLiteral("fox rating:bogus"), RatingFilter::Safe),
               QStringLiteral("fox rating:bogus rating:s"));
    }

    // 5. voted:, cursorAfter numeric validation, parsePoolIds Unicode whitespace, markWatchedPostSeen with order:*
    QVERIFY(requestsReactedPosts(QStringLiteral("voted:alice")));
    QVector<Post> fullPage(kSearchPageSize);
    for (int i = 0; i < fullPage.size(); ++i) fullPage[i].id = 1000 - i;
    QVERIFY(!cursorAfter(QStringLiteral("order:hot"), QStringLiteral("+2"), fullPage).has_value());
    QVERIFY(!cursorAfter(QStringLiteral("order:hot"), QStringLiteral("2\n"), fullPage).has_value());
    QCOMPARE(parsePoolIds(QStringLiteral("123\u00A0456")), QVector<qint64>({123, 456}));
    {
      QVector<WatchedTag> tags = {
          {QStringLiteral("fox order:score"), {}, {}, 100},
          {QStringLiteral("order:hot"), {}, {}, 100},
      };
      Post p;
      p.id = 150;
      p.tags = QStringLiteral("fox solo");
      QVERIFY(markWatchedPostSeen(tags, p));
      QCOMPARE(tags[0].seen, QVector<qint64>({150}));
      QCOMPARE(tags[1].seen, QVector<qint64>({150}));
    }

    // 6. parseRedirectLocation rejects encoded control chars/backslash on primary Location header too
    QVERIFY(!parseRedirectLocation({}, QByteArrayLiteral("https://e621.net/posts%0d%0a.json")).isValid());
    QVERIFY(!parseRedirectLocation({}, QByteArrayLiteral("https://e621.net/data/%5cfoo.png")).isValid());
  }

  void testSignedUpdaterAndRollback() {
    // 1. Deterministic Ed25519 keypair + minisign signing/verification via Monocypher
    uint8_t seed[32];
    for (int i = 0; i < 32; ++i) seed[i] = uint8_t(i + 11);
    uint8_t secret[64], pub[32];
    crypto_ed25519_key_pair(secret, pub, seed);
    const QByteArray keyId("12345678", 8);
    const QString pubLine = QString::fromLatin1((QByteArray("Ed") + keyId + QByteArray(reinterpret_cast<const char *>(pub), 32)).toBase64());

    auto makeSig = [&](const QByteArray &data, const QString &trusted, const QByteArray &alg = "ED",
                       const QByteArray &overrideKeyId = {}) -> QByteArray {
      uint8_t hash[64], sig[64], gsig[64];
      crypto_blake2b(hash, 64, reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));
      crypto_ed25519_sign(sig, secret, hash, 64);
      const QByteArray trustedBytes = trusted.toUtf8();
      const QByteArray globIn = QByteArray(reinterpret_cast<const char *>(sig), 64) + trustedBytes;
      crypto_ed25519_sign(gsig, secret, reinterpret_cast<const uint8_t *>(globIn.constData()), size_t(globIn.size()));
      const QByteArray kid = overrideKeyId.isEmpty() ? keyId : overrideKeyId;
      return QByteArrayLiteral("untrusted comment: test\n") +
             (alg + kid + QByteArray(reinterpret_cast<const char *>(sig), 64)).toBase64() + "\n" +
             QByteArrayLiteral("trusted comment: ") + trustedBytes + "\n" +
             QByteArray(reinterpret_cast<const char *>(gsig), 64).toBase64() + "\n";
    };

    const QByteArray manifest =
        R"({"version":"2.0.0","notes":"ok","platforms":{"darwin-aarch64":{"url":"https://github.com/hikariatama/libfurry/releases/download/v2.0.0/p.tar.gz","sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","size":1234,"kind":"tar.gz"}}})";
    const QByteArray goodSig = makeSig(manifest, QStringLiteral("version:2.0.0"));
    QString err;
    QVERIFY2(update::verifySignature(pubLine, manifest, QString::fromUtf8(goodSig), &err), qPrintable(err));
    QVERIFY(!update::verifySignature(pubLine, manifest + " ", QString::fromUtf8(goodSig)));
    QVERIFY(!update::verifySignature(pubLine, manifest, QString::fromUtf8(makeSig(manifest, QStringLiteral("version:2.0.0"), "Ed"))));
    QVERIFY(!update::verifySignature(pubLine, manifest, QString::fromUtf8(makeSig(manifest, QStringLiteral("version:2.0.0"), "ED", QByteArray("87654321", 8)))));

    // 2. Manifest checks: newer, equal/older, untrusted host
    const auto okRes = update::checkManifest(manifest, goodSig, QStringLiteral("1.0.0"), QStringLiteral("darwin-aarch64"), pubLine);
    QVERIFY2(okRes.ok && okRes.available, qPrintable(okRes.error));
    QCOMPARE(okRes.version, QStringLiteral("2.0.0"));
    QCOMPARE(okRes.size, qint64(1234));

    const auto sameRes = update::checkManifest(manifest, goodSig, QStringLiteral("2.0.0"), QStringLiteral("darwin-aarch64"), pubLine);
    QVERIFY(sameRes.ok && !sameRes.available);

    const QByteArray badHost =
        R"({"version":"2.0.0","platforms":{"darwin-aarch64":{"url":"https://evil.example/p.tar.gz","sha256":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","size":1234,"kind":"tar.gz"}}})";
    const auto badHostRes = update::checkManifest(badHost, makeSig(badHost, QStringLiteral("version:2.0.0")),
                                                  QStringLiteral("1.0.0"), QStringLiteral("darwin-aarch64"), pubLine);
    QVERIFY(!badHostRes.ok);

    // 3. Safe tar.gz unpacker accepts normal files and rejects path traversal
    auto writeTarGz = [](const QString &outPath, const QString &entryName, const QByteArray &content) {
      QByteArray tar;
      char hdr[512]{};
      const QByteArray nameUtf8 = entryName.toUtf8();
      std::memcpy(hdr, nameUtf8.constData(), std::min<size_t>(size_t(nameUtf8.size()), 99));
      std::snprintf(hdr + 100, 8, "%07o", 0644);
      std::snprintf(hdr + 108, 8, "%07o", 0);
      std::snprintf(hdr + 116, 8, "%07o", 0);
      std::snprintf(hdr + 124, 12, "%011llo", static_cast<unsigned long long>(content.size()));
      std::snprintf(hdr + 136, 12, "%011o", 0);
      std::memset(hdr + 148, ' ', 8);
      hdr[156] = '0';
      std::memcpy(hdr + 257, "ustar", 6);
      unsigned sum = 0;
      for (int i = 0; i < 512; ++i) sum += static_cast<unsigned char>(hdr[i]);
      std::snprintf(hdr + 148, 7, "%06o", sum);
      tar.append(hdr, 512);
      tar.append(content);
      const qsizetype rem = content.size() % 512;
      if (rem != 0) tar.append(512 - rem, '\0');
      tar.append(1024, '\0');

      gzFile gz = gzopen(QFile::encodeName(outPath).constData(), "wb");
      QVERIFY(gz != nullptr);
      QCOMPARE(gzwrite(gz, tar.constData(), unsigned(tar.size())), int(tar.size()));
      QCOMPARE(gzclose(gz), Z_OK);
    };

    QTemporaryDir tmp;
    QVERIFY(tmp.isValid());
    const QString goodArchive = tmp.filePath(QStringLiteral("good.tar.gz"));
    const QString badArchive = tmp.filePath(QStringLiteral("evil.tar.gz"));
    writeTarGz(goodArchive, QStringLiteral("sub/hello.txt"), QByteArrayLiteral("hello-v2"));
    writeTarGz(badArchive, QStringLiteral("../escape.txt"), QByteArrayLiteral("nope"));

    const QString unpackOk = tmp.filePath(QStringLiteral("out-ok"));
    QDir().mkpath(unpackOk);
    QVERIFY2(update::unpackTarGz(goodArchive, unpackOk, &err), qPrintable(err));
    QFile f(QDir(unpackOk).filePath(QStringLiteral("sub/hello.txt")));
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(f.readAll(), QByteArrayLiteral("hello-v2"));

    const QString unpackBad = tmp.filePath(QStringLiteral("out-bad"));
    QDir().mkpath(unpackBad);
    QVERIFY(!update::unpackTarGz(badArchive, unpackBad, &err));
    QVERIFY(!QFile::exists(tmp.filePath(QStringLiteral("escape.txt"))));

    // 4. End-to-end standalone helper swap + health check + automatic rollback (POSIX shell scripts)
#if !defined(Q_OS_WIN) && defined(LIBFURRY_UPDATE_HELPER_PATH)
    const QString helperBin = QString::fromUtf8(LIBFURRY_UPDATE_HELPER_PATH);
    QVERIFY2(QFileInfo(helperBin).isExecutable(), qPrintable(helperBin));
    {
      // Verify --version output
      QProcess vp;
      vp.start(helperBin, {QStringLiteral("--version")});
      QVERIFY(vp.waitForFinished(5000));
      QCOMPARE(vp.exitCode(), 0);
      QCOMPARE(QString::fromUtf8(vp.readAllStandardOutput()).trimmed(), update::currentVersion());
    }
    auto makeScript = [](const QString &path, const QByteArray &body) {
      QDir().mkpath(QFileInfo(path).path());
      QFile sf(path);
      QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
      QCOMPARE(sf.write(body), body.size());
      sf.close();
      QVERIFY(sf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
    };

    // 4a. Successful update: new install writes healthFile -> status "updated"
    {
      const QString base = tmp.filePath(QStringLiteral("swap-ok"));
      const QString inst = base + QStringLiteral("/app");
      const QString staged = base + QStringLiteral("/.app.update-new");
      const QString backup = base + QStringLiteral("/.app.update-old");
      const QString health = base + QStringLiteral("/health");
      const QString result = base + QStringLiteral("/result.json");
      const QString plan = base + QStringLiteral("/plan.json");
      makeScript(inst + QStringLiteral("/run.sh"), "#!/bin/sh\necho v1\n");
      makeScript(staged + QStringLiteral("/run.sh"),
                 QByteArrayLiteral("#!/bin/sh\necho ok > \"") + health.toUtf8() + QByteArrayLiteral("\"\n"));
      QJsonObject po{
          {QStringLiteral("waitPid"), 99999999},
          {QStringLiteral("install"), inst},
          {QStringLiteral("staged"), staged},
          {QStringLiteral("backup"), backup},
          {QStringLiteral("launch"), QJsonArray{inst + QStringLiteral("/run.sh")}},
          {QStringLiteral("healthFile"), health},
          {QStringLiteral("resultFile"), result},
          {QStringLiteral("healthTimeoutSecs"), 5},
      };
      QVERIFY(writeAtomicFile(plan, QJsonDocument(po).toJson(QJsonDocument::Compact), false));
      QProcess hp;
      hp.start(helperBin, {QStringLiteral("--apply-update"), plan});
      QVERIFY(hp.waitForFinished(10000));
      QCOMPARE(hp.exitCode(), 0);
      QFile rf(result);
      QVERIFY(rf.open(QIODevice::ReadOnly));
      QCOMPARE(QJsonDocument::fromJson(rf.readAll()).object().value(QLatin1String("status")).toString(),
               QStringLiteral("updated"));
      QVERIFY(!QFileInfo::exists(backup));
    }

    // 4b. Failed startup: new install exits without healthFile -> helper rolls back to v1!
    {
      const QString base = tmp.filePath(QStringLiteral("swap-rb"));
      const QString inst = base + QStringLiteral("/app");
      const QString staged = base + QStringLiteral("/.app.update-new");
      const QString backup = base + QStringLiteral("/.app.update-old");
      const QString health = base + QStringLiteral("/health");
      const QString marker = base + QStringLiteral("/v1-restarted");
      const QString result = base + QStringLiteral("/result.json");
      const QString plan = base + QStringLiteral("/plan.json");
      makeScript(inst + QStringLiteral("/run.sh"),
                 QByteArrayLiteral("#!/bin/sh\necho v1 > \"") + marker.toUtf8() + QByteArrayLiteral("\"\n"));
      makeScript(staged + QStringLiteral("/run.sh"), "#!/bin/sh\nexit 1\n");
      QJsonObject po{
          {QStringLiteral("waitPid"), 99999999},
          {QStringLiteral("install"), inst},
          {QStringLiteral("staged"), staged},
          {QStringLiteral("backup"), backup},
          {QStringLiteral("launch"), QJsonArray{inst + QStringLiteral("/run.sh")}},
          {QStringLiteral("healthFile"), health},
          {QStringLiteral("resultFile"), result},
          {QStringLiteral("healthTimeoutSecs"), 5},
      };
      QVERIFY(writeAtomicFile(plan, QJsonDocument(po).toJson(QJsonDocument::Compact), false));
      QProcess hp;
      hp.start(helperBin, {QStringLiteral("--apply-update"), plan});
      QVERIFY(hp.waitForFinished(10000));
      QCOMPARE(hp.exitCode(), 0);
      QFile rf(result);
      QVERIFY(rf.open(QIODevice::ReadOnly));
      QCOMPARE(QJsonDocument::fromJson(rf.readAll()).object().value(QLatin1String("status")).toString(),
               QStringLiteral("rolled-back"));
      QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(marker), 3000);
    }
#endif
  }

  void testVideoStreamProxy() {
    QByteArray payload(128 * 1024, '\0');
    for (int i = 0; i < payload.size(); ++i) {
      payload[i] = char((i * 31 + 17) & 0xFF);
    }
    int upstreamHits = 0;

    MockHttpServer srv([&](const MockHttpServer::Request &req) -> MockHttpServer::Response {
      MockHttpServer::Response resp;
      if (req.path == "/data/redir-ok.mp4") {
        resp.status = 302;
        resp.statusText = "Found";
        resp.headers["Location"] = "/data/video.mp4";
        return resp;
      }
      if (req.path == "/data/redir-evil.mp4") {
        resp.status = 302;
        resp.statusText = "Found";
        resp.headers["Location"] = "https://evil.example/data/video.mp4";
        return resp;
      }
      if (req.path == "/data/video.mp4") {
        ++upstreamHits;
        resp.headers["Content-Type"] = "video/mp4";
        resp.headers["Accept-Ranges"] = "bytes";
        const QByteArray range = req.headers.value("range");
        if (range.startsWith("bytes=")) {
          const QByteArray spec = range.mid(6);
          const int dash = spec.indexOf('-');
          const qint64 s = spec.left(dash).toLongLong();
          const QByteArray rStr = spec.mid(dash + 1);
          const qint64 e = rStr.isEmpty() ? (payload.size() - 1) : std::min<qint64>(rStr.toLongLong(), payload.size() - 1);
          if (req.method == "HEAD") {
            resp.status = 200;
            resp.headers["Content-Length"] = QByteArray::number(payload.size());
            return resp;
          }
          resp.status = 206;
          resp.statusText = "Partial Content";
          resp.headers["Content-Range"] = "bytes " + QByteArray::number(s) + "-" + QByteArray::number(e) + "/" +
                                          QByteArray::number(payload.size());
          resp.body = payload.mid(int(s), int(e - s + 1));
          return resp;
        }
        resp.status = 200;
        if (req.method == "HEAD") {
          resp.headers["Content-Length"] = QByteArray::number(payload.size());
        } else {
          resp.body = payload;
        }
        return resp;
      }
      resp.status = 404;
      resp.statusText = "Not Found";
      return resp;
    });

    QNetworkAccessManager nam;
    VideoStreamProxy proxy(&nam);
    NetworkPolicy policy;
    policy.mediaBaseOverride = srv.baseUrl();
    proxy.setNetworkPolicy(policy);

    // Reject disallowed initial URL
    QVERIFY(!proxy.openStream(QUrl(QStringLiteral("https://evil.example/data/x.mp4")), QStringLiteral("mp4")).isValid());

    // Open allowed redirect URL -> resolves to /data/video.mp4
    const QUrl proxyUrl = proxy.openStream(QUrl(srv.baseUrl().toString() + QStringLiteral("/data/redir-ok.mp4")),
                                           QStringLiteral("mp4"));
    QVERIFY(proxyUrl.isValid());
    QCOMPARE(proxyUrl.host(), QStringLiteral("127.0.0.1"));

    auto fetchRaw = [&](const QUrl &u, const QByteArray &method, const QByteArray &rangeHdr, int *statusOut) -> QByteArray {
      QNetworkRequest rq(u);
      if (!rangeHdr.isEmpty()) rq.setRawHeader("Range", rangeHdr);
      QNetworkReply *r = (method == "HEAD") ? nam.head(rq)
                                            : (method == "POST" ? nam.post(rq, QByteArray()) : nam.get(rq));
      QEventLoop el;
      QObject::connect(r, &QNetworkReply::finished, &el, &QEventLoop::quit);
      QTimer::singleShot(5000, &el, &QEventLoop::quit);
      el.exec();
      *statusOut = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
      const QByteArray b = r->readAll();
      r->deleteLater();
      return b;
    };

    // Wrong token -> 404; disallowed method -> 405
    QUrl badUrl = proxyUrl;
    badUrl.setPath(QStringLiteral("/wrongtoken.mp4"));
    int st = 0;
    fetchRaw(badUrl, "GET", {}, &st);
    QCOMPARE(st, 404);
    fetchRaw(proxyUrl, "POST", {}, &st);
    QCOMPARE(st, 405);

    // 1. Out-of-order range fetch (MP4 moov-at-end style: last 16 KiB)
    const qint64 tailStart = payload.size() - 16384;
    const QByteArray tail = fetchRaw(proxyUrl, "GET",
                                     "bytes=" + QByteArray::number(tailStart) + "-" + QByteArray::number(payload.size() - 1),
                                     &st);
    QCOMPARE(st, 206);
    QCOMPARE(tail, payload.mid(int(tailStart), 16384));
    QCOMPARE(proxy.totalBytes(), qint64(payload.size()));
    QCOMPARE(upstreamHits, 1);

    // 2. Fetch first 32 KiB
    const QByteArray head = fetchRaw(proxyUrl, "GET", "bytes=0-32767", &st);
    QCOMPARE(st, 206);
    QCOMPARE(head, payload.mid(0, 32768));
    QCOMPARE(upstreamHits, 2);

    // 3. Re-read cached prefix [0..16383] -> MUST hit local cache with ZERO extra upstream requests!
    const QByteArray cachedSlice = fetchRaw(proxyUrl, "GET", "bytes=0-16383", &st);
    QCOMPARE(st, 206);
    QCOMPARE(cachedSlice, payload.mid(0, 16384));
    QCOMPARE(upstreamHits, 2);

    // 4. Full GET [0..EOF] -> serves cached prefix from disk + fetches uncached middle -> 100% cached!
    const QByteArray full = fetchRaw(proxyUrl, "GET", {}, &st);
    QCOMPARE(st, 200);
    QCOMPARE(full, payload);
    QVERIFY(proxy.isFullyCached());
    QCOMPARE(proxy.bufferedFraction(), 1.0);

    // 5. Looping full GET -> 100% cache hit, ZERO additional upstream requests!
    const int hitsBeforeLoop = upstreamHits;
    const QByteArray looped = fetchRaw(proxyUrl, "GET", {}, &st);
    QCOMPARE(st, 200);
    QCOMPARE(looped, payload);
    QCOMPARE(upstreamHits, hitsBeforeLoop);

    // 6. Disallowed redirect is blocked!
    QString errMsg;
    QObject::connect(&proxy, &VideoStreamProxy::streamError, [&](const QString &m) { errMsg = m; });
    const QUrl evilProxyUrl = proxy.openStream(QUrl(srv.baseUrl().toString() + QStringLiteral("/data/redir-evil.mp4")),
                                               QStringLiteral("mp4"));
    QVERIFY(evilProxyUrl.isValid());
    fetchRaw(evilProxyUrl, "GET", {}, &st);
    QCOMPARE(st, 502);
    QVERIFY(!errMsg.isEmpty());

    // 7. stopStream invalidates token
    proxy.stopStream();
    QVERIFY(!proxy.isActive());
  }

  void testPostDetailV2Parsing() {
    const QByteArray v2Json =
        "{\"id\":6925961,\"created_at\":\"2026-12-13T06:13:44Z\","
        "\"files\":{\"meta\":{\"md5\":\"c0d459\",\"ext\":\"webm\",\"size\":9597079,\"duration\":17.4},"
        "\"original\":{\"width\":2560,\"height\":1920,\"url\":\"https://static1.e621.net/data/v.webm\"},"
        "\"preview\":{\"jpg\":\"https://static1.e621.net/data/preview/v.jpg\",\"webp\":\"https://static1.e621.net/data/preview/v.webp\"},"
        "\"sample\":{\"jpg\":\"https://static1.e621.net/data/sample/v.jpg\"}},"
        "\"uploader_name\":\"PhilosophicalMind\","
        "\"stats\":{\"score\":{\"total\":10},\"fav_count\":8,\"comment_count\":3},"
        "\"pools\":[42],\"sources\":[\"https://example.invalid/vid\"],\"tags\":[\"animated\",\"anthro\"]}";
    const QJsonObject obj = QJsonDocument::fromJson(v2Json).object();
    const PostDetail d = PostDetail::fromJson(obj);
    QCOMPARE(d.id, 6925961LL);
    QCOMPARE(d.fileUrl, QStringLiteral("https://static1.e621.net/data/v.webm"));
    QCOMPARE(d.fileExt, QStringLiteral("webm"));
    QCOMPARE(d.fileSize, 9597079LL);
    QCOMPARE(d.fileMd5, QStringLiteral("c0d459"));
    QCOMPARE(d.sampleUrl, QStringLiteral("https://static1.e621.net/data/sample/v.jpg"));
    QCOMPARE(d.previewUrl, QStringLiteral("https://static1.e621.net/data/preview/v.jpg"));
    QCOMPARE(d.uploader, QStringLiteral("PhilosophicalMind"));
    QCOMPARE(d.score, 10);
    QCOMPARE(d.favCount, 8);
    QCOMPARE(d.commentCount, 3);
    QVERIFY(std::abs(d.duration - 17.4) < 0.01);
    QCOMPARE(d.pools, QVector<qint64>{42});
    QCOMPARE(d.tags.value(QStringLiteral("general")), QStringList({QStringLiteral("animated"), QStringLiteral("anthro")}));
  }

  void testOffMainThreadPersistenceAndDownloadBackpressure() {
    // 1. Stale canCommit aborts atomic persistence writes without clobbering existing files or leaving .tmp files
    {
      QTemporaryDir dir;
      QVERIFY(dir.isValid());
      Settings s1;
      s1.columns = 5;
      QVERIFY(saveSettings(dir.path(), s1, true));

      Settings s2;
      s2.columns = 9;
      QString err;
      QVERIFY(!saveSettings(dir.path(), s2, true, &err, []() { return false; }));
      QCOMPARE(loadSettings(dir.path()).value.columns, 5);
      QVERIFY(QDir(dir.path()).entryList({QStringLiteral("*.tmp")}, QDir::Files | QDir::Hidden).isEmpty());

      UiPreferences p1{false, true};
      QVERIFY(saveUiPreferences(dir.path(), p1, true));
      UiPreferences p2{true, false};
      QVERIFY(!saveUiPreferences(dir.path(), p2, true, &err, []() { return false; }));
      QCOMPARE(loadUiPreferences(dir.path()).value.blacklistPaused, false);
      QCOMPARE(loadUiPreferences(dir.path()).value.autoUpdate, true);
    }

    // 2. Multi-megabyte DownloadManager transfer (>2 MiB backpressure threshold) writes, flushes,
    //    verifies MD5, and finalizes atomically off the main thread, plus cleanupOrphansAsync works.
    {
      QTemporaryDir dir;
      QVERIFY(dir.isValid());
      const QString dlDir = dir.filePath(QStringLiteral("dl"));
      QDir().mkpath(dlDir);

      const QString orphanPath = QDir(dlDir).filePath(
          QStringLiteral(".artist_fox_e621_555.png.01234567-89ab-cdef-0123-456789abcdef.part"));
      {
        QFile f(orphanPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("stale");
        f.close();
      }

      QByteArray payload(3 * 1024 * 1024 + 137, '\0');
      for (int i = 0; i < payload.size(); ++i) payload[i] = char((i * 73 + 19) & 0xFF);
      const QString md5Hex = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Md5).toHex());

      MockHttpServer server([&](const MockHttpServer::Request &req) -> MockHttpServer::Response {
        if (req.path == "/posts/888.json") {
          const QJsonObject detail{
              {QStringLiteral("id"), 888},
              {QStringLiteral("file"), QJsonObject{
                  {QStringLiteral("url"), server.baseUrl().toString() + QStringLiteral("/data/888.bin")},
                  {QStringLiteral("ext"), QStringLiteral("bin")},
                  {QStringLiteral("size"), int(payload.size())},
                  {QStringLiteral("md5"), md5Hex},
              }},
              {QStringLiteral("tags"), QJsonObject{{QStringLiteral("artist"), QJsonArray{QStringLiteral("slowdisk")}}}},
          };
          return {200, "OK", {}, QJsonDocument(QJsonObject{{QStringLiteral("post"), detail}}).toJson(QJsonDocument::Compact)};
        }
        if (req.path == "/data/888.bin") {
          return {200, "OK", {{"Content-Type", "application/octet-stream"}}, payload};
        }
        if (req.path == "/posts/889.json") {
          const QJsonObject detail{
              {QStringLiteral("id"), 889},
              {QStringLiteral("file"), QJsonObject{
                  {QStringLiteral("url"), server.baseUrl().toString() + QStringLiteral("/data/889.bin")},
                  {QStringLiteral("ext"), QStringLiteral("bin")},
                  {QStringLiteral("size"), 16},
                  {QStringLiteral("md5"), QStringLiteral("00000000000000000000000000000000")},
              }},
              {QStringLiteral("tags"), QJsonObject{{QStringLiteral("artist"), QJsonArray{QStringLiteral("badmd5")}}}},
          };
          return {200, "OK", {}, QJsonDocument(QJsonObject{{QStringLiteral("post"), detail}}).toJson(QJsonDocument::Compact)};
        }
        if (req.path == "/data/889.bin") {
          return {200, "OK", {{"Content-Type", "application/octet-stream"}}, QByteArray(16, 'x')};
        }
        return {404, "Not Found", {}, {}};
      });

      CacheStorage cache(dir.path());
      E621Client api(&cache);
      NetworkPolicy policy;
      policy.apiBaseOverride = server.baseUrl();
      policy.mediaBaseOverride = server.baseUrl();
      api.setNetworkPolicy(policy);
      api.setRateIntervalMs(5);

      DownloadManager dm(&api, []() { return QString(); });
      dm.cleanupOrphansAsync(dlDir);
      QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(orphanPath), 3000);

      // 3 MiB valid download
      {
        QEventLoop loop;
        DownloadJob finalJob;
        auto conn = connect(&dm, &DownloadManager::jobUpdated, this, [&](const DownloadJob &job) {
          if (job.postId == 888 && !job.isActive()) {
            finalJob = job;
            loop.quit();
          }
        });
        QVERIFY(!dm.enqueue(888, dlDir, false, 1).isEmpty());
        QTimer::singleShot(15000, &loop, &QEventLoop::quit);
        loop.exec();
        disconnect(conn);
        QCOMPARE(finalJob.status, DownloadStatus::Complete);
        const QString dest = QDir(dlDir).filePath(QStringLiteral("slowdisk_unknown_e621_888.bin"));
        QVERIFY2(QFile::exists(dest), qPrintable(dest));
        QFile f(dest);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), payload);
      }

      // MD5 mismatch removes temp .part file cleanly off-thread
      {
        QEventLoop loop;
        DownloadJob badJob;
        auto conn = connect(&dm, &DownloadManager::jobUpdated, this, [&](const DownloadJob &job) {
          if (job.postId == 889 && !job.isActive()) {
            badJob = job;
            loop.quit();
          }
        });
        QVERIFY(!dm.enqueue(889, dlDir, false, 1).isEmpty());
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        disconnect(conn);
        QCOMPARE(badJob.status, DownloadStatus::Failed);
        QVERIFY(badJob.result.contains(QStringLiteral("MD5 checksum mismatch")));
        const QStringList leftover = QDir(dlDir).entryList({QStringLiteral("*.part")}, QDir::Files | QDir::Hidden);
        QVERIFY2(leftover.isEmpty(), qPrintable(leftover.join(QLatin1Char(','))));
      }
    }
  }
};

QTEST_MAIN(CoreTests)
#include "core_tests.moc"
