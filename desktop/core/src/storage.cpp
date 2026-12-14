#include "storage.h"
#include "cache_storage.h"
#include "search_logic.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <cmath>

#ifndef Q_OS_WIN
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace libfurry {

static bool isPositiveSafeInt(const QJsonValue &v, qint64 *out) {
  if (!v.isDouble()) return false;
  const double d = v.toDouble();
  if (!std::isfinite(d) || std::floor(d) != d || d < 1.0 || d > 9007199254740991.0) return false;
  if (out) *out = qint64(d);
  return true;
}

static bool isNonNegativeSafeInt(const QJsonValue &v, qint64 *out) {
  if (!v.isDouble()) return false;
  const double d = v.toDouble();
  if (!std::isfinite(d) || std::floor(d) != d || d < 0.0 || d > 9007199254740991.0) return false;
  if (out) *out = qint64(d);
  return true;
}

bool writeAtomicFile(const QString &filePath, const QByteArray &data, bool privateMode,
                     const std::function<bool()> &canCommit, QString *errorOut) {
  const QFileInfo fi(filePath);
  QDir().mkpath(fi.absolutePath());
  const QString tmp = filePath + QLatin1Char('.') + QUuid::createUuid().toString(QUuid::Id128) + QLatin1String(".tmp");

#ifndef Q_OS_WIN
  const QByteArray tmpNative = QFile::encodeName(tmp);
  const QByteArray destNative = QFile::encodeName(filePath);
  const mode_t mode = privateMode ? 0600 : 0644;
  int fd = ::open(tmpNative.constData(), O_WRONLY | O_CREAT | O_EXCL, mode);
  if (fd < 0) {
    if (errorOut) *errorOut = QString::fromLocal8Bit(std::strerror(errno));
    return false;
  }
  qint64 written = 0;
  while (written < data.size()) {
    const ssize_t n = ::write(fd, data.constData() + written, size_t(data.size() - written));
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errorOut) *errorOut = QString::fromLocal8Bit(std::strerror(errno));
      ::close(fd);
      ::unlink(tmpNative.constData());
      return false;
    }
    written += n;
  }
  if (::fsync(fd) != 0) {
    if (errorOut) *errorOut = QString::fromLocal8Bit(std::strerror(errno));
    ::close(fd);
    ::unlink(tmpNative.constData());
    return false;
  }
  if (::close(fd) != 0) {
    if (errorOut) *errorOut = QString::fromLocal8Bit(std::strerror(errno));
    ::unlink(tmpNative.constData());
    return false;
  }
  // Check intent immediately before atomic rename!
  if (canCommit && !canCommit()) {
    ::unlink(tmpNative.constData());
    if (errorOut) *errorOut = QStringLiteral("Write aborted: stale intent");
    return false;
  }
  if (::rename(tmpNative.constData(), destNative.constData()) != 0) {
    if (errorOut) *errorOut = QString::fromLocal8Bit(std::strerror(errno));
    ::unlink(tmpNative.constData());
    return false;
  }
#ifdef O_DIRECTORY
  const QByteArray dirNative = QFile::encodeName(fi.absolutePath());
  const int dirFd = ::open(dirNative.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dirFd >= 0) {
    ::fsync(dirFd);
    ::close(dirFd);
  }
#endif
  return true;
#else
  {
    QFile f(tmp);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      if (errorOut) *errorOut = f.errorString();
      return false;
    }
    if (privateMode) f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (f.write(data) != data.size() || !f.flush()) {
      f.close();
      QFile::remove(tmp);
      if (errorOut) *errorOut = f.errorString();
      return false;
    }
  }
  if (canCommit && !canCommit()) {
    QFile::remove(tmp);
    if (errorOut) *errorOut = QStringLiteral("Write aborted: stale intent");
    return false;
  }
  const std::wstring tmpW = QDir::toNativeSeparators(tmp).toStdWString();
  const std::wstring dstW = QDir::toNativeSeparators(filePath).toStdWString();
  if (!MoveFileExW(tmpW.c_str(), dstW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    QFile::remove(tmp);
    if (errorOut) *errorOut = QStringLiteral("Could not rename temp file");
    return false;
  }
  return true;
#endif
}

void cleanupOrphanProfileTemps(const QString &profileDir) {
  QDir dir(profileDir);
  if (!dir.exists()) return;
  for (const QFileInfo &fi : dir.entryInfoList(QStringList{QStringLiteral("*.tmp")}, QDir::Files | QDir::Hidden)) {
    QFile::remove(fi.absoluteFilePath());
  }
}

static bool backupCorruptFile(const QString &filePath, const QString &fileName, const QString &reason,
                              QString *issueOut, bool *writableOut) {
  const QString backup = filePath + QStringLiteral(".damaged-") +
                         QString::number(QDateTime::currentMSecsSinceEpoch()) + QLatin1Char('-') +
                         QUuid::createUuid().toString(QUuid::WithoutBraces);
  if (QFile::rename(filePath, backup)) {
    if (issueOut) *issueOut = QStringLiteral("%1: %2. Original file saved to %3").arg(fileName, reason, backup);
    if (writableOut) *writableOut = true;
    return true;
  }
  if (issueOut) *issueOut = QStringLiteral("%1: %2. Could not create a backup").arg(fileName, reason);
  if (writableOut) *writableOut = false;
  return false;
}

