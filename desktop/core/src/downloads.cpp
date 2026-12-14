#include "downloads.h"

#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QPointer>
#include <QRegularExpression>
#include <QUuid>
#include <algorithm>

#ifndef Q_OS_WIN
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace libfurry {

static bool isValidMd5Hex(const QString &md5) {
  if (md5.size() != 32) return false;
  for (QChar c : md5) {
    const ushort u = c.unicode();
    if (!((u >= '0' && u <= '9') || (u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F'))) return false;
  }
  return true;
}

QString safeDownloadNamePart(const QString &raw) {
  QString norm = raw.normalized(QString::NormalizationForm_KC);
  QString out;
  out.reserve(norm.size());
  for (QChar c : norm) {
    if (c.isLetterOrNumber() || c == QLatin1Char('_') || c == QLatin1Char('-')) {
      out.append(c);
    } else {
      out.append(QLatin1Char('_'));
    }
  }
  while (out.startsWith(QLatin1Char('_'))) out.remove(0, 1);
  while (out.endsWith(QLatin1Char('_'))) out.chop(1);
  if (out.size() > 72) out.truncate(72);
  while (out.endsWith(QLatin1Char('_'))) out.chop(1);
  return out.isEmpty() ? QStringLiteral("unknown") : out;
}

QString buildDownloadFilename(const PostDetail &detail) {
  QString artist;
  const QStringList artists = detail.tags.value(QStringLiteral("artist"));
  for (const QString &a : artists) {
    if (a != QLatin1String("conditional_dnp") && a != QLatin1String("sound_warning") &&
        a != QLatin1String("epilepsy_warning") && a != QLatin1String("avoid_posting")) {
      artist = a;
      break;
    }
  }
  if (artist.isEmpty() && !artists.isEmpty()) artist = artists.first();
  if (artist.isEmpty()) artist = detail.uploader;  // Fix bug #1: detail.uploader already prefers uploader_name!

  QString species;
  const QStringList sp = detail.tags.value(QStringLiteral("species"));
  if (!sp.isEmpty()) species = sp.first();

  QString ext = detail.fileExt.toLower().trimmed();
  ext.remove(QRegularExpression(QStringLiteral("[^a-z0-9]")));
  if (ext.isEmpty()) ext = QStringLiteral("bin");

  return QStringLiteral("%1_%2_e621_%3.%4")
      .arg(safeDownloadNamePart(artist), safeDownloadNamePart(species), QString::number(detail.id), ext);
}

struct DownloadManager::PartFileWriter : std::enable_shared_from_this<PartFileWriter> {
  static constexpr qint64 kMaxQueuedBytes = 2LL * 1024 * 1024;

  struct FinalizeOutcome {
    bool ok = false;
    bool existed = false;
    bool aborted = false;
    QString error;
  };

  QString folder;
  QString partPath;
  QString destPath;
  QPointer<DownloadManager> manager;
  QThreadPool *pool = nullptr;

  std::mutex mu;
  QFile file;
  QCryptographicHash md5{QCryptographicHash::Md5};
  std::deque<QByteArray> chunks;
  qint64 queuedBytes = 0;
  qint64 writtenBytes = 0;
  bool opened = false;
  bool everCreated = false;
  bool workerRunning = false;
  bool backpressured = false;
  bool abortRequested = false;
  bool finishRequested = false;
  bool failed = false;
  QString failReason;
  qint64 expectedFileSize = 0;
  qint64 expectedTotal = 0;
  QString expectedMd5;

  std::function<void()> onDrainReady;
  std::function<void(const QString &err)> onWriteError;
  std::function<void(FinalizeOutcome)> onFinalized;

  bool isBackpressured() {
    std::lock_guard<std::mutex> lk(mu);
    return backpressured;
  }

  bool enqueue(QByteArray chunk) {
    bool needSchedule = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      if (abortRequested || failed || finishRequested) return false;
      queuedBytes += chunk.size();
      chunks.push_back(std::move(chunk));
      if (queuedBytes >= kMaxQueuedBytes) backpressured = true;
      if (!workerRunning) {
        workerRunning = true;
        needSchedule = true;
      }
    }
    if (needSchedule) scheduleWorker();
    return true;
  }

  void abortAsync() {
    bool needSchedule = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      abortRequested = true;
      chunks.clear();
      queuedBytes = 0;
      backpressured = false;
      onDrainReady = {};
      onWriteError = {};
      onFinalized = {};
      if (!workerRunning && (opened || everCreated)) {
        workerRunning = true;
        needSchedule = true;
      }
    }
    if (needSchedule) scheduleWorker();
  }

  void finishAndFinalizeAsync(qint64 expFileSize, qint64 expTotal, QString expMd5,
                              std::function<void(FinalizeOutcome)> cb) {
    bool needSchedule = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      expectedFileSize = expFileSize;
      expectedTotal = expTotal;
      expectedMd5 = std::move(expMd5);
      onFinalized = std::move(cb);
      finishRequested = true;
      if (!workerRunning) {
        workerRunning = true;
        needSchedule = true;
      }
    }
    if (needSchedule) scheduleWorker();
  }

  void scheduleWorker() {
    if (!pool) return;
    auto self = shared_from_this();
    pool->start([self = std::move(self)]() { self->runWorker(); });
  }

  void runWorker() {
    for (;;) {
      std::deque<QByteArray> batch;
      bool doAbort = false;
      bool doFinish = false;
      bool alreadyFailed = false;
      QString existingErr;
      qint64 expFileSize = 0;
      qint64 expTotal = 0;
      QString expMd5;
      std::function<void(FinalizeOutcome)> finCb;

      {
        std::lock_guard<std::mutex> lk(mu);
        if (abortRequested) {
          doAbort = true;
          chunks.clear();
          queuedBytes = 0;
          finCb = std::move(onFinalized);
        } else if (failed) {
          alreadyFailed = true;
          existingErr = failReason;
          chunks.clear();
          queuedBytes = 0;
          if (finishRequested) {
            doFinish = true;
            finCb = std::move(onFinalized);
          }
        } else if (!chunks.empty()) {
          batch.swap(chunks);
        } else if (finishRequested) {
          doFinish = true;
          expFileSize = expectedFileSize;
          expTotal = expectedTotal;
          expMd5 = expectedMd5;
          finCb = std::move(onFinalized);
        } else {
          workerRunning = false;
          return;
        }
      }

      if (doAbort) {
        if (file.isOpen()) file.close();
        bool needRemove = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          opened = false;
          needRemove = everCreated;
          everCreated = false;
          onDrainReady = {};
          onWriteError = {};
          onFinalized = {};
          workerRunning = false;
        }
        if (needRemove) QFile::remove(partPath);
        if (finCb && manager) {
          QPointer<DownloadManager> mgr = manager;
          QMetaObject::invokeMethod(
              mgr,
              [mgr, cb = std::move(finCb)]() mutable {
                if (mgr) cb({false, false, true, {}});
              },
              Qt::QueuedConnection);
        }
        return;
      }

      if (alreadyFailed) {
        if (file.isOpen()) file.close();
        bool needRemove = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          opened = false;
          needRemove = everCreated;
          everCreated = false;
          onDrainReady = {};
          onWriteError = {};
          onFinalized = {};
          workerRunning = false;
        }
        if (needRemove) QFile::remove(partPath);
        if (doFinish && finCb && manager) {
          QPointer<DownloadManager> mgr = manager;
          QMetaObject::invokeMethod(
              mgr,
              [mgr, cb = std::move(finCb), existingErr]() mutable {
                if (mgr) cb({false, false, false, existingErr});
              },
              Qt::QueuedConnection);
        }
        return;
      }

      if (!batch.empty()) {
        bool isOpened = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          isOpened = opened;
        }
        if (!isOpened) {
          QDir().mkpath(folder);
          file.setFileName(partPath);
          if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
            const QString err = QStringLiteral("Could not create temp file: ") + file.errorString();
            std::function<void(const QString &)> errCb;
            {
              std::lock_guard<std::mutex> lk(mu);
              failed = true;
              failReason = err;
              chunks.clear();
              queuedBytes = 0;
              errCb = onWriteError;
            }
            if (errCb && manager) {
              QPointer<DownloadManager> mgr = manager;
              QMetaObject::invokeMethod(
                  mgr,
                  [mgr, errCb = std::move(errCb), err]() mutable {
                    if (mgr) errCb(err);
                  },
                  Qt::QueuedConnection);
            }
            continue;
          }
          file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
          {
            std::lock_guard<std::mutex> lk(mu);
            opened = true;
            everCreated = true;
          }
        }

        qint64 batchBytes = 0;
        bool writeFailed = false;
        QString writeErr;
        bool abortedMidBatch = false;
        for (const QByteArray &chunk : batch) {
          {
            std::lock_guard<std::mutex> lk(mu);
            if (abortRequested) {
              abortedMidBatch = true;
              break;
            }
          }
          if (file.write(chunk) != chunk.size()) {
            writeFailed = true;
            writeErr = QStringLiteral("Disk write failed: ") + file.errorString();
            break;
          }
          md5.addData(chunk);
          writtenBytes += chunk.size();
          batchBytes += chunk.size();
        }

        if (abortedMidBatch) continue;

        if (writeFailed) {
          std::function<void(const QString &)> errCb;
          {
            std::lock_guard<std::mutex> lk(mu);
            failed = true;
            failReason = writeErr;
            chunks.clear();
            queuedBytes = 0;
            errCb = onWriteError;
          }
          if (errCb && manager) {
            QPointer<DownloadManager> mgr = manager;
            QMetaObject::invokeMethod(
                mgr,
                [mgr, errCb = std::move(errCb), writeErr]() mutable {
                  if (mgr) errCb(writeErr);
                },
                Qt::QueuedConnection);
          }
          continue;
        }

        std::function<void()> drainCb;
        {
          std::lock_guard<std::mutex> lk(mu);
          queuedBytes = std::max<qint64>(0, queuedBytes - batchBytes);
          if (backpressured && queuedBytes <= kMaxQueuedBytes / 2) {
            backpressured = false;
            drainCb = onDrainReady;
          }
        }
        if (drainCb && manager) {
          QPointer<DownloadManager> mgr = manager;
          QMetaObject::invokeMethod(
              mgr,
              [mgr, drainCb = std::move(drainCb)]() mutable {
                if (mgr) drainCb();
              },
              Qt::QueuedConnection);
        }
        continue;
      }

      if (doFinish) {
        QString err;
        bool isOpened = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          isOpened = opened;
        }
        if (isOpened) {
          if (!file.flush() || file.error() != QFileDevice::NoError) {
            err = QStringLiteral("Disk flush failed: ") + file.errorString();
          }
          file.close();
          std::lock_guard<std::mutex> lk(mu);
          opened = false;
        }

        bool wasAborted = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          wasAborted = abortRequested;
        }
        if (wasAborted) {
          bool needRemove = false;
          {
            std::lock_guard<std::mutex> lk(mu);
            needRemove = everCreated;
            everCreated = false;
            onDrainReady = {};
            onWriteError = {};
            onFinalized = {};
            workerRunning = false;
          }
          if (needRemove) QFile::remove(partPath);
          if (finCb && manager) {
            QPointer<DownloadManager> mgr = manager;
            QMetaObject::invokeMethod(
                mgr,
                [mgr, cb = std::move(finCb)]() mutable {
                  if (mgr) cb({false, false, true, {}});
                },
                Qt::QueuedConnection);
          }
          return;
        }

        if (err.isEmpty() && writtenBytes <= 0) err = QStringLiteral("Downloaded file was empty");
        if (err.isEmpty() && expFileSize > 0 && writtenBytes != expFileSize) {
          err = QStringLiteral("Download incomplete");
        }
        if (err.isEmpty() && expTotal > 0 && writtenBytes != expTotal) {
          err = QStringLiteral("Download incomplete");
        }
        if (err.isEmpty() && isValidMd5Hex(expMd5)) {
          const QString actualMd5 = QString::fromLatin1(md5.result().toHex());
          if (actualMd5.compare(expMd5, Qt::CaseInsensitive) != 0) {
            err = QStringLiteral("MD5 checksum mismatch");
          }
        }

        FinalizeOutcome out;
        if (!err.isEmpty()) {
          bool needRemove = false;
          {
            std::lock_guard<std::mutex> lk(mu);
            needRemove = everCreated;
            everCreated = false;
          }
          if (needRemove) QFile::remove(partPath);
          out.error = err;
        } else {
          bool existed = false;
          QString finErr;
          const bool finalized = DownloadManager::finalizeTempFile(partPath, destPath, &existed, &finErr);
          {
            std::lock_guard<std::mutex> lk(mu);
            everCreated = false;
          }
          out.ok = finalized;
          out.existed = existed;
          out.error = finErr;
        }

        {
          std::lock_guard<std::mutex> lk(mu);
          onDrainReady = {};
          onWriteError = {};
          onFinalized = {};
          workerRunning = false;
        }
        if (finCb && manager) {
          QPointer<DownloadManager> mgr = manager;
          QMetaObject::invokeMethod(
              mgr,
              [mgr, cb = std::move(finCb), out = std::move(out)]() mutable {
                if (mgr) cb(std::move(out));
              },
              Qt::QueuedConnection);
        }
        return;
      }
    }
  }
};

