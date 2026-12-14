#include "cache_storage.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <vector>

#ifndef Q_OS_WIN
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace libfurry {

CacheStorage::CacheStorage(QString rootDir, ProtectedFn protectedSnapshots, Options options)
    : root_(QDir::cleanPath(QDir(rootDir).absolutePath())),
      protectedFn_(std::move(protectedSnapshots)),
      options_(options) {}

CacheStorage::CacheStorage(QString rootDir, ProtectedFn protectedSnapshots)
    : CacheStorage(std::move(rootDir), std::move(protectedSnapshots), Options{}) {}

QString CacheStorage::searchCacheDir() const {
  return QDir(root_).filePath(QStringLiteral("search-cache"));
}

QString CacheStorage::snapshotDir() const {
  return QDir(root_).filePath(QStringLiteral("page-snapshots"));
}

bool CacheStorage::isValidSha256Hex(const QString &key) {
  if (key.size() != 64) return false;
  for (QChar c : key) {
    const ushort u = c.unicode();
    const bool ok = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'f');
    if (!ok) return false;
  }
  return true;
}

QString CacheStorage::sha256Hex(const QByteArray &data) {
  return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString CacheStorage::searchCachePath(const QString &accountName, const QString &query, const QString &cursor) const {
  // Fix bug #16: sanitize newlines/nulls in query with unambiguous length-prefixed framing.
  // Separate anonymous guest namespace from any e621 account literally named "guest".
  const QString acct = accountName.isEmpty() ? QStringLiteral("guest")
                                             : (QStringLiteral("user:") + accountName.toLower());
  const QByteArray acctUtf8 = acct.toUtf8();
  const QByteArray queryUtf8 = query.toUtf8();
  const QByteArray cursorUtf8 = cursor.toUtf8();
  QByteArray keyInput;
  keyInput.reserve(acctUtf8.size() + queryUtf8.size() + cursorUtf8.size() + 48);
  keyInput.append(QByteArray::number(acctUtf8.size())).append(':').append(acctUtf8).append('|');
  keyInput.append(QByteArray::number(kSearchPageSize)).append('|');
  keyInput.append(QByteArray::number(queryUtf8.size())).append(':').append(queryUtf8).append('|');
  keyInput.append(QByteArray::number(cursorUtf8.size())).append(':').append(cursorUtf8);
  const QString hex = sha256Hex(keyInput);
  return QDir(searchCacheDir()).filePath(hex + QLatin1String(".json"));
}

QString CacheStorage::snapshotPath(const QString &snapshotKey) const {
  return QDir(snapshotDir()).filePath(snapshotKey + QLatin1String(".json"));
}

void CacheStorage::cleanupOrphanTemps() {
  for (const QString &dirPath : {searchCacheDir(), snapshotDir()}) {
    QDir dir(dirPath);
    if (!dir.exists()) continue;
    for (const QFileInfo &fi : dir.entryInfoList(QStringList{QStringLiteral("*.tmp")}, QDir::Files)) {
      QFile::remove(fi.absoluteFilePath());
    }
  }
}

void CacheStorage::ensureIndexed() {
  if (indexed_) return;
  indexed_ = true;
  entries_.clear();
  totalBytes_ = 0;
  std::vector<Entry> discovered;
  for (const QString &sub : {QStringLiteral("search-cache"), QStringLiteral("page-snapshots")}) {
    QDir dir(QDir(root_).filePath(sub));
    if (!dir.exists()) continue;
    const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    for (const QFileInfo &fi : files) {
      if (fi.fileName().endsWith(QLatin1String(".tmp"))) {
        QFile::remove(fi.absoluteFilePath());
        continue;
      }
      if (!fi.fileName().endsWith(QLatin1String(".json"))) continue;
      Entry e;
      e.path = fi.absoluteFilePath();
      e.subdir = sub;
      e.stem = fi.completeBaseName();
      e.size = fi.size();
      e.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
      discovered.push_back(std::move(e));
    }
  }
  // Seed monotonic accessSeq in ascending mtime order so clock jumps never invert LRU order.
  std::sort(discovered.begin(), discovered.end(), [](const Entry &a, const Entry &b) {
    return a.mtimeMs < b.mtimeMs;
  });
  for (Entry &e : discovered) {
    e.accessSeq = ++accessClock_;
    totalBytes_ += e.size;
    entries_.insert(e.path, std::move(e));
  }
}

bool CacheStorage::evictFor(qint64 neededBytes, int neededFiles, const QSet<QString> &protectedKeys,
                            const QString &excludePath, QString *errorOut) {
  // Fix bug #13: allow evicting down to below maxFiles even if initial index exceeded maxFiles!
  if (totalBytes_ + neededBytes <= options_.maxBytes && entries_.size() + neededFiles <= options_.maxFiles) {
    return true;
  }
  std::vector<const Entry *> candidates;
  candidates.reserve(size_t(entries_.size()));
  for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
    if (!excludePath.isEmpty() && it->path == excludePath) continue;
    if (it->subdir == QLatin1String("page-snapshots") && protectedKeys.contains(it->stem)) continue;
    candidates.push_back(&it.value());
  }
  // True LRU eviction by monotonic accessSeq (tie-breaking on mtimeMs).
  std::sort(candidates.begin(), candidates.end(), [](const Entry *a, const Entry *b) {
    if (a->accessSeq != b->accessSeq) return a->accessSeq < b->accessSeq;
    return a->mtimeMs < b->mtimeMs;
  });

  QStringList toRemove;
  qint64 simBytes = totalBytes_;
  int simFiles = entries_.size();
  for (const Entry *e : candidates) {
    if (simBytes + neededBytes <= options_.maxBytes && simFiles + neededFiles <= options_.maxFiles) break;
    toRemove.push_back(e->path);
    simBytes -= e->size;
    --simFiles;
  }
  // Never wipe unprotected entries if the write still cannot fit within limits!
  if (simBytes + neededBytes > options_.maxBytes || simFiles + neededFiles > options_.maxFiles) {
    if (errorOut) *errorOut = QStringLiteral("Cache storage limit exceeded");
    return false;
  }
  for (const QString &p : toRemove) {
    if (QFile::remove(p) || !QFile::exists(p)) {
      auto it = entries_.find(p);
      if (it != entries_.end()) {
        totalBytes_ -= it->size;
        entries_.erase(it);
      }
    }
  }
  if (totalBytes_ + neededBytes > options_.maxBytes || entries_.size() + neededFiles > options_.maxFiles) {
    if (errorOut) *errorOut = QStringLiteral("Cache storage limit exceeded");
    return false;
  }
  return true;
}