static std::optional<QJsonDocument> readBoundedJson(const QString &filePath, qint64 maxBytes,
                                                    bool *missingOut, QString *errorOut, bool allowNull = false) {
  if (missingOut) *missingOut = false;
  QFile f(filePath);
  if (!f.exists()) {
    if (missingOut) *missingOut = true;
    return std::nullopt;
  }
  if (!f.open(QIODevice::ReadOnly)) {
    if (errorOut) *errorOut = f.errorString();
    return std::nullopt;
  }
  if (f.size() > maxBytes) {
    if (errorOut) *errorOut = QStringLiteral("Stored JSON exceeds the size limit");
    return std::nullopt;
  }
  const QByteArray bytes = f.read(maxBytes + 1);
  if (bytes.size() > maxBytes) {
    if (errorOut) *errorOut = QStringLiteral("Stored JSON exceeds the size limit");
    return std::nullopt;
  }
  if (allowNull && bytes.trimmed() == "null") {
    return QJsonDocument();
  }
  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
  if (err.error != QJsonParseError::NoError) {
    if (errorOut) *errorOut = err.errorString();
    return std::nullopt;
  }
  return doc;
}

// --- Settings ---

std::optional<Settings> parseAndValidateSettings(const QJsonValue &root, QString *errorOut) {
  if (!root.isObject()) {
    if (errorOut) *errorOut = QStringLiteral("Settings must be an object");
    return std::nullopt;
  }
  const QJsonObject obj = root.toObject();
  static const QSet<QString> kAllowedKeys{
      QStringLiteral("columns"), QStringLiteral("gridStyle"), QStringLiteral("theme"),
      QStringLiteral("rating"), QStringLiteral("history"), QStringLiteral("watched"),
      QStringLiteral("disabledBlacklist"), QStringLiteral("downloadFolder"),
  };
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    if (!kAllowedKeys.contains(it.key())) {
      if (errorOut) *errorOut = QStringLiteral("Unknown setting key: ") + it.key();
      return std::nullopt;
    }
  }

  Settings s;
  if (obj.contains(QStringLiteral("columns"))) {
    qint64 cols = 0;
    if (!isPositiveSafeInt(obj.value(QStringLiteral("columns")), &cols) || cols < kMinColumns || cols > kMaxColumns) {
      if (errorOut) *errorOut = QStringLiteral("Invalid columns value");
      return std::nullopt;
    }
    s.columns = int(cols);
  }
  if (obj.contains(QStringLiteral("gridStyle"))) {
    const auto gs = gridStyleFromString(obj.value(QStringLiteral("gridStyle")).toString());
    if (!obj.value(QStringLiteral("gridStyle")).isString() || !gs) {
      if (errorOut) *errorOut = QStringLiteral("Invalid gridStyle");
      return std::nullopt;
    }
    s.gridStyle = *gs;
  }
  if (obj.contains(QStringLiteral("theme"))) {
    const auto tm = themeModeFromString(obj.value(QStringLiteral("theme")).toString());
    if (!obj.value(QStringLiteral("theme")).isString() || !tm) {
      if (errorOut) *errorOut = QStringLiteral("Invalid theme");
      return std::nullopt;
    }
    s.theme = *tm;
  }
  if (obj.contains(QStringLiteral("rating"))) {
    const auto rf = ratingFilterFromString(obj.value(QStringLiteral("rating")).toString());
    if (!obj.value(QStringLiteral("rating")).isString() || !rf) {
      if (errorOut) *errorOut = QStringLiteral("Invalid rating");
      return std::nullopt;
    }
    s.rating = *rf;
  }
  if (obj.contains(QStringLiteral("history"))) {
    const QJsonValue hv = obj.value(QStringLiteral("history"));
    if (!hv.isArray()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid history");
      return std::nullopt;
    }
    const QJsonArray arr = hv.toArray();
    if (arr.size() > 50) {
      if (errorOut) *errorOut = QStringLiteral("History exceeds limit");
      return std::nullopt;
    }
    for (const auto &v : arr) {
      if (!v.isString() || v.toString().size() > 16384) {
        if (errorOut) *errorOut = QStringLiteral("Invalid history item");
        return std::nullopt;
      }
      s.history.push_back(v.toString());
    }
  }
  if (obj.contains(QStringLiteral("disabledBlacklist"))) {
    const QJsonValue dv = obj.value(QStringLiteral("disabledBlacklist"));
    if (!dv.isArray()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid disabledBlacklist");
      return std::nullopt;
    }
    const QJsonArray arr = dv.toArray();
    if (arr.size() > 100000) {
      if (errorOut) *errorOut = QStringLiteral("disabledBlacklist exceeds limit");
      return std::nullopt;
    }
    for (const auto &v : arr) {
      if (!v.isString() || v.toString().size() > 16384) {
        if (errorOut) *errorOut = QStringLiteral("Invalid disabledBlacklist entry");
        return std::nullopt;
      }
      s.disabledBlacklist.push_back(v.toString());
    }
  }
  if (obj.contains(QStringLiteral("downloadFolder"))) {
    const QJsonValue fv = obj.value(QStringLiteral("downloadFolder"));
    if (fv.isNull()) {
      s.downloadFolder.clear();
    } else if (fv.isString() && fv.toString().size() <= 16384) {
      s.downloadFolder = fv.toString();
    } else {
      if (errorOut) *errorOut = QStringLiteral("Invalid downloadFolder");
      return std::nullopt;
    }
  }
  if (obj.contains(QStringLiteral("watched"))) {
    const QJsonValue wv = obj.value(QStringLiteral("watched"));
    if (!wv.isArray()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid watched array");
      return std::nullopt;
    }
    const QJsonArray arr = wv.toArray();
    if (arr.size() > 10000) {
      if (errorOut) *errorOut = QStringLiteral("Watched tags exceed limit");
      return std::nullopt;
    }
    qint64 totalIds = 0;
    static const QSet<QString> kWatchKeys{
        QStringLiteral("name"), QStringLiteral("seen"), QStringLiteral("unseen"), QStringLiteral("checkpoint"),
    };
    for (const auto &item : arr) {
      if (!item.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid watched tag object");
        return std::nullopt;
      }
      const QJsonObject wo = item.toObject();
      for (auto it = wo.begin(); it != wo.end(); ++it) {
        if (!kWatchKeys.contains(it.key())) {
          if (errorOut) *errorOut = QStringLiteral("Unknown watched tag key: ") + it.key();
          return std::nullopt;
        }
      }
      if (!wo.value(QStringLiteral("name")).isString() || wo.value(QStringLiteral("name")).toString().trimmed().isEmpty() ||
          wo.value(QStringLiteral("name")).toString().size() > 16384) {
        if (errorOut) *errorOut = QStringLiteral("Invalid watched tag name");
        return std::nullopt;
      }
      WatchedTag wt;
      wt.name = wo.value(QStringLiteral("name")).toString();
      if (wo.contains(QStringLiteral("checkpoint"))) {
        if (!isNonNegativeSafeInt(wo.value(QStringLiteral("checkpoint")), &wt.checkpoint)) {
          if (errorOut) *errorOut = QStringLiteral("Invalid watched tag checkpoint");
          return std::nullopt;
        }
      }
      auto readIdList = [&](const QString &key, QVector<qint64> &dst) -> bool {
        if (!wo.contains(key)) return true;
        const QJsonValue lv = wo.value(key);
        if (!lv.isArray()) return false;
        const QJsonArray la = lv.toArray();
        if (la.size() > 1000000) return false;
        dst.reserve(la.size());
        for (const auto &iv : la) {
          qint64 id = 0;
          if (!isPositiveSafeInt(iv, &id)) return false;
          dst.push_back(id);
          if (++totalIds > 4000000) return false;
        }
        return true;
      };
      if (!readIdList(QStringLiteral("seen"), wt.seen) || !readIdList(QStringLiteral("unseen"), wt.unseen)) {
        if (errorOut) *errorOut = QStringLiteral("Invalid watched tag IDs");
        return std::nullopt;
      }
      s.watched.push_back(std::move(wt));
    }
  }
  return s;
}