DownloadManager::DownloadManager(E621Client *api, AccountTokenFn accountTokenFn, QObject *parent)
    : QObject(parent), api_(api), accountTokenFn_(std::move(accountTokenFn)) {
  ioPool_.setMaxThreadCount(kDownloadConcurrency);
  verifyPool_.setMaxThreadCount(2);
}

DownloadManager::~DownloadManager() {
  // Abort without running the finish handlers: they would finalize jobs, start queued ones and emit
  // signals into a window that is already being destroyed.
  const auto active = active_;
  for (const auto &aj : active) {
    aj->cancelled = true;
    aj->finalized = true;
    if (aj->cancel) aj->cancel->cancel();
    QNetworkReply *reply = aj->reply;
    aj->reply = nullptr;
    abortSilently(reply, this);
    if (aj->writer) {
      aj->writer->abortAsync();
      aj->writer.reset();
    } else if (!aj->partPath.isEmpty()) {
      QFile::remove(aj->partPath);
    }
  }
  ioPool_.waitForDone();
  verifyPool_.waitForDone();
}

void DownloadManager::setInitialJobs(QVector<DownloadJob> jobs) {
  jobs_ = std::move(jobs);
  pruneFinished();
}

void DownloadManager::invalidateFolderCache(const QString &folder) {
  folderIndex_.remove(QDir::cleanPath(QDir(folder).absolutePath()));
}

