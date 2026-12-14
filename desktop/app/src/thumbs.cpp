#include "thumbs.h"
#include "platform.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QMetaObject>
#include <QRunnable>
#include <QUuid>
#include <algorithm>
#include <vector>

#ifndef Q_OS_WIN
#include <cstdio>
#endif

namespace libfurry {

static constexpr qint64 kMaxThumbBytes = 16LL * 1024 * 1024;

ThumbPipeline::ThumbPipeline(qint64 memoryBudgetBytes, QObject *parent)
    : QObject(parent), budgetBytes_(memoryBudgetBytes) {
  decoders_.setMaxThreadCount(std::clamp(QThread::idealThreadCount(), 2, 6));
}

ThumbPipeline::~ThumbPipeline() {
  stopFlag_->store(true, std::memory_order_release);
  clear();
  decoders_.clear();
  decoders_.waitForDone();
}

void ThumbPipeline::setDiskCacheDir(const QString &dir) {
  diskCacheDir_ = dir;
  if (!diskCacheDir_.isEmpty()) QDir().mkpath(diskCacheDir_);
}

static QImage decodeThumbBytes(QByteArray &bytes, int targetW, int targetH) {
  QBuffer buffer(&bytes);
  buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer);
  reader.setAutoTransform(true);
  const QSize src = reader.size();
  if (src.isValid() && src.width() > 0 && src.height() > 0 && targetW > 0 && targetH > 0) {
    const int maxSide = std::max(targetW, targetH);
    if (std::max(src.width(), src.height()) > maxSide * 1.5) {
      reader.setScaledSize(src.scaled(maxSide, maxSide, Qt::KeepAspectRatio));
    }
  }
  QImage img = reader.read();
  if (!img.isNull() && img.format() != QImage::Format_ARGB32_Premultiplied && img.format() != QImage::Format_RGB32) {
    img = img.convertToFormat(img.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
  }
  return img;
}

static bool writeThumbAtomic(const QString &destPath, const QByteArray &bytes) {
  if (destPath.isEmpty()) return false;
  if (QFile::exists(destPath)) return true;
  const QString tmpPath = destPath + QLatin1Char('.') + QUuid::createUuid().toString(QUuid::Id128) + QLatin1String(".tmp");
  QFile f(tmpPath);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
  const bool ok = (f.write(bytes) == bytes.size()) && f.flush() && f.error() == QFileDevice::NoError;
  f.close();
  if (!ok) {
    QFile::remove(tmpPath);
    return false;
  }
#ifndef Q_OS_WIN
  if (::rename(QFile::encodeName(tmpPath).constData(), QFile::encodeName(destPath).constData()) != 0) {
    QFile::remove(tmpPath);
    return QFile::exists(destPath);
  }
#else
  if (!QFile::rename(tmpPath, destPath)) {
    QFile::remove(tmpPath);
    return QFile::exists(destPath);
  }
#endif
  return true;
}

void ThumbPipeline::pruneDiskCacheAsync(qint64 maxBytes, int maxFiles) {
  if (diskCacheDir_.isEmpty()) return;
  const QString dirPath = diskCacheDir_;
  auto stop = stopFlag_;
  decoders_.start([dirPath, maxBytes, maxFiles, stop]() {
    if (stop->load(std::memory_order_acquire)) return;
    Platform::lowerWorkerThreadPriority();
    QDir dir(dirPath);
    if (!dir.exists()) return;
    struct DiskEntry {
      QString path;
      qint64 size;
      qint64 mtimeMs;
    };
    std::vector<DiskEntry> entries;
    qint64 total = 0;
    const QFileInfoList files = dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
    entries.reserve(size_t(files.size()));
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    for (const QFileInfo &fi : files) {
      if (stop->load(std::memory_order_acquire)) return;
      if (fi.fileName().endsWith(QLatin1String(".tmp"))) {
        // Leave recently created .tmp files alone so concurrent writeThumbAtomic workers aren't interrupted.
        if (nowMs - fi.lastModified().toMSecsSinceEpoch() > 60000) {
          QFile::remove(fi.absoluteFilePath());
        }
        continue;
      }
      const qint64 sz = fi.size();
      total += sz;
      entries.push_back({fi.absoluteFilePath(), sz, fi.lastModified().toMSecsSinceEpoch()});
    }
    if (stop->load(std::memory_order_acquire) || (total <= maxBytes && int(entries.size()) <= maxFiles)) return;
    std::sort(entries.begin(), entries.end(), [](const DiskEntry &a, const DiskEntry &b) {
      return a.mtimeMs < b.mtimeMs;
    });
    const qint64 targetBytes = maxBytes * 85 / 100;
    const int targetFiles = maxFiles * 85 / 100;
    int remaining = int(entries.size());
    for (const auto &e : entries) {
      if (stop->load(std::memory_order_acquire)) return;
      if (total <= targetBytes && remaining <= targetFiles) break;
      if (QFile::remove(e.path)) {
        total -= e.size;
        --remaining;
      }
    }
  });
}

const QImage *ThumbPipeline::get(qint64 postId) {
  auto it = cache_.find(postId);
  if (it == cache_.end()) return nullptr;
  it->touched = ++clock_;
  return &it->image;
}

void ThumbPipeline::retryPost(qint64 postId) {
  failed_.remove(postId);
  diskMissedIds_.remove(postId);
}

void ThumbPipeline::clear() {
  ++clearEpoch_;
  queue_.clear();
  // Collect first: abort() runs the finished handler synchronously, and it would edit inFlight_ and
  // start fallback URLs for requests that are only being cancelled.
  QVector<QNetworkReply *> replies;
  for (auto it = inFlight_.begin(); it != inFlight_.end(); ++it) {
    if (it->reply) replies.push_back(it->reply);
  }
  inFlight_.clear();
  for (QNetworkReply *reply : replies) abortSilently(reply, this);
  decoding_.clear();
  diskMissedIds_.clear();
  wantedIds_.clear();
  cache_.clear();
  failed_.clear();
  totalBytes_ = 0;
}

void ThumbPipeline::setDemand(std::vector<ThumbDemandItem> demand) {
  wantedIds_.clear();
  wantedIds_.reserve(int(demand.size()));
  for (const auto &item : demand) wantedIds_.insert(item.postId);

  // Cancel out-of-window HTTP requests immediately so fast scrolling stays razor-sharp!
  QVector<qint64> toCancel;
  for (auto it = inFlight_.begin(); it != inFlight_.end(); ++it) {
    if (!wantedIds_.contains(it.key())) toCancel.push_back(it.key());
  }
  for (qint64 id : toCancel) {
    auto it = inFlight_.find(id);
    if (it != inFlight_.end()) {
      QNetworkReply *reply = it->reply;
      inFlight_.erase(it);
      abortSilently(reply, this);
    }
  }

  queue_.clear();
  for (auto &item : demand) {
    if (cache_.contains(item.postId) || failed_.contains(item.postId) ||
        inFlight_.contains(item.postId) || decoding_.contains(item.postId)) {
      continue;
    }
    if (item.urls.isEmpty()) continue;
    if (diskMissedIds_.contains(item.postId)) item.diskChecked = true;
    queue_.push_back(std::move(item));
  }
  pump();
}

void ThumbPipeline::pump() {
  while (inFlight_.size() + decoding_.size() < maxConcurrentHttp_ && !queue_.empty()) {
    ThumbDemandItem item = std::move(queue_.front());
    queue_.pop_front();
    if (cache_.contains(item.postId) || failed_.contains(item.postId) ||
        inFlight_.contains(item.postId) || decoding_.contains(item.postId)) {
      continue;
    }
    startFetch(item);
  }
}

void ThumbPipeline::startFetch(const ThumbDemandItem &item) {
  // Check local disk thumbnail cache OFF the GUI thread (zero UI disk stalls!), at most once per item.
  if (!item.diskChecked && !diskCacheDir_.isEmpty() && !item.urls.isEmpty()) {
    const QString key = QString::fromLatin1(QCryptographicHash::hash(item.urls.first().toUtf8(), QCryptographicHash::Sha256).toHex());
    const QString path = QDir(diskCacheDir_).filePath(key);
    const quint64 epoch = clearEpoch_;
    decoding_.insert(item.postId);
    QPointer<ThumbPipeline> guard(this);
    auto stop = stopFlag_;
    decoders_.start([guard, stop, item, path, epoch]() mutable {
      if (stop->load(std::memory_order_acquire)) return;
      Platform::lowerWorkerThreadPriority();
      QFile f(path);
      if (f.exists()) {
        const qint64 sz = f.size();
        if (sz <= 0 || sz > kMaxThumbBytes) {
          QFile::remove(path);
        } else if (f.open(QIODevice::ReadOnly)) {
          QByteArray bytes = f.readAll();
          f.close();
          QImage img = decodeThumbBytes(bytes, item.targetWidthPx, item.targetHeightPx);
          if (!img.isNull()) {
            if (!guard || stop->load(std::memory_order_acquire)) return;
            QMetaObject::invokeMethod(
                guard,
                [guard, postId = item.postId, img = std::move(img), epoch, urls = std::move(item.urls),
                 tw = item.targetWidthPx, th = item.targetHeightPx]() mutable {
                  if (guard) guard->deliverDecoded(postId, std::move(img), epoch, std::move(urls), 1, tw, th, true);
                },
                Qt::QueuedConnection);
            return;
          }
          // Self-heal corrupt disk cache file so future fetches succeed cleanly.
          QFile::remove(path);
        }
      }
      if (!guard || stop->load(std::memory_order_acquire)) return;
      QMetaObject::invokeMethod(
          guard,
          [guard, item = std::move(item), epoch]() mutable {
            if (guard) guard->deliverDiskMiss(std::move(item), epoch);
          },
          Qt::QueuedConnection);
    });
    return;
  }

  startHttpFetch(item);
}

void ThumbPipeline::deliverDiskMiss(ThumbDemandItem item, quint64 epoch) {
  if (epoch != clearEpoch_) return;
  decoding_.remove(item.postId);
  diskMissedIds_.insert(item.postId);
  if (!wantedIds_.contains(item.postId) || cache_.contains(item.postId) || failed_.contains(item.postId) ||
      inFlight_.contains(item.postId)) {
    pump();
    return;
  }
  if (inFlight_.size() >= maxConcurrentHttp_) {
    item.diskChecked = true;
    queue_.push_back(std::move(item));
    return;
  }
  startHttpFetch(item);
  pump();
}

void ThumbPipeline::startHttpFetch(const ThumbDemandItem &item) {
  const QUrl url(item.urls.first());
  if (!url.isValid() || !policy_.isAllowedMediaUrl(url)) {
    tryNextFallback(item.postId, item.urls, 1, item.targetWidthPx, item.targetHeightPx);
    return;
  }

  ActiveFetch af;
  af.postId = item.postId;
  af.urls = item.urls;
  af.urlIndex = 0;
  af.targetW = item.targetWidthPx;
  af.targetH = item.targetHeightPx;
  inFlight_.insert(item.postId, std::move(af));
  sendHop(item.postId, url, 0);
}

void ThumbPipeline::sendHop(qint64 postId, const QUrl &url, int hopCount) {
  auto it = inFlight_.find(postId);
  if (it == inFlight_.end()) return;
  it->hopCount = hopCount;

  QNetworkRequest req = makeSecureRequest(url, true);
  QNetworkReply *reply = nam_.get(req);
  it->reply = reply;

  auto buf = std::make_shared<QByteArray>();
  auto overflow = std::make_shared<bool>(false);

  connect(reply, &QNetworkReply::metaDataChanged, this, [reply, overflow]() {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status >= 400) {
      *overflow = true;
      reply->abort();
      return;
    }
    const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
    if (cl.isValid() && cl.toLongLong() > kMaxThumbBytes) {
      *overflow = true;
      reply->abort();
    }
  });