QJsonObject settingsToJson(const Settings &s) {
  QJsonObject o;
  o.insert(QStringLiteral("columns"), std::clamp(s.columns, kMinColumns, kMaxColumns));
  o.insert(QStringLiteral("gridStyle"), gridStyleToString(s.gridStyle));
  o.insert(QStringLiteral("theme"), themeModeToString(s.theme));
  o.insert(QStringLiteral("rating"), ratingFilterToString(s.rating));
  QJsonArray hist;
  for (int i = 0; i < std::min<int>(50, s.history.size()); ++i) hist.push_back(s.history[i].left(16384));
  o.insert(QStringLiteral("history"), hist);
  QJsonArray watched;
  for (const auto &w : s.watched) {
    QJsonObject wo;
    wo.insert(QStringLiteral("name"), w.name.left(16384));
    QJsonArray unseen, seen;
    for (qint64 id : w.unseen) unseen.push_back(double(id));
    for (qint64 id : w.seen) seen.push_back(double(id));
    wo.insert(QStringLiteral("unseen"), unseen);
    wo.insert(QStringLiteral("seen"), seen);
    if (w.checkpoint > 0) wo.insert(QStringLiteral("checkpoint"), double(w.checkpoint));
    watched.push_back(wo);
  }
  o.insert(QStringLiteral("watched"), watched);
  QJsonArray dbl;
  for (const QString &d : s.disabledBlacklist) dbl.push_back(d);
  o.insert(QStringLiteral("disabledBlacklist"), dbl);
  o.insert(QStringLiteral("downloadFolder"), s.downloadFolder.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(s.downloadFolder));
  return o;
}

// --- SearchSession ---