void DownloadManager::cleanupOrphansImpl(const QString &folder, const QSet<QString> &activePartsSnapshot) {
  if (folder.isEmpty()) return;
  QDir dir(QDir::cleanPath(QDir(folder).absolutePath()));
  if (!dir.exists()) return;
  static const QRegularExpression kPartRe(QStringLiteral("^\\..+_e621_\\d+\\.[^.]+\\.[a-f\\d-]{32,36}\\.part$"),
                                          QRegularExpression::CaseInsensitiveOption);
  for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Hidden)) {
    const QString absPath = QDir::cleanPath(fi.absoluteFilePath());
    if (kPartRe.match(fi.fileName()).hasMatch() && !activePartsSnapshot.contains(absPath)) {
      QFile::remove(absPath);
    }
  }
}

void DownloadManager::cleanupOrphans(const QString &folder) {
  cleanupOrphansImpl(folder, activeParts_);
}

void DownloadManager::cleanupOrphansAsync(const QString &folder) {
  if (folder.isEmpty()) return;
  const QSet<QString> snapshot = activeParts_;
  verifyPool_.start([folder, snapshot]() { cleanupOrphansImpl(folder, snapshot); });
}

void DownloadManager::findExistingPostFileAsync(std::shared_ptr<ActiveJob> aj, const QString &folder, qint64 postId,
                                                std::function<void(QString existingPath)> done) {
  const QString canonFolder = QDir::cleanPath(QDir(folder).absolutePath());
  auto it = folderIndex_.find(canonFolder);
  if (it != folderIndex_.end()) {
    const QString path = it->value(postId);
    if (path.isEmpty()) {
      done({});
      return;
    }
    QPointer<DownloadManager> guard(this);
    verifyPool_.start([guard, aj, canonFolder, postId, path, done = std::move(done)]() mutable {
      const bool exists = QFileInfo(path).isFile();
      if (!guard) return;
      QMetaObject::invokeMethod(
          guard,
          [guard, aj, canonFolder, postId, path, exists, done = std::move(done)]() mutable {
            if (!guard) return;
            if (aj->cancelled || (aj->cancel && aj->cancel->isCancelled())) {
              guard->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
              return;
            }
            if (!exists) {
              if (auto idxIt = guard->folderIndex_.find(canonFolder); idxIt != guard->folderIndex_.end()) {
                idxIt->remove(postId);
              }
              done({});
              return;
            }
            done(path);
          },
          Qt::QueuedConnection);
    });
    return;
  }

  // First time seeing this folder: index off the GUI thread so large folders on slow disks never stall UI!
  QPointer<DownloadManager> guard(this);
  verifyPool_.start([guard, aj, canonFolder, postId, done = std::move(done)]() mutable {
    QHash<qint64, QString> idx;
    QDir dir(canonFolder);
    static const QRegularExpression kPostRe(QStringLiteral("_e621_(\\d+)\\.[^.]+$"));
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot)) {
      // Fix bug #21: only index regular files (skip directories matching pattern!).
      if (!fi.isFile()) continue;
      const auto m = kPostRe.match(fi.fileName());
      if (m.hasMatch()) {
        idx.insert(m.captured(1).toLongLong(), QDir::cleanPath(fi.absoluteFilePath()));
      }
    }
    if (!guard) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, aj, canonFolder, postId, idx = std::move(idx), done = std::move(done)]() mutable {
          if (!guard) return;
          if (aj->cancelled || (aj->cancel && aj->cancel->isCancelled())) {
            guard->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
            return;
          }
          auto existingIt = guard->folderIndex_.find(canonFolder);
          if (existingIt == guard->folderIndex_.end()) {
            existingIt = guard->folderIndex_.insert(canonFolder, std::move(idx));
          } else {
            // Merge any files recorded while the scan was in flight.
            for (auto k = idx.constBegin(); k != idx.constEnd(); ++k) {
              if (!existingIt->contains(k.key())) existingIt->insert(k.key(), k.value());
            }
          }
          done(existingIt->value(postId));
        },
        Qt::QueuedConnection);
  });
}