bool CacheStorage::writeEntry(const QString &subdir, const QString &stem, const QByteArray &data, QString *errorOut,
                              const QString &extraProtectedSnapshot) {
  if (data.size() > options_.maxEntryBytes) {
    if (errorOut) *errorOut = QStringLiteral("Cache entry exceeds the size limit");
    return false;
  }
  ensureIndexed();

  const QString dirPath = QDir(root_).filePath(subdir);
  if (!dirsReady_) {
    const bool ok1 = QDir().mkpath(searchCacheDir());
    const bool ok2 = QDir().mkpath(snapshotDir());
    if (!ok1 || !ok2) {
      if (errorOut) *errorOut = QStringLiteral("Could not create cache directories");
      return false;
    }
    dirsReady_ = true;
  }
  const QString dest = QDir(dirPath).filePath(stem + QLatin1String(".json"));

  qint64 oldSize = 0;
  int fileDelta = 1;
  if (auto existing = entries_.constFind(dest); existing != entries_.constEnd()) {
    oldSize = existing->size;
    fileDelta = 0;
  }
  const qint64 byteDelta = qint64(data.size()) - oldSize;

  QSet<QString> protectedKeys = protectedFn_ ? protectedFn_() : QSet<QString>{};
  if (!extraProtectedSnapshot.isEmpty()) protectedKeys.insert(extraProtectedSnapshot);
  if (byteDelta > 0 || fileDelta > 0 || entries_.size() > options_.maxFiles || totalBytes_ > options_.maxBytes) {
    if (!evictFor(byteDelta, fileDelta, protectedKeys, dest, errorOut)) {
      return false;
    }
  }

  const QString tmp = dest + QLatin1Char('.') + QUuid::createUuid().toString(QUuid::WithoutBraces) +
                      QLatin1Char('.') + QString::number(++tmpSeq_) + QLatin1String(".tmp");
#ifndef Q_OS_WIN
  const QByteArray tmpNative = QFile::encodeName(tmp);
  const QByteArray destNative = QFile::encodeName(dest);
  int fd = ::open(tmpNative.constData(), O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0) {
    if (errno == ENOENT) dirsReady_ = false;
    if (errorOut) *errorOut = QStringLiteral("Could not open cache temp file");
    return false;
  }
  qint64 written = 0;
  while (written < data.size()) {
    const ssize_t n = ::write(fd, data.constData() + written, size_t(data.size() - written));
    if (n < 0) {
      if (errno == EINTR) continue;
      ::close(fd);
      ::unlink(tmpNative.constData());
      if (errorOut) *errorOut = QStringLiteral("Could not write cache temp file");
      return false;
    }
    written += n;
  }
  if (::close(fd) != 0) {
    ::unlink(tmpNative.constData());
    if (errorOut) *errorOut = QStringLiteral("Could not close cache temp file");
    return false;
  }
  if (::rename(tmpNative.constData(), destNative.constData()) != 0) {
    if (errno == ENOENT) dirsReady_ = false;
    ::unlink(tmpNative.constData());
    if (errorOut) *errorOut = QStringLiteral("Could not finalize cache file");
    return false;
  }
#else
  {
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      if (errorOut) *errorOut = QStringLiteral("Could not open cache temp file: ") + f.errorString();
      return false;
    }
    if (f.write(data) != data.size()) {
      f.close();
      QFile::remove(tmp);
      if (errorOut) *errorOut = QStringLiteral("Could not write cache temp file");
      return false;
    }
  }
  if (QFile::exists(dest)) QFile::remove(dest);
  if (!QFile::rename(tmp, dest)) {
    QFile::remove(tmp);
    if (errorOut) *errorOut = QStringLiteral("Could not finalize cache file");
    return false;
  }