  connect(reply, &QNetworkReply::readyRead, this, [reply, buf, overflow]() {
    if (*overflow) return;
    const qint64 room = kMaxThumbBytes - buf->size();
    const QByteArray chunk = reply->read(room + 1);
    if (chunk.size() > room) {
      *overflow = true;
      reply->abort();
      return;
    }
    buf->append(chunk);
  });

  connect(reply, &QNetworkReply::finished, this, [this, postId, url, hopCount, reply, buf, overflow]() {
    reply->deleteLater();
    auto it = inFlight_.find(postId);
    if (it == inFlight_.end() || it->reply != reply) return;
    it->reply = nullptr;

    if (!*overflow && reply->bytesAvailable() > 0) {
      const qint64 room = kMaxThumbBytes - buf->size();
      const QByteArray tail = reply->read(room + 1);
      if (tail.size() <= room) buf->append(tail);
      else *overflow = true;
    }

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QVariant redir = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
    const QByteArray locHeader = reply->rawHeader("Location");
    const auto err = reply->error();

    if (isRedirectStatus(status)) {
      const QUrl loc = parseRedirectLocation(redir, locHeader);
      QUrl resolved;
      if (validateRedirect(url, loc, "GET", true, hopCount, policy_, &resolved).isEmpty()) {
        sendHop(postId, resolved, hopCount + 1);
        return;
      }
    }

    const QStringList urls = it->urls;
    const int nextIdx = it->urlIndex + 1;
    const int tw = it->targetW;
    const int th = it->targetH;
    inFlight_.erase(it);

    if (!*overflow && err == QNetworkReply::NoError && status >= 200 && status < 300 && !buf->isEmpty()) {
      // Save raw bytes to disk thumbnail cache atomically on the worker thread (first URL).
      QString diskSavePath;
      if (!diskCacheDir_.isEmpty() && nextIdx == 1 && !urls.isEmpty()) {
        const QString key = QString::fromLatin1(QCryptographicHash::hash(urls.first().toUtf8(), QCryptographicHash::Sha256).toHex());
        diskSavePath = QDir(diskCacheDir_).filePath(key);
      }
      decoding_.insert(postId);
      decodeAsync(postId, std::move(*buf), tw, th, urls, nextIdx, std::move(diskSavePath));
    } else {
      tryNextFallback(postId, urls, nextIdx, tw, th);
    }
    pump();
  });
}

