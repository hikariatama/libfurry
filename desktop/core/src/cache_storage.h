#pragma once

#include "types.h"
#include <QByteArray>
#include <QHash>
#include <QSet>
#include <QString>
#include <functional>
#include <optional>
#include <vector>

namespace libfurry {

// O(1) incremental byte-tracked LRU cache storage with single-owner directory index.
// Fixes Electron/JS perf bottlenecks #1 (unbounded Promise.all stat), #2 (O(N) scan per write + full re-stat on prune),
// #3 (double writing posts[] in search-cache), and bugs #13 (maxFiles deadlock) & #14 (prune vs write race).
class CacheStorage {
public:
  struct Options {
    qint64 maxBytes = 40LL * 1024 * 1024 * 1024;
    int maxFiles = 100000;
    qint64 maxEntryBytes = kApiBodyBytes + 1024 * 1024;
  };

  using ProtectedFn = std::function<QSet<QString>()>;

  CacheStorage(QString rootDir, ProtectedFn protectedSnapshots, Options options);
  explicit CacheStorage(QString rootDir, ProtectedFn protectedSnapshots = nullptr);

  QString searchCacheDir() const;
  QString snapshotDir() const;
  QString searchCachePath(const QString &accountName, const QString &query, const QString &cursor) const;
  QString snapshotPath(const QString &snapshotKey) const;

  static bool isValidSha256Hex(const QString &key);
  static QString sha256Hex(const QByteArray &data);

  // Content-addressed snapshot save/load with SHA-256 verification.
  // Returns snapshotKey on success, empty string on error (fills errorOut).
  QString writeSnapshot(const QByteArray &jsonBytes, QString *errorOut = nullptr);
  std::optional<QByteArray> readSnapshot(const QString &snapshotKey, QString *errorOut = nullptr);

  // Lightweight search-cache entry referencing snapshotKey (no duplicate posts[] serialization!).
  struct SearchCacheEntry {
    QString snapshotKey;
    QString etag;
    qint64 savedAtMs = 0;
  };

  bool writeSearchCache(const QString &accountName, const QString &query, const QString &cursor,
                        const SearchCacheEntry &entry, QString *errorOut = nullptr);
  std::optional<SearchCacheEntry> readSearchCache(const QString &accountName, const QString &query,
                                                  const QString &cursor);

  // Safe pruning on the same index (no re-stat storm, no race with writes).
  void prune(qint64 searchMaxBytes = 512LL * 1024 * 1024,
             qint64 snapshotMaxBytes = 1024LL * 1024 * 1024,
             qint64 maxAgeMs = 30LL * 24 * 3600 * 1000,
             qint64 snapshotMinAgeMs = 7LL * 24 * 3600 * 1000);

  // Cleans orphaned *.tmp files from previous crashes (fixes bug #19).
  void cleanupOrphanTemps();

  qint64 totalBytes() const { return totalBytes_; }
  int totalFiles() const { return entries_.size(); }

private:
  struct Entry {
    QString path;
    QString subdir;  // "search-cache" or "page-snapshots"
    QString stem;    // sha256 hex stem
    qint64 size = 0;
    qint64 mtimeMs = 0;
    qint64 accessSeq = 0;
  };

  void ensureIndexed();
  bool writeEntry(const QString &subdir, const QString &stem, const QByteArray &data, QString *errorOut,
                  const QString &extraProtectedSnapshot = {});
  bool evictFor(qint64 neededBytes, int neededFiles, const QSet<QString> &protectedKeys,
                const QString &excludePath, QString *errorOut);

  QString root_;
  ProtectedFn protectedFn_;
  Options options_;
  bool indexed_ = false;
  bool dirsReady_ = false;
  qint64 totalBytes_ = 0;
  qint64 accessClock_ = 0;
  quint64 tmpSeq_ = 0;
  QHash<QString, Entry> entries_;  // full path -> Entry
};

}  // namespace libfurry