#endif

  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  // Re-lookup after evictFor() so we never dereference an invalidated QHash iterator.
  if (auto prev = entries_.constFind(dest); prev != entries_.constEnd()) {
    totalBytes_ -= prev->size;
  }
  Entry e;
  e.path = dest;
  e.subdir = subdir;
  e.stem = stem;
  e.size = data.size();
  e.mtimeMs = nowMs;
  e.accessSeq = ++accessClock_;
  totalBytes_ += e.size;
  entries_.insert(dest, std::move(e));
  return true;
}

QString CacheStorage::writeSnapshot(const QByteArray &jsonBytes, QString *errorOut) {
  if (jsonBytes.size() > options_.maxEntryBytes) {
    if (errorOut) *errorOut = QStringLiteral("Cache entry exceeds the size limit");
    return {};
  }
  const QString key = sha256Hex(jsonBytes);
  ensureIndexed();
  const QString dest = snapshotPath(key);
  // Content-addressed dedup: only skip rewriting if the on-disk file exists and matches SHA-256.
  auto it = entries_.find(dest);
  if (it != entries_.end() && it->size == jsonBytes.size()) {
    const QFileInfo fi(dest);
    if (fi.exists() && fi.isFile() && fi.size() == jsonBytes.size()) {
      QFile existingFile(dest);
      if (existingFile.open(QIODevice::ReadOnly) && sha256Hex(existingFile.read(jsonBytes.size() + 1)) == key) {
        it->mtimeMs = QDateTime::currentMSecsSinceEpoch();
        it->accessSeq = ++accessClock_;
        return key;
      }
    }
  }
  if (!writeEntry(QStringLiteral("page-snapshots"), key, jsonBytes, errorOut)) return {};
  return key;
}

std::optional<QByteArray> CacheStorage::readSnapshot(const QString &snapshotKey, QString *errorOut) {
  if (!isValidSha256Hex(snapshotKey)) {
    if (errorOut) *errorOut = QStringLiteral("Invalid snapshot key");
    return std::nullopt;
  }
  const QString path = snapshotPath(snapshotKey);
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) {
    if (errorOut) *errorOut = QStringLiteral("Snapshot not found");
    return std::nullopt;
  }
  auto purgeCorrupt = [&]() {
    f.close();
    if ((QFile::remove(path) || !QFile::exists(path)) && indexed_) {
      if (auto it = entries_.find(path); it != entries_.end()) {
        totalBytes_ -= it->size;
        entries_.erase(it);
      }
    }
  };
  if (f.size() > options_.maxEntryBytes) {
    purgeCorrupt();
    if (errorOut) *errorOut = QStringLiteral("Cache entry exceeds the size limit");
    return std::nullopt;
  }
  const QByteArray bytes = f.read(options_.maxEntryBytes + 1);
  if (bytes.size() > options_.maxEntryBytes) {
    purgeCorrupt();
    if (errorOut) *errorOut = QStringLiteral("Cache entry exceeds the size limit");
    return std::nullopt;
  }
  if (sha256Hex(bytes) != snapshotKey) {
    purgeCorrupt();
    if (errorOut) *errorOut = QStringLiteral("Snapshot checksum mismatch");
    return std::nullopt;
  }
  if (indexed_) {
    auto it = entries_.find(path);
    if (it != entries_.end()) {
      it->accessSeq = ++accessClock_;
      it->mtimeMs = QDateTime::currentMSecsSinceEpoch();
    }
  }
  return bytes;
}