std::optional<SearchSession> parseAndValidateSession(const QJsonValue &root, QString *errorOut) {
  if (!root.isObject()) {
    if (errorOut) *errorOut = QStringLiteral("Session must be an object");
    return std::nullopt;
  }
  const QJsonObject obj = root.toObject();
  if (obj.value(QStringLiteral("version")).toInt(0) != 1) {
    if (errorOut) *errorOut = QStringLiteral("Unsupported session version");
    return std::nullopt;
  }
  const QString query = obj.value(QStringLiteral("query")).toString().trimmed();
  if (!obj.value(QStringLiteral("query")).isString() || query.isEmpty() || query.size() > 10000) {
    if (errorOut) *errorOut = QStringLiteral("Invalid session query");
    return std::nullopt;
  }
  if (!obj.value(QStringLiteral("draft")).isString() || obj.value(QStringLiteral("draft")).toString().size() > 10000) {
    if (errorOut) *errorOut = QStringLiteral("Invalid session draft");
    return std::nullopt;
  }
  const auto rating = ratingFilterFromString(obj.value(QStringLiteral("rating")).toString());
  if (!obj.value(QStringLiteral("rating")).isString() || !rating) {
    if (errorOut) *errorOut = QStringLiteral("Invalid session rating");
    return std::nullopt;
  }

  SearchSession s;
  s.version = 1;
  s.query = query;
  s.draft = obj.value(QStringLiteral("draft")).toString();
  s.rating = *rating;

  const QJsonValue acctVal = obj.value(QStringLiteral("accountId"));
  if (!acctVal.isNull() && !acctVal.isUndefined()) {
    qint64 aid = 0;
    if (!isPositiveSafeInt(acctVal, &aid)) {
      if (errorOut) *errorOut = QStringLiteral("Invalid session accountId");
      return std::nullopt;
    }
    s.accountId = aid;
  }

  if (!obj.value(QStringLiteral("pages")).isArray()) {
    if (errorOut) *errorOut = QStringLiteral("Invalid session pages");
    return std::nullopt;
  }
  const QJsonArray pagesArr = obj.value(QStringLiteral("pages")).toArray();
  if (pagesArr.size() > 10000) {
    if (errorOut) *errorOut = QStringLiteral("Too many session pages");
    return std::nullopt;
  }

  QSet<qint64> seenSlotIds;
  s.pages.reserve(pagesArr.size());
  for (const auto &pv : pagesArr) {
    if (!pv.isObject()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid session page");
      return std::nullopt;
    }
    const QJsonObject po = pv.toObject();
    const QString cursor = po.value(QStringLiteral("cursor")).toString();
    const QString snapKey = po.value(QStringLiteral("snapshotKey")).toString();
    if (!po.value(QStringLiteral("cursor")).isString() || !isValidCursor(cursor) ||
        !po.value(QStringLiteral("snapshotKey")).isString() || !CacheStorage::isValidSha256Hex(snapKey) ||
        !po.value(QStringLiteral("slots")).isArray()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid session page fields");
      return std::nullopt;
    }
    const QJsonArray slotsArr = po.value(QStringLiteral("slots")).toArray();
    if (slotsArr.size() > kSearchPageSize) {
      if (errorOut) *errorOut = QStringLiteral("Session page exceeds slot limit");
      return std::nullopt;
    }
    SessionPage sp;
    sp.cursor = cursor;
    sp.snapshotKey = snapKey;
    sp.items.reserve(slotsArr.size());
    for (const auto &sv : slotsArr) {
      if (!sv.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid session slot");
        return std::nullopt;
      }
      const QJsonObject so = sv.toObject();
      qint64 id = 0;
      const double ratio = so.value(QStringLiteral("ratio")).toDouble(-1.0);
      if (!isPositiveSafeInt(so.value(QStringLiteral("id")), &id) ||
          !so.value(QStringLiteral("ratio")).isDouble() || !std::isfinite(ratio) || ratio <= 0.0 ||
          !so.value(QStringLiteral("reacted")).isBool() ||
          seenSlotIds.contains(id) || seenSlotIds.size() >= 1000000) {
        if (errorOut) *errorOut = QStringLiteral("Invalid session post");
        return std::nullopt;
      }
      seenSlotIds.insert(id);
      sp.items.push_back({id, ratio, so.value(QStringLiteral("reacted")).toBool()});
    }
    s.pages.push_back(std::move(sp));
  }

  const QJsonValue nc = obj.value(QStringLiteral("nextCursor"));
  if (nc.isNull() || nc.isUndefined()) {
    s.hasNextCursor = false;
  } else if (nc.isString() && isValidCursor(nc.toString()) && !nc.toString().isEmpty()) {
    s.hasNextCursor = true;
    s.nextCursor = nc.toString();
  } else {
    if (errorOut) *errorOut = QStringLiteral("Invalid session nextCursor");
    return std::nullopt;
  }

  const QJsonValue av = obj.value(QStringLiteral("anchor"));
  if (!av.isNull() && !av.isUndefined()) {
    if (!av.isObject()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid session anchor");
      return std::nullopt;
    }
    const QJsonObject ao = av.toObject();
    qint64 aid = 0;
    const double off = ao.value(QStringLiteral("offset")).toDouble(0.0);
    if (!isPositiveSafeInt(ao.value(QStringLiteral("id")), &aid) || !seenSlotIds.contains(aid) ||
        !ao.value(QStringLiteral("offset")).isDouble() || !std::isfinite(off) || std::abs(off) > 100000.0) {
      if (errorOut) *errorOut = QStringLiteral("Invalid session anchor values");
      return std::nullopt;
    }
    s.anchor = {aid, off, true};
  }

  const QJsonObject co = obj.value(QStringLiteral("counts")).toObject();
  qint64 raw = 0, avail = 0, bl = 0, react = 0;
  if (!obj.value(QStringLiteral("counts")).isObject() ||
      !isNonNegativeSafeInt(co.value(QStringLiteral("raw")), &raw) || raw > INT_MAX ||
      !isNonNegativeSafeInt(co.value(QStringLiteral("available")), &avail) || avail > INT_MAX ||
      !isNonNegativeSafeInt(co.value(QStringLiteral("blacklisted")), &bl) || bl > INT_MAX ||
      !isNonNegativeSafeInt(co.value(QStringLiteral("reacted")), &react) || react > INT_MAX) {
    if (errorOut) *errorOut = QStringLiteral("Invalid session counts");
    return std::nullopt;
  }
  s.counts = {int(raw), int(avail), int(bl), int(react)};

  const QJsonValue rv = obj.value(QStringLiteral("reactions"));
  if (!rv.isUndefined() && !rv.isNull()) {
    if (!rv.isArray() || rv.toArray().size() > 1000000) {
      if (errorOut) *errorOut = QStringLiteral("Invalid session reactions");
      return std::nullopt;
    }
    for (const auto &item : rv.toArray()) {
      if (!item.isObject()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid session reaction item");
        return std::nullopt;
      }
      const QJsonObject ro = item.toObject();
      ReactionOverride ov;
      if (!isPositiveSafeInt(ro.value(QStringLiteral("id")), &ov.id)) {
        if (errorOut) *errorOut = QStringLiteral("Invalid session reaction id");
        return std::nullopt;
      }
      if (ro.contains(QStringLiteral("vote")) && !ro.value(QStringLiteral("vote")).isNull()) {
        const int v = ro.value(QStringLiteral("vote")).toInt(99);
        if (v != -1 && v != 0 && v != 1) {
          if (errorOut) *errorOut = QStringLiteral("Invalid session reaction vote");
          return std::nullopt;
        }
        ov.vote = v;
      }
      if (ro.contains(QStringLiteral("is_favorited")) && !ro.value(QStringLiteral("is_favorited")).isNull()) {
        if (!ro.value(QStringLiteral("is_favorited")).isBool()) {
          if (errorOut) *errorOut = QStringLiteral("Invalid session reaction favorite");
          return std::nullopt;
        }
        ov.isFavorited = ro.value(QStringLiteral("is_favorited")).toBool();
      }
      s.reactions.push_back(ov);
    }
  }
  return s;
}

