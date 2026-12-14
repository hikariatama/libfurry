#pragma once

#include "cache_storage.h"
#include "network.h"
#include "types.h"
#include <QElapsedTimer>
#include <QHash>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <atomic>
#include <deque>
#include <functional>
#include <list>
#include <memory>
#include <optional>

namespace libfurry {

struct CancelToken {
  std::atomic<bool> cancelled{false};
  void cancel() { cancelled.store(true, std::memory_order_release); }
  bool isCancelled() const { return cancelled.load(std::memory_order_acquire); }
};

using CancelTokenPtr = std::shared_ptr<CancelToken>;

inline CancelTokenPtr makeCancelToken() { return std::make_shared<CancelToken>(); }

class E621Client : public QObject {
  Q_OBJECT
public:
  explicit E621Client(CacheStorage *cache, QObject *parent = nullptr);
  ~E621Client() override;

  void setNetworkPolicy(const NetworkPolicy &policy) { policy_ = policy; }
  const NetworkPolicy &networkPolicy() const { return policy_; }
  void setRateIntervalMs(int ms) { rateIntervalMs_ = std::max(0, ms); }
  void setMaxPendingRequests(int maxPending) { maxPending_ = std::max(1, maxPending); }

  // Auth state with monotonic authGeneration to block stale mutations/queries.
  void setCredentials(const Credentials &creds);
  void invalidateCredentials();
  std::optional<Credentials> credentials() const { return credentials_; }
  qint64 authGeneration() const { return authGeneration_; }

  // Cancellation helpers
  void cancelAutocomplete();
  void cancelForegroundSearches();
  void cancelBackgroundSearches();
  void cancelAllSearches();
  void abortActiveIfStale();

  // API Methods (all callbacks invoked on client's Qt event loop thread)
  using SearchCb = std::function<void(std::optional<SearchPage> page, const QString &error)>;
  using AutocompleteCb = std::function<void(QVector<TagSuggestion> tags, const QString &error)>;
  using DetailCb = std::function<void(std::optional<PostDetail> detail, const QString &error)>;
  using ProfileCb = std::function<void(std::optional<Profile> profile, const QString &error)>;
  using VoidCb = std::function<void(const QString &error)>;

  CancelTokenPtr search(const QString &query, const QString &cursor, bool refresh, bool background, SearchCb cb);
  void snapshotPage(const QString &snapshotKey, SearchCb cb);
  CancelTokenPtr restorePage(const QString &snapshotKey, const QString &query, const QString &cursor,
                             const QString &accountNameHint, SearchCb cb);
  CancelTokenPtr autocomplete(const QString &prefix, AutocompleteCb cb);
  CancelTokenPtr detail(qint64 postId, DetailCb cb, bool useAuth = true,
                        std::optional<Credentials> explicitAuth = std::nullopt,
                        std::optional<qint64> pinnedAuthGen = std::nullopt,
                        CancelTokenPtr cancel = nullptr);
  CancelTokenPtr validateCredentials(const Credentials &creds, ProfileCb cb);
  CancelTokenPtr fetchProfile(ProfileCb cb, CancelTokenPtr cancel = nullptr,
                              std::optional<Credentials> explicitAuth = std::nullopt,
                              std::optional<qint64> pinnedAuthGen = std::nullopt);
  CancelTokenPtr updateBlacklist(qint64 userId, const QString &rules, ProfileCb cb);
  CancelTokenPtr upvote(qint64 postId, VoidCb cb, CancelTokenPtr cancel = nullptr);
  CancelTokenPtr favorite(qint64 postId, bool active, VoidCb cb, CancelTokenPtr cancel = nullptr);

  int pendingCount() const { return int(queue_.size()) + (activeTask_ ? 1 : 0); }

private:
  struct HttpResult {
    int status = 0;
    QByteArray body;
    QByteArray etag;
    QByteArray retryAfter;
    QString error;
    bool networkError = false;
    bool cancelled = false;
  };

  struct QueuedTask {
    QByteArray method;
    QString pathAndQuery;
    QByteArray body;
    QByteArray contentType;
    QByteArray ifNoneMatch;
    std::optional<Credentials> auth;
    qint64 capturedAuthGen = 0;
    bool allowStaleAuth = false;
    CancelTokenPtr cancel;
    std::function<void(HttpResult)> done;
  };

  void enqueue(QueuedTask task);
  void pumpQueue();
  void startTask(std::shared_ptr<QueuedTask> task, int attempt);
  void sendHop(std::shared_ptr<QueuedTask> task, const QUrl &url, int attempt, int hopCount);
  void scheduleHop(std::shared_ptr<QueuedTask> task, const QUrl &url, int attempt, int hopCount);
  void finishActiveTask(std::shared_ptr<QueuedTask> task, HttpResult result);
  bool isTaskAborted(const QueuedTask &task, QString *reasonOut) const;

  static std::optional<QVector<Post>> parsePostsArray(const QByteArray &bytes, QString *errorOut);

  CacheStorage *cache_ = nullptr;
  QNetworkAccessManager nam_;
  NetworkPolicy policy_;
  int rateIntervalMs_ = kRateIntervalMs;
  int maxPending_ = kMaxPendingRequests;

  std::optional<Credentials> credentials_;
  qint64 authGeneration_ = 1;

  std::deque<std::shared_ptr<QueuedTask>> queue_;
  std::shared_ptr<QueuedTask> activeTask_;
  QPointer<QNetworkReply> activeReply_;
  QTimer rateTimer_;
  QTimer retryTimer_;
  QElapsedTimer clock_;
  qint64 nextRequestAtMs_ = 0;

  CancelTokenPtr autocompleteToken_;
  QVector<CancelTokenPtr> fgSearchTokens_;
  QVector<CancelTokenPtr> bgSearchTokens_;

  struct AcEntry {
    QVector<TagSuggestion> items;
    qint64 savedAtMs = 0;
  };
  std::list<QString> acLruOrder_;
  QHash<QString, std::pair<AcEntry, std::list<QString>::iterator>> acCache_;
};

}  // namespace libfurry