bool CacheStorage::writeSearchCache(const QString &accountName, const QString &query, const QString &cursor,
                                    const SearchCacheEntry &entry, QString *errorOut) {
  if (!isValidSha256Hex(entry.snapshotKey)) {
    if (errorOut) *errorOut = QStringLiteral("Invalid snapshot key");
    return false;
  }
  const QString fullPath = searchCachePath(accountName, query, cursor);
  const QString stem = QFileInfo(fullPath).completeBaseName();
  // Store lightweight reference to snapshotKey instead of duplicating the full 160-post JSON array!
  QJsonObject obj;
  obj.insert(QStringLiteral("snapshotKey"), entry.snapshotKey);
  if (!entry.etag.isEmpty()) obj.insert(QStringLiteral("etag"), entry.etag);
  obj.insert(QStringLiteral("savedAt"), double(entry.savedAtMs));
  const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
  // Protect the referenced snapshot from immediate self-eviction during this write.
  return writeEntry(QStringLiteral("search-cache"), stem, payload, errorOut, entry.snapshotKey);
}

std::optional<CacheStorage::SearchCacheEntry> CacheStorage::readSearchCache(
    const QString &accountName, const QString &query, const QString &cursor) {
  const QString fullPath = searchCachePath(accountName, query, cursor);
  QFile f(fullPath);
  if (!f.open(QIODevice::ReadOnly)) return std::nullopt;
  if (f.size() > options_.maxEntryBytes) return std::nullopt;
  const QByteArray raw = f.read(options_.maxEntryBytes + 1);
  if (raw.size() > options_.maxEntryBytes) return std::nullopt;
  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
  if (err.error != QJsonParseError::NoError || !doc.isObject()) return std::nullopt;
  const QJsonObject obj = doc.object();
  const QString key = obj.value(QStringLiteral("snapshotKey")).toString();
  // Fix bug #16: validate snapshotKey format strictly before touching filesystem.
  if (!isValidSha256Hex(key)) return std::nullopt;
  if (!QFile::exists(snapshotPath(key))) return std::nullopt;
  SearchCacheEntry out;
  out.snapshotKey = key;
  out.etag = obj.value(QStringLiteral("etag")).toString();
  const double savedAt = obj.value(QStringLiteral("savedAt")).toDouble(0.0);
  out.savedAtMs = (std::isfinite(savedAt) && savedAt >= 0.0 && savedAt <= 9007199254740991.0) ? qint64(savedAt) : 0;
  if (indexed_) {
    auto it = entries_.find(fullPath);
    if (it != entries_.end()) {
      it->accessSeq = ++accessClock_;
      it->mtimeMs = QDateTime::currentMSecsSinceEpoch();
    }
  }
  return out;
}

void CacheStorage::prune(qint64 searchMaxBytes, qint64 snapshotMaxBytes, qint64 maxAgeMs, qint64 snapshotMinAgeMs) {
  ensureIndexed();
  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  const QSet<QString> protectedKeys = protectedFn_ ? protectedFn_() : QSet<QString>{};

  auto pruneSubdir = [&](const QString &sub, qint64 maxBytes, bool respectProtected, qint64 minAgeForSizeEvict) {
    std::vector<const Entry *> items;
    qint64 subBytes = 0;
    for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
      if (it->subdir != sub) continue;
      subBytes += it->size;
      if (respectProtected && protectedKeys.contains(it->stem)) continue;
      items.push_back(&it.value());
    }
    std::sort(items.begin(), items.end(), [](const Entry *a, const Entry *b) {
      if (a->mtimeMs != b->mtimeMs) return a->mtimeMs < b->mtimeMs;
      return a->accessSeq < b->accessSeq;
    });
    QStringList removePaths;
    for (const Entry *e : items) {
      const qint64 age = nowMs - e->mtimeMs;
      const bool tooOld = age > maxAgeMs;
      const bool overBudget = subBytes > maxBytes && age >= minAgeForSizeEvict;
      if (!tooOld && !overBudget) continue;
      removePaths.push_back(e->path);
      subBytes -= e->size;
    }
    for (const QString &p : removePaths) {
      if (QFile::remove(p) || !QFile::exists(p)) {
        auto it = entries_.find(p);
        if (it != entries_.end()) {
          totalBytes_ -= it->size;
          entries_.erase(it);
        }
      }
    }
  };

  pruneSubdir(QStringLiteral("search-cache"), searchMaxBytes, false, 0);
  pruneSubdir(QStringLiteral("page-snapshots"), snapshotMaxBytes, true, snapshotMinAgeMs);
}

}  // namespace libfurry