QJsonObject sessionToJson(const SearchSession &s) {
  QJsonObject o;
  o.insert(QStringLiteral("version"), 1);
  o.insert(QStringLiteral("query"), s.query.left(10000));
  o.insert(QStringLiteral("draft"), s.draft.left(10000));
  o.insert(QStringLiteral("rating"), ratingFilterToString(s.rating));
  o.insert(QStringLiteral("accountId"), s.accountId.has_value() ? QJsonValue(double(*s.accountId)) : QJsonValue(QJsonValue::Null));
  QJsonArray pages;
  for (const auto &p : s.pages) {
    QJsonObject po;
    po.insert(QStringLiteral("cursor"), p.cursor);
    po.insert(QStringLiteral("snapshotKey"), p.snapshotKey);
    QJsonArray slotsArr;
    for (const auto &sl : p.items) {
      slotsArr.push_back(QJsonObject{
          {QStringLiteral("id"), double(sl.id)},
          {QStringLiteral("ratio"), sl.ratio},
          {QStringLiteral("reacted"), sl.reacted},
      });
    }
    po.insert(QStringLiteral("slots"), slotsArr);
    pages.push_back(po);
  }
  o.insert(QStringLiteral("pages"), pages);
  o.insert(QStringLiteral("nextCursor"), s.hasNextCursor && !s.nextCursor.isEmpty() ? QJsonValue(s.nextCursor) : QJsonValue(QJsonValue::Null));
  if (s.anchor.valid && s.anchor.id > 0) {
    o.insert(QStringLiteral("anchor"), QJsonObject{
        {QStringLiteral("id"), double(s.anchor.id)},
        {QStringLiteral("offset"), s.anchor.offset},
    });
  } else {
    o.insert(QStringLiteral("anchor"), QJsonValue(QJsonValue::Null));
  }
  o.insert(QStringLiteral("counts"), QJsonObject{
      {QStringLiteral("raw"), s.counts.raw},
      {QStringLiteral("available"), s.counts.available},
      {QStringLiteral("blacklisted"), s.counts.blacklisted},
      {QStringLiteral("reacted"), s.counts.reacted},
  });
  QJsonArray reactions;
  for (const auto &r : s.reactions) {
    QJsonObject ro;
    ro.insert(QStringLiteral("id"), double(r.id));
    if (r.vote.has_value()) ro.insert(QStringLiteral("vote"), *r.vote);
    if (r.isFavorited.has_value()) ro.insert(QStringLiteral("is_favorited"), *r.isFavorited);
    reactions.push_back(ro);
  }
  o.insert(QStringLiteral("reactions"), reactions);
  return o;
}

// --- Downloads ---

static QString translateLegacyDownloadMessage(const QString &msg) {
  if (msg == QStringLiteral("Скачано")) return QStringLiteral("Downloaded");
  if (msg == QStringLiteral("Уже скачано")) return QStringLiteral("Already saved");
  if (msg == QStringLiteral("Отменено")) return QStringLiteral("Cancelled");
  if (msg == QStringLiteral("Апвоут")) return QStringLiteral("Upvoted");
  if (msg == QStringLiteral("В избранном")) return QStringLiteral("Favorited");
  if (msg == QStringLiteral("Прервано при закрытии приложения")) return QStringLiteral("Interrupted when the app closed");
  return msg;
}

