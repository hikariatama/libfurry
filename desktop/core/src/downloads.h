#pragma once

#include "e621_client.h"
#include "network.h"
#include "types.h"
#include <QCryptographicHash>
#include <QFile>
#include <QHash>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QSet>
#include <QThreadPool>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>

namespace libfurry {

QString safeDownloadNamePart(const QString &raw);
QString buildDownloadFilename(const PostDetail &detail);

// Manages concurrent (2) verified downloads with streaming MD5/size validation,
// cross-filesystem safe atomic finalization, orphan .part cleanup, folder index caching,
// and combined Save+ (download + upvote + favorite) with independent outcome reporting.
class DownloadManager : public QObject {
  Q_OBJECT
public:
  using AccountTokenFn = std::function<QString()>;  // e.g. "<authGen>:<profileId>"

  explicit DownloadManager(E621Client *api, AccountTokenFn accountTokenFn, QObject *parent = nullptr);
  ~DownloadManager() override;

  void setStallTimeoutMs(int ms) { stallTimeoutMs_ = std::max(100, ms); }
  void setMaxMediaBytes(qint64 bytes) { maxMediaBytes_ = bytes; }
  void setInitialJobs(QVector<DownloadJob> jobs);

  const QVector<DownloadJob> &jobs() const { return jobs_; }

  // Cleans orphaned .part files in folder (excluding active in-flight .part files).
  void cleanupOrphans(const QString &folder);
  void cleanupOrphansAsync(const QString &folder);
  void invalidateFolderCache(const QString &folder);

  // Enqueues a new download job. Returns job id, or empty string on error (fills errorOut).
  QString enqueue(qint64 postId, const QString &folder, bool combined, qint64 accountRevision, QString *errorOut = nullptr);
  void cancel(const QString &jobId);
  // Drops a finished (complete, failed or cancelled) job from the list; active jobs are kept.
  bool removeFinished(const QString &jobId);
  // Drops every finished job; returns how many were removed.
  int clearFinished();

signals:
  void jobUpdated(const DownloadJob &job);
  void jobReactionApplied(qint64 postId, qint64 accountRevision, bool upvoted, bool favorited);

private:
  struct PartFileWriter;

  struct ActiveJob {
    QString id;
    qint64 postId = 0;
    QString folder;
    bool combined = false;
    qint64 accountRevision = -1;
    QString capturedAccountToken;
    CancelTokenPtr cancel;
    QString partPath;
    std::shared_ptr<PartFileWriter> writer;
    QPointer<QNetworkReply> reply;
    QTimer *stallTimer = nullptr;
    bool stalled = false;
    bool cancelled = false;
    bool finalizing = false;
    bool finalized = false;
  };

  void pump();
  void runJob(std::shared_ptr<ActiveJob> aj);
  void downloadMediaHop(std::shared_ptr<ActiveJob> aj, const PostDetail &detail, const QUrl &url, int hopCount);
  void runCombinedReactions(std::shared_ptr<ActiveJob> aj, bool downloadOk);
  void finalizeJob(std::shared_ptr<ActiveJob> aj, DownloadStatus status, const QString &message = {});
  void appendResult(const QString &jobId, const QString &msg);
  DownloadJob *findJob(const QString &jobId);
  void pruneFinished();

  // Folder index cache (fixes perf bottleneck #6: avoids O(N) readdir on every download).
  void findExistingPostFileAsync(std::shared_ptr<ActiveJob> aj, const QString &folder, qint64 postId,
                                 std::function<void(QString existingPath)> done);
  void recordFolderFile(const QString &folder, qint64 postId, const QString &fullPath);
  static void cleanupOrphansImpl(const QString &folder, const QSet<QString> &activePartsSnapshot);
  static bool verifyFileMd5AndSize(const QString &filePath, qint64 expectedSize, const QString &expectedMd5,
                                   QString *reasonOut, const CancelTokenPtr &cancel = nullptr);
  void verifyFileMd5AndSizeAsync(std::shared_ptr<ActiveJob> aj, const QString &filePath, qint64 expectedSize,
                                 const QString &expectedMd5, std::function<void(bool ok, const QString &reason)> done);
  static bool finalizeTempFile(const QString &partPath, const QString &destPath, bool *existedOut, QString *errorOut);

  E621Client *api_ = nullptr;
  AccountTokenFn accountTokenFn_;
  QNetworkAccessManager nam_;
  QThreadPool ioPool_;
  QThreadPool verifyPool_;
  int stallTimeoutMs_ = 30000;
  qint64 maxMediaBytes_ = kMediaBytes;

  QVector<DownloadJob> jobs_;
  std::deque<std::shared_ptr<ActiveJob>> waiting_;
  QHash<QString, std::shared_ptr<ActiveJob>> active_;
  QSet<QString> activeParts_;
  QHash<QString, QHash<qint64, QString>> folderIndex_;  // folder -> (postId -> fullPath)
};

}  // namespace libfurry
