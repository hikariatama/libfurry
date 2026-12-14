#pragma once

#include "network.h"
#include <QHash>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <atomic>
#include <deque>
#include <memory>
#include <vector>

namespace libfurry {

struct ThumbDemandItem {
  qint64 postId = 0;
  QStringList urls;  // fallback order: preview_webp -> preview_url -> sample_url
  int targetWidthPx = 320;
  int targetHeightPx = 320;
  bool diskChecked = false;
};

// High-performance bounded thumbnail pipeline (inspired by room237's ThumbPipeline):
// - Bounded HTTP concurrency (12 slots instead of Electron's 64-slot thrash!)
// - Off-main-thread image decode + target-size prescale on QThreadPool
// - Byte-budgeted LRU cache (default 192 MiB) of ready device-pixel QImages
// - Replace-on-demand queue that cancels offscreen HTTP downloads immediately on fast scroll
// - Strict media origin & redirect validation via NetworkPolicy
class ThumbPipeline : public QObject {
  Q_OBJECT
public:
  explicit ThumbPipeline(qint64 memoryBudgetBytes = 192LL * 1024 * 1024, QObject *parent = nullptr);
  ~ThumbPipeline() override;

  void setNetworkPolicy(const NetworkPolicy &policy) { policy_ = policy; }
  void setDiskCacheDir(const QString &dir);
  void pruneDiskCacheAsync(qint64 maxBytes = 256LL * 1024 * 1024, int maxFiles = 4000);

  void setDemand(std::vector<ThumbDemandItem> demand);
  const QImage *get(qint64 postId);  // touches LRU
  bool isCached(qint64 postId) const { return cache_.contains(postId); }
  bool isFailed(qint64 postId) const { return failed_.contains(postId); }
  void retryPost(qint64 postId);
  void clear();

  qint64 memoryBytes() const { return totalBytes_; }
  int cachedCount() const { return cache_.size(); }

signals:
  void ready(qint64 postId);
  void failed(qint64 postId);

private:
  struct CacheEntry {
    QImage image;
    qint64 bytes = 0;
    qint64 touched = 0;
  };
  struct ActiveFetch {
    qint64 postId = 0;
    QStringList urls;
    int urlIndex = 0;
    int targetW = 320;
    int targetH = 320;
    QPointer<QNetworkReply> reply;
    int hopCount = 0;
  };

  void pump();
  void startFetch(const ThumbDemandItem &item);
  void startHttpFetch(const ThumbDemandItem &item);
  void sendHop(qint64 postId, const QUrl &url, int hopCount);
  void decodeAsync(qint64 postId, QByteArray bytes, int targetW, int targetH, QStringList fallbackUrls, int nextIdx,
                   QString diskSavePath = {});
  void deliverDecoded(qint64 postId, QImage img, quint64 epoch, QStringList fallbackUrls, int nextIdx, int targetW,
                      int targetH, bool savedToDisk);
  void deliverDiskMiss(ThumbDemandItem item, quint64 epoch);
  void tryNextFallback(qint64 postId, const QStringList &urls, int nextIdx, int targetW, int targetH);
  void trimCache();

  NetworkPolicy policy_;
  QString diskCacheDir_;
  QNetworkAccessManager nam_;
  QThreadPool decoders_;

  qint64 budgetBytes_;
  qint64 totalBytes_ = 0;
  qint64 clock_ = 0;
  quint64 clearEpoch_ = 0;

  QHash<qint64, CacheEntry> cache_;
  QSet<qint64> failed_;
  QSet<qint64> diskMissedIds_;
  QSet<qint64> wantedIds_;
  std::deque<ThumbDemandItem> queue_;
  QHash<qint64, ActiveFetch> inFlight_;
  QSet<qint64> decoding_;
  std::shared_ptr<std::atomic<bool>> stopFlag_ = std::make_shared<std::atomic<bool>>(false);
  int maxConcurrentHttp_ = 12;
};

}  // namespace libfurry