std::optional<QVector<DownloadJob>> parseAndValidateDownloads(const QJsonValue &root, QString *errorOut) {
  if (!root.isArray()) {
    if (errorOut) *errorOut = QStringLiteral("Downloads must be an array");
    return std::nullopt;
  }
  const QJsonArray arr = root.toArray();
  if (arr.size() > kMaxDownloads + kMaxFinishedDownloads) {
    if (errorOut) *errorOut = QStringLiteral("Too many download entries");
    return std::nullopt;
  }
  QVector<DownloadJob> out;
  out.reserve(arr.size());
  for (int i = 0; i < arr.size(); ++i) {
    if (!arr[i].isObject()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid download job entry");
      return std::nullopt;
    }
    const QJsonObject o = arr[i].toObject();
    DownloadJob job;
    job.id = o.value(QStringLiteral("id")).toString();
    qint64 pid = 0;
    if (job.id.isEmpty() || job.id.size() > 128 || !isPositiveSafeInt(o.value(QStringLiteral("postId")), &pid)) {
      if (errorOut) *errorOut = QStringLiteral("Invalid download job id/postId");
      return std::nullopt;
    }
    job.postId = pid;
    job.folder = o.value(QStringLiteral("folder")).toString().left(4096);
    job.combined = o.value(QStringLiteral("combined")).toBool(false);
    if (o.value(QStringLiteral("accountRevision")).isDouble()) {
      qint64 rev = -1;
      if (isNonNegativeSafeInt(o.value(QStringLiteral("accountRevision")), &rev)) job.accountRevision = rev;
    }
    const auto st = downloadStatusFromString(o.value(QStringLiteral("status")).toString());
    if (!st) {
      if (errorOut) *errorOut = QStringLiteral("Invalid download job status");
      return std::nullopt;
    }
    job.status = *st;
    const double frac = o.value(QStringLiteral("fraction")).toDouble(0.0);
    job.fraction = std::isfinite(frac) ? std::clamp(frac, 0.0, 1.0) : 0.0;
    qint64 rec = 0, tot = 0;
    if (isNonNegativeSafeInt(o.value(QStringLiteral("receivedBytes")), &rec)) job.receivedBytes = rec;
    if (isNonNegativeSafeInt(o.value(QStringLiteral("totalBytes")), &tot)) job.totalBytes = tot;
    const QJsonArray resArr = o.value(QStringLiteral("result")).toArray();
    for (int ri = 0; ri < resArr.size() && ri < 16; ++ri) {
      if (resArr[ri].isString()) job.result.push_back(translateLegacyDownloadMessage(resArr[ri].toString().left(512)));
    }
    if (job.isActive()) {
      job.status = DownloadStatus::Failed;
      job.result.push_back(QStringLiteral("Interrupted when the app closed"));
    }
    out.push_back(std::move(job));
  }
  if (out.size() > kMaxFinishedDownloads) {
    out.erase(out.begin(), out.begin() + (out.size() - kMaxFinishedDownloads));
  }
  return out;
}

QJsonArray downloadsToJson(const QVector<DownloadJob> &jobs) {
  QJsonArray arr;
  for (const auto &j : jobs) {
    QJsonObject o;
    o.insert(QStringLiteral("id"), j.id);
    o.insert(QStringLiteral("postId"), double(j.postId));
    o.insert(QStringLiteral("folder"), j.folder);
    o.insert(QStringLiteral("combined"), j.combined);
    o.insert(QStringLiteral("accountRevision"), j.accountRevision >= 0 ? QJsonValue(double(j.accountRevision)) : QJsonValue(QJsonValue::Null));
    o.insert(QStringLiteral("status"), downloadStatusToString(j.status));
    o.insert(QStringLiteral("fraction"), j.fraction);
    o.insert(QStringLiteral("receivedBytes"), double(j.receivedBytes));
    o.insert(QStringLiteral("totalBytes"), double(j.totalBytes));
    QJsonArray res;
    for (const QString &r : j.result) res.push_back(r);
    o.insert(QStringLiteral("result"), res);
    arr.push_back(o);
  }
  return arr;
}

// --- Load / Save with Corrupt Preservation ---

RecoveryResult<Settings> loadSettings(const QString &profileDir) {
  RecoveryResult<Settings> res;
  const QString filePath = QDir(profileDir).filePath(QStringLiteral("settings.json"));
  bool missing = false;
  QString err;
  auto doc = readBoundedJson(filePath, kSettingsMaxBytes, &missing, &err);
  if (missing) return res;
  if (!doc) {
    backupCorruptFile(filePath, QStringLiteral("settings.json"), err, &res.issue, &res.writable);
    return res;
  }
  auto parsed = parseAndValidateSettings(doc->isObject() ? QJsonValue(doc->object()) : QJsonValue(), &err);
  if (!parsed) {
    backupCorruptFile(filePath, QStringLiteral("settings.json"), err, &res.issue, &res.writable);
    return res;
  }
  res.value = std::move(*parsed);
  res.value.watched = normalizeWatchedTags(res.value.watched);
  return res;
}

bool saveSettings(const QString &profileDir, const Settings &settings, bool writable, QString *errorOut,
                  const std::function<bool()> &canCommit) {
  if (!writable) {
    if (errorOut) *errorOut = QStringLiteral("Settings file is read-only after backup failure");
    return false;
  }
  const QByteArray bytes = QJsonDocument(settingsToJson(settings)).toJson(QJsonDocument::Compact);
  if (bytes.size() > kSettingsMaxBytes) {
    if (errorOut) *errorOut = QStringLiteral("Settings exceed maximum size");
    return false;
  }
  return writeAtomicFile(QDir(profileDir).filePath(QStringLiteral("settings.json")), bytes, false, canCommit, errorOut);
}

std::optional<UiPreferences> parseUiPreferences(const QJsonValue &root, QString *errorOut) {
  if (!root.isObject()) {
    if (errorOut) *errorOut = QStringLiteral("Preferences must be an object");
    return std::nullopt;
  }
  const QJsonObject obj = root.toObject();
  UiPreferences prefs;
  for (auto it = obj.begin(); it != obj.end(); ++it) {
    if (it.key() == QLatin1String("blacklistPaused")) {
      if (!it.value().isBool()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid blacklistPaused");
        return std::nullopt;
      }
      prefs.blacklistPaused = it.value().toBool();
    } else if (it.key() == QLatin1String("autoUpdate")) {
      if (!it.value().isBool()) {
        if (errorOut) *errorOut = QStringLiteral("Invalid autoUpdate");
        return std::nullopt;
      }
      prefs.autoUpdate = it.value().toBool();
    } else {
      if (errorOut) *errorOut = QStringLiteral("Unknown preference key: ") + it.key();
      return std::nullopt;
    }
  }
  return prefs;
}