void DownloadManager::recordFolderFile(const QString &folder, qint64 postId, const QString &fullPath) {
  const QString canonFolder = QDir::cleanPath(QDir(folder).absolutePath());
  auto it = folderIndex_.find(canonFolder);
  if (it != folderIndex_.end()) it->insert(postId, QDir::cleanPath(fullPath));
}

bool DownloadManager::verifyFileMd5AndSize(const QString &filePath, qint64 expectedSize, const QString &expectedMd5,
                                           QString *reasonOut, const CancelTokenPtr &cancel) {
  QFileInfo fi(filePath);
  if (!fi.exists() || !fi.isFile()) {
    if (reasonOut) *reasonOut = QStringLiteral("missing");
    return false;
  }
  if (fi.size() <= 0 || (expectedSize > 0 && fi.size() != expectedSize)) {
    if (reasonOut) *reasonOut = QStringLiteral("incomplete");
    return false;
  }
  if (isValidMd5Hex(expectedMd5)) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
      if (reasonOut) *reasonOut = QStringLiteral("unreadable");
      return false;
    }
    QCryptographicHash hash(QCryptographicHash::Md5);
    QByteArray buf(256 * 1024, Qt::Uninitialized);
    for (;;) {
      if (cancel && cancel->isCancelled()) {
        if (reasonOut) *reasonOut = QStringLiteral("cancelled");
        return false;
      }
      const qint64 n = f.read(buf.data(), buf.size());
      if (n < 0) {
        if (reasonOut) *reasonOut = QStringLiteral("unreadable");
        return false;
      }
      if (n == 0) break;
      hash.addData(QByteArrayView(buf.constData(), n));
    }
    if (QString::fromLatin1(hash.result().toHex()).compare(expectedMd5, Qt::CaseInsensitive) != 0) {
      if (reasonOut) *reasonOut = QStringLiteral("damaged");
      return false;
    }
  }
  return true;
}

void DownloadManager::verifyFileMd5AndSizeAsync(std::shared_ptr<ActiveJob> aj, const QString &filePath,
                                                qint64 expectedSize, const QString &expectedMd5,
                                                std::function<void(bool ok, const QString &reason)> done) {
  QPointer<DownloadManager> guard(this);
  verifyPool_.start([guard, aj, filePath, expectedSize, expectedMd5, done = std::move(done)]() mutable {
    QString reason;
    const bool cancelled = aj->cancel && aj->cancel->isCancelled();
    const bool ok = !cancelled && verifyFileMd5AndSize(filePath, expectedSize, expectedMd5, &reason, aj->cancel);
    if (!guard) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, aj, ok, reason = std::move(reason), done = std::move(done)]() mutable {
          if (!guard) return;
          if (aj->cancelled || (aj->cancel && aj->cancel->isCancelled())) {
            guard->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
            return;
          }
          done(ok, reason);
        },
        Qt::QueuedConnection);
  });
}