void ThumbPipeline::tryNextFallback(qint64 postId, const QStringList &urls, int nextIdx, int targetW, int targetH) {
  if (nextIdx < urls.size()) {
    const QUrl url(urls[nextIdx]);
    if (url.isValid() && policy_.isAllowedMediaUrl(url)) {
      ActiveFetch af;
      af.postId = postId;
      af.urls = urls;
      af.urlIndex = nextIdx;
      af.targetW = targetW;
      af.targetH = targetH;
      inFlight_.insert(postId, std::move(af));
      sendHop(postId, url, 0);
      return;
    }
    tryNextFallback(postId, urls, nextIdx + 1, targetW, targetH);
    return;
  }
  failed_.insert(postId);
  emit failed(postId);
}

void ThumbPipeline::decodeAsync(qint64 postId, QByteArray bytes, int targetW, int targetH,
                                QStringList fallbackUrls, int nextIdx, QString diskSavePath) {
  const quint64 epoch = clearEpoch_;
  QPointer<ThumbPipeline> guard(this);
  auto stop = stopFlag_;
  decoders_.start([guard, stop, postId, bytes = std::move(bytes), targetW, targetH, epoch,
                   fallbackUrls = std::move(fallbackUrls), nextIdx, diskSavePath = std::move(diskSavePath)]() mutable {
    if (stop->load(std::memory_order_acquire)) return;
    Platform::lowerWorkerThreadPriority();
    QImage img = decodeThumbBytes(bytes, targetW, targetH);
    bool savedToDisk = false;
    if (!img.isNull() && !diskSavePath.isEmpty() && !stop->load(std::memory_order_acquire)) {
      savedToDisk = writeThumbAtomic(diskSavePath, bytes);
    }
    if (!guard || stop->load(std::memory_order_acquire)) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, postId, img = std::move(img), epoch, fallbackUrls = std::move(fallbackUrls), nextIdx, targetW, targetH,
         savedToDisk]() mutable {
          if (guard) {
            guard->deliverDecoded(postId, std::move(img), epoch, std::move(fallbackUrls), nextIdx, targetW, targetH,
                                  savedToDisk);
          }
        },
        Qt::QueuedConnection);
  });
}