QJsonObject uiPreferencesToJson(const UiPreferences &prefs) {
  QJsonObject o;
  o.insert(QStringLiteral("blacklistPaused"), prefs.blacklistPaused);
  o.insert(QStringLiteral("autoUpdate"), prefs.autoUpdate);
  return o;
}

RecoveryResult<UiPreferences> loadUiPreferences(const QString &profileDir) {
  RecoveryResult<UiPreferences> res;
  const QString filePath = QDir(profileDir).filePath(QStringLiteral("preferences.json"));
  bool missing = false;
  QString err;
  auto doc = readBoundedJson(filePath, kPreferencesMaxBytes, &missing, &err);
  if (missing) return res;
  auto parsed = doc ? parseUiPreferences(doc->isObject() ? QJsonValue(doc->object()) : QJsonValue(), &err) : std::nullopt;
  if (!parsed) {
    backupCorruptFile(filePath, QStringLiteral("preferences.json"), err, &res.issue, &res.writable);
    return res;
  }
  res.value = *parsed;
  return res;
}

bool saveUiPreferences(const QString &profileDir, const UiPreferences &prefs, bool writable, QString *errorOut,
                       const std::function<bool()> &canCommit) {
  if (!writable) {
    if (errorOut) *errorOut = QStringLiteral("Preferences file is read-only after backup failure");
    return false;
  }
  const QByteArray bytes = QJsonDocument(uiPreferencesToJson(prefs)).toJson(QJsonDocument::Compact);
  return writeAtomicFile(QDir(profileDir).filePath(QStringLiteral("preferences.json")), bytes, false, canCommit,
                         errorOut);
}

RecoveryResult<std::optional<SearchSession>> loadSearchSession(const QString &profileDir) {
  RecoveryResult<std::optional<SearchSession>> res;
  const QString filePath = QDir(profileDir).filePath(QStringLiteral("session.json"));
  bool missing = false;
  QString err;
  auto doc = readBoundedJson(filePath, kSessionMaxBytes, &missing, &err, /*allowNull=*/true);
  if (missing) return res;
  if (!doc) {
    backupCorruptFile(filePath, QStringLiteral("session.json"), err, &res.issue, &res.writable);
    return res;
  }
  if (doc->isNull()) return res;
  auto parsed = parseAndValidateSession(doc->isObject() ? QJsonValue(doc->object()) : QJsonValue(), &err);
  if (!parsed) {
    backupCorruptFile(filePath, QStringLiteral("session.json"), err, &res.issue, &res.writable);
    return res;
  }
  res.value = std::move(*parsed);
  return res;
}

bool saveSearchSession(const QString &profileDir, const SearchSession &session, bool writable, QString *errorOut,
                       const std::function<bool()> &canCommit) {
  if (!writable) {
    if (errorOut) *errorOut = QStringLiteral("Session file is read-only after backup failure");
    return false;
  }
  const QByteArray bytes = QJsonDocument(sessionToJson(session)).toJson(QJsonDocument::Compact);
  if (bytes.size() > kSessionMaxBytes) {
    if (errorOut) *errorOut = QStringLiteral("Session exceeds maximum size");
    return false;
  }
  return writeAtomicFile(QDir(profileDir).filePath(QStringLiteral("session.json")), bytes, false, canCommit, errorOut);
}

RecoveryResult<QVector<DownloadJob>> loadDownloads(const QString &profileDir) {
  RecoveryResult<QVector<DownloadJob>> res;
  const QString filePath = QDir(profileDir).filePath(QStringLiteral("downloads.json"));
  bool missing = false;
  QString err;
  auto doc = readBoundedJson(filePath, kDownloadsMaxBytes, &missing, &err);
  if (missing) return res;
  if (!doc) {
    backupCorruptFile(filePath, QStringLiteral("downloads.json"), err, &res.issue, &res.writable);
    return res;
  }
  auto parsed = parseAndValidateDownloads(doc->isArray() ? QJsonValue(doc->array()) : QJsonValue(), &err);
  if (!parsed) {
    backupCorruptFile(filePath, QStringLiteral("downloads.json"), err, &res.issue, &res.writable);
    return res;
  }
  res.value = std::move(*parsed);
  return res;
}

bool saveDownloads(const QString &profileDir, const QVector<DownloadJob> &jobs, bool writable, QString *errorOut,
                   const std::function<bool()> &canCommit) {
  if (!writable) {
    if (errorOut) *errorOut = QStringLiteral("Downloads file is read-only after backup failure");
    return false;
  }
  const QByteArray bytes = QJsonDocument(downloadsToJson(jobs)).toJson(QJsonDocument::Compact);
  if (bytes.size() > kDownloadsMaxBytes) {
    if (errorOut) *errorOut = QStringLiteral("Downloads exceed maximum size");
    return false;
  }
  return writeAtomicFile(QDir(profileDir).filePath(QStringLiteral("downloads.json")), bytes, false, canCommit,
                         errorOut);
}

// --- CredentialStore ---

CredentialStore::CredentialStore(QString profileDir, Backend backend)
    : profileDir_(QDir::cleanPath(QDir(profileDir).absolutePath())), backend_(backend) {}