bool DownloadManager::finalizeTempFile(const QString &partPath, const QString &destPath, bool *existedOut, QString *errorOut) {
  if (existedOut) *existedOut = false;
#ifndef Q_OS_WIN
  const QByteArray src = QFile::encodeName(partPath);
  const QByteArray dst = QFile::encodeName(destPath);
  // Restore normal readable permissions before making visible (fixes restrictive 0600 bug #2).
  ::chmod(src.constData(), 0644);
  if (::link(src.constData(), dst.constData()) == 0) {
    ::unlink(src.constData());
    return true;
  }
  if (errno == EEXIST) {
    ::unlink(src.constData());
    if (existedOut) *existedOut = true;
    return false;
  }
  // Fix bug #2: fallback on filesystems without hard-link support (exFAT, FAT32, SMB/CIFS).
  if (errno == ENOTSUP || errno == EPERM || errno == EXDEV || errno == EOPNOTSUPP) {
#ifdef Q_OS_MACOS
    if (::renamex_np(src.constData(), dst.constData(), RENAME_EXCL) == 0) {
      return true;
    }
    if (errno == EEXIST) {
      ::unlink(src.constData());
      if (existedOut) *existedOut = true;
      return false;
    }
    if (errno == ENOTSUP || errno == EINVAL || errno == EOPNOTSUPP) {
#elif defined(RENAME_NOREPLACE) && defined(Q_OS_LINUX)
    if (::renameat2(AT_FDCWD, src.constData(), AT_FDCWD, dst.constData(), RENAME_NOREPLACE) == 0) {
      return true;
    }
    if (errno == EEXIST) {
      ::unlink(src.constData());
      if (existedOut) *existedOut = true;
      return false;
    }
    if (errno == ENOSYS || errno == EINVAL || errno == ENOTSUP || errno == EOPNOTSUPP) {
#endif
      struct stat st {};
      if (::lstat(dst.constData(), &st) == 0) {
        ::unlink(src.constData());
        if (existedOut) *existedOut = true;
        return false;
      }
      if (::rename(src.constData(), dst.constData()) == 0) {
        return true;
      }
#if defined(Q_OS_MACOS) || (defined(RENAME_NOREPLACE) && defined(Q_OS_LINUX))
    }
#endif
  }
  if (errorOut) *errorOut = QString::fromLocal8Bit(std::strerror(errno));
  ::unlink(src.constData());
  return false;
#else
  if (QFile::exists(destPath)) {
    QFile::remove(partPath);
    if (existedOut) *existedOut = true;
    return false;
  }
  if (!QFile::rename(partPath, destPath)) {
    QFile::remove(partPath);
    if (errorOut) *errorOut = QStringLiteral("Could not move completed download");
    return false;
  }
  return true;
#endif
}

DownloadJob *DownloadManager::findJob(const QString &jobId) {
  for (DownloadJob &j : jobs_) {
    if (j.id == jobId) return &j;
  }
  return nullptr;
}

bool DownloadManager::removeFinished(const QString &jobId) {
  for (int i = 0; i < jobs_.size(); ++i) {
    if (jobs_[i].id == jobId) {
      if (jobs_[i].isActive()) return false;
      jobs_.removeAt(i);
      return true;
    }
  }
  return false;
}

int DownloadManager::clearFinished() {
  const auto before = jobs_.size();
  jobs_.erase(std::remove_if(jobs_.begin(), jobs_.end(), [](const DownloadJob &j) { return !j.isActive(); }), jobs_.end());
  return int(before - jobs_.size());
}

void DownloadManager::pruneFinished() {
  int finished = 0;
  for (const auto &j : jobs_) {
    if (!j.isActive()) ++finished;
  }
  if (finished <= kMaxFinishedDownloads) return;
  int toDrop = finished - kMaxFinishedDownloads;
  QVector<DownloadJob> kept;
  kept.reserve(jobs_.size() - toDrop);
  for (const auto &j : jobs_) {
    if (!j.isActive() && toDrop > 0) {
      --toDrop;
      continue;
    }
    kept.push_back(j);
  }
  jobs_ = std::move(kept);
}

QString DownloadManager::enqueue(qint64 postId, const QString &folder, bool combined, qint64 accountRevision, QString *errorOut) {
  if (postId <= 0 || folder.isEmpty()) {
    if (errorOut) *errorOut = QStringLiteral("Choose a download folder first");
    return {};
  }
  if (int(waiting_.size()) + active_.size() >= kMaxDownloads) {
    if (errorOut) *errorOut = QStringLiteral("Download queue is full");
    return {};
  }

  DownloadJob job;
  job.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
  job.postId = postId;
  job.folder = folder;
  job.combined = combined;
  job.accountRevision = combined ? accountRevision : -1;
  job.status = DownloadStatus::Waiting;
  jobs_.push_back(job);
  pruneFinished();

  auto aj = std::make_shared<ActiveJob>();
  aj->id = job.id;
  aj->postId = postId;
  aj->folder = folder;
  aj->combined = combined;
  aj->accountRevision = accountRevision;
  aj->capturedAccountToken = accountTokenFn_ ? accountTokenFn_() : QString();
  aj->cancel = makeCancelToken();

  waiting_.push_back(aj);
  emit jobUpdated(job);
  pump();
  return job.id;
}

void DownloadManager::cancel(const QString &jobId) {
  // Check waiting queue
  for (auto it = waiting_.begin(); it != waiting_.end(); ++it) {
    if ((*it)->id == jobId) {
      auto aj = *it;
      waiting_.erase(it);
      aj->cancelled = true;
      aj->cancel->cancel();
      finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
      return;
    }
  }
  // Check active map
  auto it = active_.find(jobId);
  if (it != active_.end()) {
    auto aj = *it;
    aj->cancelled = true;
    aj->cancel->cancel();
    if (aj->stallTimer) aj->stallTimer->stop();
    if (aj->writer) aj->writer->abortAsync();
    if (aj->reply) {
      aj->reply->abort();
    } else if (aj->finalizing) {
      finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
    }
    if (api_) api_->abortActiveIfStale();
  }
}

void DownloadManager::pump() {
  while (active_.size() < kDownloadConcurrency && !waiting_.empty()) {
    auto aj = waiting_.front();
    waiting_.pop_front();
    if (aj->cancelled) continue;
    active_.insert(aj->id, aj);
    if (auto *j = findJob(aj->id)) {
      j->status = DownloadStatus::Running;
      emit jobUpdated(*j);
    }
    runJob(aj);
  }
}

void DownloadManager::appendResult(const QString &jobId, const QString &msg) {
  if (msg.isEmpty()) return;
  if (auto *j = findJob(jobId)) {
    j->result.push_back(msg);
    emit jobUpdated(*j);
  }
}

void DownloadManager::finalizeJob(std::shared_ptr<ActiveJob> aj, DownloadStatus status, const QString &message) {
  if (aj->finalized) return;
  aj->finalized = true;
  aj->finalizing = false;
  if (aj->stallTimer) {
    aj->stallTimer->stop();
    aj->stallTimer->deleteLater();
    aj->stallTimer = nullptr;
  }
  if (aj->writer) {
    aj->writer->abortAsync();
    aj->writer.reset();
  }
  if (!aj->partPath.isEmpty()) {
    activeParts_.remove(aj->partPath);
    aj->partPath.clear();
  }
  active_.remove(aj->id);
  if (auto *j = findJob(aj->id)) {
    if (!message.isEmpty()) j->result.push_back(message);
    j->status = status;
    if (status == DownloadStatus::Complete) j->fraction = 1.0;
    emit jobUpdated(*j);
  }
  pruneFinished();
  pump();
}

void DownloadManager::runJob(std::shared_ptr<ActiveJob> aj) {
  QPointer<DownloadManager> guard(this);
  // Fix bug #9: fetch detail without pinning to current auth for plain downloads so account switches don't abort them.
  api_->detail(aj->postId, [guard, aj](std::optional<PostDetail> detail, const QString &err) {
    if (!guard) return;
    DownloadManager *self = guard.data();
    if (aj->cancelled) {
      self->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
      return;
    }
    if (!detail || !err.isEmpty()) {
      self->appendResult(aj->id, err.isEmpty() ? QStringLiteral("Could not fetch post details") : err);
      if (aj->combined) self->runCombinedReactions(aj, false);
      else self->finalizeJob(aj, DownloadStatus::Failed);
      return;
    }

    // Check existing file in download folder off the GUI thread (both readdir & MD5!)
    self->findExistingPostFileAsync(aj, aj->folder, aj->postId, [guard, aj, detail = *detail](QString existing) {
      if (!guard) return;
      DownloadManager *self2 = guard.data();
      if (aj->cancelled) {
        self2->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
        return;
      }
      if (!existing.isEmpty()) {
        self2->verifyFileMd5AndSizeAsync(aj, existing, detail.fileSize, detail.fileMd5,
                                         [guard, aj](bool ok, const QString &reason) {
                                           if (!guard) return;
                                           if (ok) {
                                             guard->appendResult(aj->id, QStringLiteral("Already saved"));
                                             if (aj->combined) guard->runCombinedReactions(aj, true);
                                             else guard->finalizeJob(aj, DownloadStatus::Complete);
                                           } else {
                                             guard->appendResult(aj->id, QStringLiteral("Existing file #%1 is %2")
                                                                             .arg(aj->postId)
                                                                             .arg(reason));
                                             if (aj->combined) guard->runCombinedReactions(aj, false);
                                             else guard->finalizeJob(aj, DownloadStatus::Failed);
                                           }
                                         });
        return;
      }

      const QUrl mediaUrl(detail.fileUrl);
      if (!mediaUrl.isValid() || !self2->api_->networkPolicy().isAllowedMediaUrl(mediaUrl)) {
        self2->appendResult(aj->id, QStringLiteral("Post media URL is unavailable or blocked"));
        if (aj->combined) self2->runCombinedReactions(aj, false);
        else self2->finalizeJob(aj, DownloadStatus::Failed);
        return;
      }
      if (detail.fileSize > self2->maxMediaBytes_) {
        self2->appendResult(aj->id, QStringLiteral("Download exceeds size limit"));
        if (aj->combined) self2->runCombinedReactions(aj, false);
        else self2->finalizeJob(aj, DownloadStatus::Failed);
        return;
      }
      self2->downloadMediaHop(aj, detail, mediaUrl, 0);
    });
  }, /*useAuth=*/false, std::nullopt, std::nullopt, aj->cancel);
}

void DownloadManager::downloadMediaHop(std::shared_ptr<ActiveJob> aj, const PostDetail &detail,
                                       const QUrl &url, int hopCount) {
  if (aj->cancelled) {
    finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
    return;
  }
  aj->stalled = false;
  aj->finalizing = false;
  QNetworkRequest req = makeSecureRequest(url, true);
  req.setTransferTimeout(0);  // Handled by inactivity stall timer below.
  QNetworkReply *reply = nam_.get(req);
  reply->setReadBufferSize(256 * 1024);
  aj->reply = reply;

  const QString canonFolder = QDir::cleanPath(QDir(aj->folder).absolutePath());
  const QString filename = buildDownloadFilename(detail);
  const QString destPath = QDir::cleanPath(QDir(canonFolder).filePath(filename));
  const QString partPath = QDir::cleanPath(QDir(canonFolder).filePath(
      QStringLiteral(".%1.%2.part").arg(filename, QUuid::createUuid().toString(QUuid::WithoutBraces))));

  auto writer = std::make_shared<PartFileWriter>();
  writer->folder = canonFolder;
  writer->partPath = partPath;
  writer->destPath = destPath;
  writer->manager = this;
  writer->pool = &ioPool_;
  aj->writer = writer;

  auto received = std::make_shared<qint64>(0);
  auto expectedTotal = std::make_shared<qint64>(detail.fileSize > 0 ? detail.fileSize : 0);
  auto startedWriting = std::make_shared<bool>(false);
  auto failReason = std::make_shared<QString>();
  auto redirected = std::make_shared<bool>(false);

  if (!aj->stallTimer) {
    aj->stallTimer = new QTimer(this);
    aj->stallTimer->setSingleShot(true);
  }
  aj->stallTimer->disconnect();
  connect(aj->stallTimer, &QTimer::timeout, this, [aj, reply]() {
    if (!aj->cancelled) {
      aj->stalled = true;
      reply->abort();
    }
  });
  aj->stallTimer->start(stallTimeoutMs_);

  connect(reply, &QNetworkReply::metaDataChanged, this,
          [this, aj, reply, detail, expectedTotal, failReason, redirected]() {
            if (aj->stallTimer && !aj->cancelled) aj->stallTimer->start(stallTimeoutMs_);
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (isRedirectStatus(status)) {
              const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
              if (cl.isValid() && cl.toLongLong() > kErrorBodyBytes) {
                *failReason = QStringLiteral("Redirect body exceeded size limit");
                reply->abort();
                return;
              }
              *redirected = true;
              return;
            }
            if (status >= 300) {
              *failReason = QStringLiteral("Media server returned %1").arg(status);
              reply->abort();
              return;
            }
            // Fix bug #12: only compare Content-Length vs fileSize when response is not content-encoded,
            // but always enforce the maxMediaBytes_ cap when Content-Length is present.
            const bool encoded = !reply->rawHeader("Content-Encoding").trimmed().isEmpty() &&
                                 reply->rawHeader("Content-Encoding").trimmed().toLower() != "identity";
            const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
            if (cl.isValid()) {
              const qint64 len = cl.toLongLong();
              if (len <= 0 || len > maxMediaBytes_) {
                *failReason = QStringLiteral("Download exceeds size limit");
                reply->abort();
                return;
              }
              if (!encoded) {
                if (detail.fileSize > 0 && len != detail.fileSize) {
                  *failReason = QStringLiteral("Content-Length does not match expected file size");
                  reply->abort();
                  return;
                }
                *expectedTotal = len;
              }
            }
            if (auto *j = findJob(aj->id)) {
              j->totalBytes = *expectedTotal;
              emit jobUpdated(*j);
            }
          });

  auto writeChunk = [this, aj, reply, writer, partPath, received, expectedTotal, startedWriting, failReason](
                        bool ignoreBackpressure) -> bool {
    const qint64 limit = (*expectedTotal > 0) ? std::min(maxMediaBytes_, *expectedTotal) : maxMediaBytes_;
    while (reply->bytesAvailable() > 0) {
      if (!ignoreBackpressure && writer->isBackpressured()) break;
      const qint64 remaining = limit - *received;
      const QByteArray chunk = reply->read(std::min<qint64>(256 * 1024, std::max<qint64>(0, remaining) + 1));
      if (chunk.isEmpty()) break;
      if (chunk.size() > remaining) {
        *failReason = QStringLiteral("Download exceeded expected size");
        reply->abort();
        return false;
      }
      if (!*startedWriting) {
        *startedWriting = true;
        aj->partPath = partPath;
        activeParts_.insert(partPath);
      }
      const qint64 sz = chunk.size();
      if (!writer->enqueue(chunk)) {
        if (failReason->isEmpty()) *failReason = QStringLiteral("Disk write failed");
        reply->abort();
        return false;
      }
      *received += sz;
    }
    if (auto *j = findJob(aj->id)) {
      j->receivedBytes = *received;
      j->totalBytes = *expectedTotal;
      j->fraction = (*expectedTotal > 0) ? std::min(1.0, double(*received) / double(*expectedTotal)) : 0.0;
      emit jobUpdated(*j);
    }
    return true;
  };

  {
    QPointer<QNetworkReply> replyGuard(reply);
    const int stallMs = stallTimeoutMs_;
    std::lock_guard<std::mutex> lk(writer->mu);
    writer->onWriteError = [aj, replyGuard, failReason](const QString &err) {
      if (failReason->isEmpty()) *failReason = err;
      if (replyGuard && aj->reply == replyGuard) replyGuard->abort();
    };
    writer->onDrainReady = [aj, replyGuard, stallMs, failReason, redirected, writeChunk]() {
      if (!replyGuard || aj->reply != replyGuard || aj->cancelled || *redirected || !failReason->isEmpty()) return;
      if (replyGuard->bytesAvailable() > 0) {
        if (aj->stallTimer) aj->stallTimer->start(stallMs);
        writeChunk(false);
      }
    };
  }

  auto redirDrained = std::make_shared<qint64>(0);
  connect(reply, &QNetworkReply::readyRead, this,
          [this, aj, reply, failReason, redirected, redirDrained, writeChunk]() {
            if (*redirected) {
              while (reply->bytesAvailable() > 0) {
                const qint64 room = kErrorBodyBytes - *redirDrained;
                const QByteArray chunk = reply->read(std::min<qint64>(65536, std::max<qint64>(0, room) + 1));
                if (chunk.isEmpty()) break;
                *redirDrained += chunk.size();
                if (*redirDrained > kErrorBodyBytes) {
                  *failReason = QStringLiteral("Redirect body exceeded size limit");
                  reply->abort();
                  return;
                }
              }
              return;
            }
            if (aj->cancelled || !failReason->isEmpty()) {
              reply->abort();
              return;
            }
            if (aj->stallTimer) aj->stallTimer->start(stallTimeoutMs_);
            writeChunk(false);
          });

  connect(reply, &QNetworkReply::finished, this,
          [this, aj, reply, detail, url, hopCount, writer, partPath, destPath, received, expectedTotal, startedWriting,
           failReason, redirected, redirDrained, writeChunk]() {
            if (aj->reply == reply) aj->reply = nullptr;
            if (aj->stallTimer) aj->stallTimer->stop();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QVariant redirAttr = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
            const QByteArray locHeader = reply->rawHeader("Location");
            const auto netErr = reply->error();
            const QString netErrStr = reply->errorString();
            const qint64 trailingAvail = reply->bytesAvailable();

            // Drain any trailing buffered bytes on successful responses before flushing/closing off-thread.
            if (!aj->cancelled && !aj->stalled && !*redirected && failReason->isEmpty() &&
                status >= 200 && status < 300 && trailingAvail > 0) {
              writeChunk(true);
            }
            reply->deleteLater();

            // Fix bug #11: check explicit user cancellation BEFORE stall/error reporting!
            if (aj->cancelled) {
              writer->abortAsync();
              finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
              return;
            }

            // Manual media redirect validation (do not follow if the hop stalled, overflowed, or errored).
            if (!aj->stalled && failReason->isEmpty() && netErr == QNetworkReply::NoError &&
                isRedirectStatus(status) && (*redirDrained + trailingAvail <= kErrorBodyBytes)) {
              writer->abortAsync();
              if (aj->writer == writer) aj->writer.reset();
              if (*startedWriting) {
                activeParts_.remove(partPath);
                aj->partPath.clear();
              }
              const QUrl loc = parseRedirectLocation(redirAttr, locHeader);
              QUrl resolved;
              const QString rerr = validateRedirect(url, loc, "GET", true, hopCount, api_->networkPolicy(), &resolved);
              if (!rerr.isEmpty()) {
                appendResult(aj->id, rerr);
                if (aj->combined) runCombinedReactions(aj, false);
                else finalizeJob(aj, DownloadStatus::Failed);
                return;
              }
              downloadMediaHop(aj, detail, resolved, hopCount + 1);
              return;
            }

            QString err = *failReason;
            if (err.isEmpty() && aj->stalled) err = QStringLiteral("Download stalled");
            if (err.isEmpty() && netErr != QNetworkReply::NoError) err = netErrStr;
            if (err.isEmpty() && *received <= 0) err = QStringLiteral("Downloaded file was empty");
            if (err.isEmpty() && detail.fileSize > 0 && *received != detail.fileSize) {
              err = QStringLiteral("Download incomplete");
            }
            if (err.isEmpty() && *expectedTotal > 0 && *received != *expectedTotal) {
              err = QStringLiteral("Download incomplete");
            }

            if (!err.isEmpty()) {
              writer->abortAsync();
              appendResult(aj->id, err);
              if (aj->combined) runCombinedReactions(aj, false);
              else finalizeJob(aj, DownloadStatus::Failed);
              return;
            }

            // Flush, close, verify MD5/size, and atomically link/rename off the GUI thread!
            aj->finalizing = true;
            QPointer<DownloadManager> guard(this);
            writer->finishAndFinalizeAsync(
                detail.fileSize, *expectedTotal, detail.fileMd5,
                [guard, aj, detail, partPath, destPath, writer](PartFileWriter::FinalizeOutcome out) {
                  if (!guard) return;
                  DownloadManager *self = guard.data();
                  if (aj->finalized) return;
                  aj->finalizing = false;
                  if (aj->writer == writer) aj->writer.reset();
                  self->activeParts_.remove(partPath);
                  if (aj->partPath == partPath) aj->partPath.clear();

                  if (aj->cancelled || out.aborted) {
                    self->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
                    return;
                  }
                  if (out.ok) {
                    self->recordFolderFile(aj->folder, aj->postId, destPath);
                    self->appendResult(aj->id, QStringLiteral("Downloaded"));
                    if (aj->combined) self->runCombinedReactions(aj, true);
                    else self->finalizeJob(aj, DownloadStatus::Complete);
                  } else if (out.existed) {
                    self->verifyFileMd5AndSizeAsync(
                        aj, destPath, detail.fileSize, detail.fileMd5,
                        [guard, aj, destPath](bool ok, const QString &reason) {
                          if (!guard || aj->finalized) return;
                          if (ok) {
                            guard->recordFolderFile(aj->folder, aj->postId, destPath);
                            guard->appendResult(aj->id, QStringLiteral("Already saved"));
                            if (aj->combined) guard->runCombinedReactions(aj, true);
                            else guard->finalizeJob(aj, DownloadStatus::Complete);
                          } else {
                            guard->appendResult(aj->id,
                                                QStringLiteral("Existing file #%1 is %2").arg(aj->postId).arg(reason));
                            if (aj->combined) guard->runCombinedReactions(aj, false);
                            else guard->finalizeJob(aj, DownloadStatus::Failed);
                          }
                        });
                  } else {
                    self->appendResult(aj->id,
                                       out.error.isEmpty() ? QStringLiteral("Could not finalize file") : out.error);
                    if (aj->combined) self->runCombinedReactions(aj, false);
                    else self->finalizeJob(aj, DownloadStatus::Failed);
                  }
                });
          });
}

void DownloadManager::runCombinedReactions(std::shared_ptr<ActiveJob> aj, bool downloadOk) {
  auto accountMatches = [this, aj]() {
    if (!accountTokenFn_) return false;
    return !aj->capturedAccountToken.isEmpty() && accountTokenFn_() == aj->capturedAccountToken;
  };

  if (aj->cancelled) {
    finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
    return;
  }
  if (!accountMatches()) {
    appendResult(aj->id, QStringLiteral("Account changed; skipped upvote and favorite"));
    finalizeJob(aj, downloadOk ? DownloadStatus::Complete : DownloadStatus::Failed);
    return;
  }

  // Pass job cancel token to upvote & favorite and re-verify accountMatches AFTER each completes (fixes bug #10!).
  QPointer<DownloadManager> guard(this);
  api_->upvote(aj->postId, [guard, aj, downloadOk, accountMatches](const QString &upErr) {
    if (!guard) return;
    DownloadManager *self = guard.data();
    if (aj->cancelled) {
      self->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
      return;
    }
    bool upOk = false;
    if (upErr.isEmpty() && accountMatches()) {
      upOk = true;
      self->appendResult(aj->id, QStringLiteral("Upvoted"));
    } else if (!accountMatches()) {
      self->appendResult(aj->id, QStringLiteral("Account changed; skipped reactions"));
      self->finalizeJob(aj, downloadOk ? DownloadStatus::Complete : DownloadStatus::Failed);
      return;
    } else {
      self->appendResult(aj->id, QStringLiteral("Upvote failed: ") + upErr);
    }

    self->api_->favorite(aj->postId, true, [guard, aj, downloadOk, upOk, accountMatches](const QString &favErr) {
      if (!guard) return;
      DownloadManager *self2 = guard.data();
      if (aj->cancelled) {
        self2->finalizeJob(aj, DownloadStatus::Cancelled, QStringLiteral("Cancelled"));
        return;
      }
      bool favOk = false;
      if (favErr.isEmpty() && accountMatches()) {
        favOk = true;
        self2->appendResult(aj->id, QStringLiteral("Favorited"));
      } else if (!accountMatches()) {
        self2->appendResult(aj->id, QStringLiteral("Account changed; favorite ignored"));
      } else {
        self2->appendResult(aj->id, QStringLiteral("Favorite failed: ") + favErr);
      }

      const bool acctStillMatches = accountMatches();
      if ((upOk || favOk) && acctStillMatches) {
        emit self2->jobReactionApplied(aj->postId, aj->accountRevision, upOk, favOk);
      }
      const bool ok = acctStillMatches ? (downloadOk && upOk && favOk) : (downloadOk && upOk);
      self2->finalizeJob(aj, ok ? DownloadStatus::Complete : DownloadStatus::Failed);
    }, aj->cancel);
  }, aj->cancel);
}

}  // namespace libfurry