void ThumbPipeline::deliverDecoded(qint64 postId, QImage img, quint64 epoch, QStringList fallbackUrls,
                                   int nextIdx, int targetW, int targetH, bool savedToDisk) {
  if (epoch != clearEpoch_) return;
  decoding_.remove(postId);
  if (savedToDisk) diskMissedIds_.remove(postId);
  if (img.isNull()) {
    if (!wantedIds_.contains(postId) || cache_.contains(postId) || failed_.contains(postId) || inFlight_.contains(postId)) {
      pump();
      return;
    }
    if (nextIdx < fallbackUrls.size() && inFlight_.size() >= maxConcurrentHttp_) {
      queue_.push_back({postId, fallbackUrls.mid(nextIdx), targetW, targetH, true});
      pump();
      return;
    }
    tryNextFallback(postId, fallbackUrls, nextIdx, targetW, targetH);
    pump();
    return;
  }
  const qint64 bytes = qint64(img.sizeInBytes());
  auto existing = cache_.find(postId);
  if (existing != cache_.end()) totalBytes_ -= existing->bytes;
  cache_.insert(postId, {std::move(img), bytes, ++clock_});
  totalBytes_ += bytes;
  trimCache();
  emit ready(postId);
  pump();
}

void ThumbPipeline::trimCache() {
  if (totalBytes_ <= budgetBytes_) return;
  struct Victim {
    qint64 id;
    qint64 touched;
    qint64 bytes;
  };
  std::vector<Victim> victims;
  victims.reserve(size_t(cache_.size()));
  for (auto it = cache_.constBegin(); it != cache_.constEnd(); ++it) {
    victims.push_back({it.key(), it->touched, it->bytes});
  }
  std::sort(victims.begin(), victims.end(), [](const Victim &a, const Victim &b) { return a.touched < b.touched; });
  // Trim down to 85% budget in one pass to avoid O(N log N) sorting on every subsequent decode.
  const qint64 targetBytes = budgetBytes_ * 85 / 100;
  for (const auto &v : victims) {
    if (totalBytes_ <= targetBytes) break;
    cache_.remove(v.id);
    totalBytes_ -= v.bytes;
  }
}

}  // namespace libfurry