QString CredentialStore::defaultProfileDir() {
  // Preserve exact userData identifier (`e322`) so existing settings, sessions and accounts stay usable!
#ifdef Q_OS_MACOS
  return QDir::home().filePath(QStringLiteral("Library/Application Support/e322"));
#elif defined(Q_OS_WIN)
  const QString appData = qEnvironmentVariable("APPDATA").trimmed();
  if (!appData.isEmpty()) return QDir(appData).filePath(QStringLiteral("e322"));
  const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  return QDir(base.isEmpty() ? QDir::homePath() : base).filePath(QStringLiteral("e322"));
#else
  const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
  return QDir(base.isEmpty() ? QDir::homePath() : base).filePath(QStringLiteral("e322"));
#endif
}

#ifdef Q_OS_MACOS
static QString migrationMarkerPath(const QString &profileDir) {
  return QDir(profileDir).filePath(QStringLiteral(".credentials-migrated"));
}

static bool markElectronMigrationDone(const QString &profileDir, QString *errorOut = nullptr) {
  return writeAtomicFile(migrationMarkerPath(profileDir), QByteArrayLiteral("1\n"), true, nullptr, errorOut);
}
#endif

std::optional<Credentials> CredentialStore::load(QString *errorOut) const {
#ifdef Q_OS_MACOS
  if (backend_ == Backend::PlatformDefault) {
    QString kcErr;
    auto kc = mac_secret::loadKeychain(profileDir_, &kcErr);
    if (kc.has_value()) return kc;
    // Do not fall through to legacy migration on real Keychain errors (e.g. locked / user denied / corrupt).
    if (!kcErr.isEmpty()) {
      if (errorOut) *errorOut = kcErr;
      return std::nullopt;
    }
    // Strictly one-time read-only migration from legacy Electron safeStorage credentials.bin
    const QString legacyBin = QDir(profileDir_).filePath(QStringLiteral("credentials.bin"));
    if (QFile::exists(legacyBin) && !QFile::exists(migrationMarkerPath(profileDir_))) {
      auto migrated = mac_secret::migrateElectronCredentials(profileDir_);
      if (migrated.has_value()) {
        QString saveErr;
        if (mac_secret::saveKeychain(profileDir_, *migrated, &saveErr)) {
          markElectronMigrationDone(profileDir_);
        } else if (errorOut) {
          *errorOut = saveErr;
        }
        return migrated;
      }
      // Mark attempted so denied/corrupt credentials.bin does not prompt Keychain on every launch.
      markElectronMigrationDone(profileDir_);
    }
    return std::nullopt;
  }
#endif
  const QString file = QDir(profileDir_).filePath(QStringLiteral("credentials.json"));
  QFile f(file);
  if (!f.exists()) return std::nullopt;
  if (!f.open(QIODevice::ReadOnly)) {
    if (errorOut) *errorOut = f.errorString();
    return std::nullopt;
  }
  const QJsonDocument doc = QJsonDocument::fromJson(f.read(65536));
  if (!doc.isObject()) return std::nullopt;
  Credentials c;
  c.username = doc.object().value(QStringLiteral("username")).toString().trimmed();
  c.apiKey = doc.object().value(QStringLiteral("apiKey")).toString().trimmed();
  return c.isValid() ? std::optional<Credentials>(c) : std::nullopt;
}

bool CredentialStore::save(const Credentials &creds, const std::function<bool()> &canCommit, QString *errorOut) const {
  if (!creds.isValid()) {
    if (errorOut) *errorOut = QStringLiteral("Invalid credentials");
    return false;
  }
#ifdef Q_OS_MACOS
  if (backend_ == Backend::PlatformDefault) {
    if (canCommit && !canCommit()) {
      if (errorOut) *errorOut = QStringLiteral("Write aborted: stale intent");
      return false;
    }
    if (!mac_secret::saveKeychain(profileDir_, creds, errorOut)) return false;
    if (QFile::exists(QDir(profileDir_).filePath(QStringLiteral("credentials.bin")))) {
      markElectronMigrationDone(profileDir_);
    }
    return true;
  }
#endif
  QJsonObject obj;
  obj.insert(QStringLiteral("username"), creds.username);
  obj.insert(QStringLiteral("apiKey"), creds.apiKey);
  const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Compact);
  return writeAtomicFile(QDir(profileDir_).filePath(QStringLiteral("credentials.json")), bytes, true, canCommit, errorOut);
}

bool CredentialStore::clear(const std::function<bool()> &canCommit, QString *errorOut) const {
  if (canCommit && !canCommit()) {
    if (errorOut) *errorOut = QStringLiteral("Clear aborted: stale intent");
    return false;
  }
#ifdef Q_OS_MACOS
  if (backend_ == Backend::PlatformDefault) {
    if (!mac_secret::clearKeychain(profileDir_, errorOut)) return false;
    // Prevent sign-out from re-importing legacy Electron credentials.bin on next launch.
    if (QFile::exists(QDir(profileDir_).filePath(QStringLiteral("credentials.bin")))) {
      if (!markElectronMigrationDone(profileDir_, errorOut)) return false;
    }
    return true;
  }
#endif
  const QString file = QDir(profileDir_).filePath(QStringLiteral("credentials.json"));
  if (!QFile::exists(file)) return true;
  if (!QFile::remove(file) && QFile::exists(file)) {
    if (errorOut) *errorOut = QStringLiteral("Could not remove credentials file");
    return false;
  }
  return true;
}

}  // namespace libfurry
