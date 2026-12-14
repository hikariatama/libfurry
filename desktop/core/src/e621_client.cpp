#include "e621_client.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>
#include <algorithm>

namespace libfurry {

static constexpr int kAutocompleteCacheMax = 128;
static constexpr qint64 kAutocompleteTtlMs = 10LL * 60 * 1000;

static QString encodeQueryParam(const QString &key, const QString &val) {
  return QString::fromLatin1(QUrl::toPercentEncoding(key)) + QLatin1Char('=') +
         QString::fromLatin1(QUrl::toPercentEncoding(val));
}

E621Client::E621Client(CacheStorage *cache, QObject *parent) : QObject(parent), cache_(cache) {
  clock_.start();
  rateTimer_.setSingleShot(true);
  rateTimer_.setTimerType(Qt::PreciseTimer);
  retryTimer_.setSingleShot(true);
  retryTimer_.setTimerType(Qt::PreciseTimer);
  connect(&rateTimer_, &QTimer::timeout, this, &E621Client::pumpQueue);
}

E621Client::~E621Client() {
  // Pending callbacks belong to objects that are being destroyed too; none of them may run now.
  rateTimer_.stop();
  retryTimer_.stop();
  QNetworkReply *reply = activeReply_;
  activeReply_ = nullptr;
  abortSilently(reply, this);
}

void E621Client::setCredentials(const Credentials &creds) {
  credentials_ = creds;
  ++authGeneration_;
  abortActiveIfStale();
}

void E621Client::invalidateCredentials() {
  credentials_.reset();
  ++authGeneration_;
  abortActiveIfStale();
  if (!retryTimer_.isActive()) retryTimer_.disconnect();
}

void E621Client::cancelAutocomplete() {
  if (autocompleteToken_) {
    autocompleteToken_->cancel();
    autocompleteToken_.reset();
  }
  abortActiveIfStale();
}

void E621Client::cancelForegroundSearches() {
  for (auto &t : fgSearchTokens_) {
    if (t) t->cancel();
  }
  fgSearchTokens_.clear();
  abortActiveIfStale();
}

void E621Client::cancelBackgroundSearches() {
  for (auto &t : bgSearchTokens_) {
    if (t) t->cancel();
  }
  bgSearchTokens_.clear();
  abortActiveIfStale();
}

void E621Client::cancelAllSearches() {
  cancelForegroundSearches();
  cancelBackgroundSearches();
}

void E621Client::abortActiveIfStale() {
  if (!activeTask_) return;
  QString reason;
  if (!isTaskAborted(*activeTask_, &reason)) return;
  if (retryTimer_.isActive()) {
    retryTimer_.stop();
    retryTimer_.disconnect();
    auto task = activeTask_;
    HttpResult res;
    res.cancelled = true;
    res.error = reason;
    finishActiveTask(task, std::move(res));
    return;
  }
  if (activeReply_) {
    QNetworkReply *reply = activeReply_;
    activeReply_ = nullptr;
    abortSilently(reply, this);
    auto task = activeTask_;
    HttpResult res;
    res.cancelled = true;
    res.error = reason;
    finishActiveTask(task, std::move(res));
  }
}

bool E621Client::isTaskAborted(const QueuedTask &task, QString *reasonOut) const {
  if (task.cancel && task.cancel->isCancelled()) {
    if (reasonOut) *reasonOut = QStringLiteral("Request cancelled");
    return true;
  }
  if (task.auth.has_value() && !task.allowStaleAuth && task.capturedAuthGen != authGeneration_) {
    if (reasonOut) *reasonOut = QStringLiteral("Account changed before the request was sent");
    return true;
  }
  return false;
}

void E621Client::enqueue(QueuedTask task) {
  // Drop already-aborted active & queued tasks first so cancellations don't cause false queue saturation.
  if (int(queue_.size()) + (activeTask_ ? 1 : 0) >= maxPending_) {
    QPointer<E621Client> guard(this);
    abortActiveIfStale();
    if (!guard) return;
    std::vector<std::pair<std::shared_ptr<QueuedTask>, QString>> aborted;
    std::deque<std::shared_ptr<QueuedTask>> kept;
    for (auto &t : queue_) {
      QString reason;
      if (isTaskAborted(*t, &reason)) aborted.push_back({std::move(t), std::move(reason)});
      else kept.push_back(std::move(t));
    }
    queue_ = std::move(kept);
    for (auto &pair : aborted) {
      HttpResult r;
      r.cancelled = true;
      r.error = std::move(pair.second);
      pair.first->done(std::move(r));
      if (!guard) return;
    }
  }
  if (int(queue_.size()) + (activeTask_ ? 1 : 0) >= maxPending_) {
    HttpResult res;
    res.error = QStringLiteral("Request queue is full. Try again shortly.");
    task.done(std::move(res));
    return;
  }
  queue_.push_back(std::make_shared<QueuedTask>(std::move(task)));
  pumpQueue();
}

void E621Client::pumpQueue() {
  if (activeTask_ || queue_.empty()) return;

  // Discard already-cancelled tasks immediately without burning rate limit wait; guard re-entrancy.
  QPointer<E621Client> guard(this);
  while (!queue_.empty()) {
    if (!guard || activeTask_) return;
    auto front = queue_.front();
    QString abortReason;
    if (isTaskAborted(*front, &abortReason)) {
      queue_.pop_front();
      HttpResult res;
      res.cancelled = true;
      res.error = abortReason;
      front->done(std::move(res));
      if (!guard || activeTask_) return;
      continue;
    }
    break;
  }
  if (!guard || activeTask_ || queue_.empty()) return;

  const qint64 now = clock_.elapsed();
  if (now < nextRequestAtMs_) {
    if (!rateTimer_.isActive()) {
      rateTimer_.start(int(nextRequestAtMs_ - now));
    }
    return;
  }

  activeTask_ = queue_.front();
  queue_.pop_front();
  startTask(activeTask_, 0);
}

void E621Client::scheduleHop(std::shared_ptr<QueuedTask> task, const QUrl &url, int attempt, int hopCount) {
  const qint64 targetAtMs = nextRequestAtMs_;
  const qint64 waitMs = targetAtMs - clock_.elapsed();
  if (waitMs <= 0) {
    nextRequestAtMs_ = clock_.elapsed() + rateIntervalMs_;
    sendHop(std::move(task), url, attempt, hopCount);
    return;
  }
  retryTimer_.disconnect();
  connect(&retryTimer_, &QTimer::timeout, this,
          [this, task = std::move(task), url, attempt, hopCount, targetAtMs]() mutable {
            const qint64 rem = targetAtMs - clock_.elapsed();
            if (rem > 0) {
              retryTimer_.start(int(rem));
              return;
            }
            nextRequestAtMs_ = clock_.elapsed() + rateIntervalMs_;
            auto t = std::move(task);
            sendHop(std::move(t), url, attempt, hopCount);
          });
  retryTimer_.start(int(waitMs));
}

void E621Client::startTask(std::shared_ptr<QueuedTask> task, int attempt) {
  QString abortReason;
  if (isTaskAborted(*task, &abortReason)) {
    HttpResult res;
    res.cancelled = true;
    res.error = abortReason;
    finishActiveTask(task, std::move(res));
    return;
  }

  const QUrl url = policy_.resolveApiUrl(task->pathAndQuery);
  if (!policy_.isAllowedApiUrl(url)) {
    HttpResult res;
    res.error = QStringLiteral("Blocked API request outside e621.net");
    finishActiveTask(task, std::move(res));
    return;
  }

  // Record rate-limit interval for EVERY attempt (fixes bug #5 after retries!).
  nextRequestAtMs_ = clock_.elapsed() + rateIntervalMs_;
  sendHop(task, url, attempt, 0);
}

void E621Client::sendHop(std::shared_ptr<QueuedTask> task, const QUrl &url, int attempt, int hopCount) {
  QString abortReason;
  if (isTaskAborted(*task, &abortReason)) {
    HttpResult res;
    res.cancelled = true;
    res.error = abortReason;
    finishActiveTask(task, std::move(res));
    return;
  }

  QNetworkRequest req = makeSecureRequest(url, false, task->auth);
  if (!task->ifNoneMatch.isEmpty() && hopCount == 0) {
    req.setRawHeader("If-None-Match", task->ifNoneMatch);
  }
  if (!task->contentType.isEmpty()) {
    req.setHeader(QNetworkRequest::ContentTypeHeader, task->contentType);
  }

  QNetworkReply *reply = nullptr;
  const QByteArray m = task->method.toUpper();
  if (m == "GET") reply = nam_.get(req);
  else if (m == "POST") reply = nam_.post(req, task->body);
  else if (m == "PATCH") reply = nam_.sendCustomRequest(req, "PATCH", task->body);
  else if (m == "DELETE") reply = nam_.deleteResource(req);
  else reply = nam_.sendCustomRequest(req, m, task->body);

  activeReply_ = reply;
  auto bodyBuf = std::make_shared<QByteArray>();
  auto overflow = std::make_shared<bool>(false);
  auto limitBytes = std::make_shared<qint64>(kApiBodyBytes);

  connect(reply, &QNetworkReply::metaDataChanged, this, [reply, limitBytes, overflow]() {
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status >= 300) *limitBytes = kErrorBodyBytes;
    const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
    if (cl.isValid() && cl.toLongLong() > *limitBytes) {
      *overflow = true;
      reply->abort();
    }
  });

  connect(reply, &QNetworkReply::readyRead, this, [reply, task, bodyBuf, limitBytes, overflow]() {
    if (task->cancel && task->cancel->isCancelled()) {
      reply->abort();
      return;
    }
    if (*overflow) return;
    const qint64 room = *limitBytes - bodyBuf->size();
    const QByteArray chunk = reply->read(room + 1);
    if (chunk.size() > room) {
      *overflow = true;
      reply->abort();
      return;
    }
    bodyBuf->append(chunk);
  });

  connect(reply, &QNetworkReply::finished, this, [this, reply, task, url, attempt, hopCount, bodyBuf, limitBytes, overflow]() {
    if (activeReply_ == reply) activeReply_ = nullptr;
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray etag = reply->rawHeader("ETag");
    const QByteArray retryAfter = reply->rawHeader("Retry-After");
    const QVariant redirAttr = reply->attribute(QNetworkRequest::RedirectionTargetAttribute);
    const QByteArray locHeader = reply->rawHeader("Location");
    const auto netErr = reply->error();
    const QString netErrStr = reply->errorString();
    if (!*overflow && reply->bytesAvailable() > 0) {
      const qint64 room = *limitBytes - bodyBuf->size();
      const QByteArray tail = reply->read(room + 1);
      if (tail.size() <= room) bodyBuf->append(tail);
      else *overflow = true;
    }
    reply->deleteLater();

    QString abortReason;
    if (isTaskAborted(*task, &abortReason)) {
      HttpResult res;
      res.cancelled = true;
      res.error = abortReason;
      finishActiveTask(task, std::move(res));
      return;
    }

    if (*overflow) {
      HttpResult res;
      res.status = status;
      res.error = QStringLiteral("Response body exceeded size limit");
      finishActiveTask(task, std::move(res));
      return;
    }

    // Handle 3xx redirects manually with strict validation and serial rate limiting before connecting.
    if (netErr == QNetworkReply::NoError && isRedirectStatus(status)) {
      const QUrl location = parseRedirectLocation(redirAttr, locHeader);
      QUrl resolved;
      const QString redirErr = validateRedirect(url, location, task->method, false, hopCount, policy_, &resolved);
      if (!redirErr.isEmpty()) {
        HttpResult res;
        res.status = status;
        res.error = redirErr;
        finishActiveTask(task, std::move(res));
        return;
      }
      scheduleHop(task, resolved, attempt, hopCount + 1);
      return;
    }

    // Retry once on 429 or 503 with proper HTTP-date / delta-seconds Retry-After parsing,
    // never shorter than the serial rate interval.
    if ((status == 429 || status == 503) && attempt == 0) {
      const qint64 nowMs = clock_.elapsed();
      const int delayMs = parseRetryAfterMs(retryAfter);
      const qint64 targetAtMs = std::max(nowMs + delayMs, nextRequestAtMs_);
      const qint64 waitMs = std::max<qint64>(1, targetAtMs - nowMs);
      retryTimer_.disconnect();
      connect(&retryTimer_, &QTimer::timeout, this, [this, task = std::move(task), targetAtMs]() mutable {
        const qint64 rem = targetAtMs - clock_.elapsed();
        if (rem > 0) {
          retryTimer_.start(int(rem));
          return;
        }
        auto t = std::move(task);
        startTask(std::move(t), 1);
      });
      retryTimer_.start(int(waitMs));
      return;
    }

    HttpResult res;
    res.status = status;
    res.body = *bodyBuf;
    res.etag = etag;
    res.retryAfter = retryAfter;
    if (status == 0 || (status < 400 && netErr != QNetworkReply::NoError)) {
      res.networkError = true;
      res.error = netErrStr.isEmpty() ? QStringLiteral("e621 did not respond") : netErrStr;
    } else if (status < 200 || (status >= 300 && !(status == 304 && !task->ifNoneMatch.isEmpty()))) {
      const QString snippet = QString::fromUtf8(bodyBuf->left(160)).simplified();
      res.error = snippet.isEmpty() ? QStringLiteral("e621: %1").arg(status)
                                    : QStringLiteral("e621: %1 %2").arg(status).arg(snippet);
    }
    finishActiveTask(task, std::move(res));
  });
}

void E621Client::finishActiveTask(std::shared_ptr<QueuedTask> task, HttpResult result) {
  if (activeTask_ == task) activeTask_.reset();
  // Run callback BEFORE pumping queue so credential/cancellation updates apply before the next request fires!
  QPointer<E621Client> guard(this);
  task->done(std::move(result));
  if (guard) pumpQueue();
}

std::optional<QVector<Post>> E621Client::parsePostsArray(const QByteArray &bytes, QString *errorOut) {
  QJsonParseError err;
  const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
  if (err.error != QJsonParseError::NoError || !doc.isArray()) {
    if (errorOut) *errorOut = QStringLiteral("Invalid posts payload from e621");
    return std::nullopt;
  }
  const QJsonArray arr = doc.array();
  if (arr.size() > kSearchPageSize) {
    if (errorOut) *errorOut = QStringLiteral("e621 returned more posts than page limit");
    return std::nullopt;
  }
  QVector<Post> posts;
  posts.reserve(arr.size());
  for (const auto &v : arr) {
    if (!v.isObject()) {
      if (errorOut) *errorOut = QStringLiteral("Invalid post entry");
      return std::nullopt;
    }
    posts.push_back(Post::fromJson(v.toObject()));
  }
  return posts;
}

static bool isRecoverableStatus(int status, bool networkError) {
  return networkError || status == 408 || status == 429 || status >= 500;
}

CancelTokenPtr E621Client::search(const QString &query, const QString &cursor, bool refresh, bool background, SearchCb cb) {
  const QString q = query.left(500);
  const QString cur = cursor.left(32);

  if (!background && cur.isEmpty()) {
    cancelAutocomplete();
    cancelAllSearches();
  }

  auto token = makeCancelToken();
  auto &bucket = background ? bgSearchTokens_ : fgSearchTokens_;
  if (bucket.size() >= 64) {
    bucket.erase(std::remove_if(bucket.begin(), bucket.end(),
                                [](const CancelTokenPtr &t) { return !t || t->isCancelled() || t.use_count() == 1; }),
                 bucket.end());
  }
  bucket.push_back(token);

  const QString acctName = credentials_.has_value() ? credentials_->username : QString();
  const bool useConditionalEtag = !refresh && !credentials_.has_value();

  // Only read cached search upfront when we actually need its ETag (guest, !refresh); avoids unnecessary disk I/O!
  std::optional<CacheStorage::SearchCacheEntry> cachedEntry;
  if (useConditionalEtag && cache_) {
    cachedEntry = cache_->readSearchCache(acctName, q, cur);
  }

  QStringList params = {
      encodeQueryParam(QStringLiteral("tags"), q),
      encodeQueryParam(QStringLiteral("limit"), QString::number(kSearchPageSize)),
      encodeQueryParam(QStringLiteral("v2"), QStringLiteral("true")),
      encodeQueryParam(QStringLiteral("mode"), QStringLiteral("thumbnail")),
  };
  if (!cur.isEmpty()) params << encodeQueryParam(QStringLiteral("page"), cur);

  QueuedTask task;
  task.method = "GET";
  task.pathAndQuery = QStringLiteral("/posts.json?") + params.join(QLatin1Char('&'));
  if (useConditionalEtag && cachedEntry && !cachedEntry->etag.isEmpty()) {
    task.ifNoneMatch = cachedEntry->etag.toUtf8();
  }
  task.auth = credentials_;
  task.capturedAuthGen = authGeneration_;
  task.cancel = token;

  task.done = [this, q, cur, acctName, cachedEntry, cb = std::move(cb)](HttpResult res) {
    if (res.cancelled) {
      cb(std::nullopt, res.error);
      return;
    }
    if (res.status == 304 && cachedEntry && cache_) {
      QString snapErr;
      auto raw = cache_->readSnapshot(cachedEntry->snapshotKey, &snapErr);
      if (raw) {
        auto posts = parsePostsArray(*raw, &snapErr);
        if (posts) {
          cb(SearchPage{std::move(*posts), true, cachedEntry->snapshotKey}, {});
          return;
        }
      }
      cb(std::nullopt, snapErr.isEmpty() ? QStringLiteral("Cached snapshot missing after 304") : snapErr);
      return;
    }

    if (!res.error.isEmpty()) {
      // Offline/transient fallback to account-scoped cache; never hide 401/403/422 or parse errors.
      if (isRecoverableStatus(res.status, res.networkError) && cache_) {
        auto fallbackEntry = cachedEntry ? cachedEntry : cache_->readSearchCache(acctName, q, cur);
        if (fallbackEntry) {
          QString snapErr;
          auto raw = cache_->readSnapshot(fallbackEntry->snapshotKey, &snapErr);
          if (raw) {
            auto posts = parsePostsArray(*raw, &snapErr);
            if (posts) {
              cb(SearchPage{std::move(*posts), true, fallbackEntry->snapshotKey}, {});
              return;
            }
          }
        }
      }
      cb(std::nullopt, res.error);
      return;
    }

    QString parseErr;
    auto posts = parsePostsArray(res.body, &parseErr);
    if (!posts) {
      cb(std::nullopt, parseErr);
      return;
    }

    // Fast direct compact JSON serialization for stable content-addressed snapshotKey
    const QByteArray normBytes = serializePostsJson(*posts);

    QString snapKey;
    if (cache_) {
      QString cacheErr;
      snapKey = cache_->writeSnapshot(normBytes, &cacheErr);
      if (snapKey.isEmpty()) {
        cb(std::nullopt, cacheErr);
        return;
      }
      CacheStorage::SearchCacheEntry sce;
      sce.snapshotKey = snapKey;
      sce.etag = QString::fromLatin1(res.etag);
      sce.savedAtMs = QDateTime::currentMSecsSinceEpoch();
      cache_->writeSearchCache(acctName, q, cur, sce);
    } else {
      snapKey = CacheStorage::sha256Hex(normBytes);
    }
    cb(SearchPage{std::move(*posts), false, snapKey}, {});
  };

  enqueue(std::move(task));
  return token;
}

void E621Client::snapshotPage(const QString &snapshotKey, SearchCb cb) {
  if (!cache_) {
    cb(std::nullopt, QStringLiteral("Cache unavailable"));
    return;
  }
  QString err;
  auto raw = cache_->readSnapshot(snapshotKey, &err);
  if (!raw) {
    cb(std::nullopt, err);
    return;
  }
  auto posts = parsePostsArray(*raw, &err);
  if (!posts) {
    cb(std::nullopt, err);
    return;
  }
  cb(SearchPage{std::move(*posts), true, snapshotKey}, {});
}

CancelTokenPtr E621Client::restorePage(const QString &snapshotKey, const QString &query, const QString &cursor,
                                       const QString &accountNameHint, SearchCb cb) {
  auto token = makeCancelToken();
  if (cache_) {
    // Try content-addressed snapshot directly first (always immutable & exact!).
    QString err;
    auto raw = cache_->readSnapshot(snapshotKey, &err);
    if (raw) {
      auto posts = parsePostsArray(*raw, &err);
      if (posts) {
        cb(SearchPage{std::move(*posts), true, snapshotKey}, {});
        return token;
      }
    }
    // Check search-cache under the session's account hint if snapshot wasn't direct.
    const QString acct = !accountNameHint.isEmpty() ? accountNameHint
                                                    : (credentials_.has_value() ? credentials_->username : QString());
    auto sce = cache_->readSearchCache(acct, query, cursor);
    if (sce && sce->snapshotKey == snapshotKey) {
      auto raw2 = cache_->readSnapshot(sce->snapshotKey, &err);
      if (raw2) {
        auto posts2 = parsePostsArray(*raw2, &err);
        if (posts2) {
          cb(SearchPage{std::move(*posts2), true, snapshotKey}, {});
          return token;
        }
      }
    }
  }
  // Never substitute a changed API page for a missing original snapshot (AGENTS.md invariant!).
  // Only re-fetch if snapshotKey is empty; otherwise report snapshot unavailable clearly.
  if (!snapshotKey.isEmpty()) {
    cb(std::nullopt, QStringLiteral("Original page snapshot is no longer cached"));
    return token;
  }
  return search(query, cursor, false, true, std::move(cb));
}

CancelTokenPtr E621Client::autocomplete(const QString &prefix, AutocompleteCb cb) {
  cancelAutocomplete();
  const QString term = prefix.trimmed().toLower().left(100);
  auto token = makeCancelToken();
  if (term.size() < 2) {
    cb({}, {});
    return token;
  }

  const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
  auto it = acCache_.find(term);
  if (it != acCache_.end()) {
    if (nowMs - it->first.savedAtMs <= kAutocompleteTtlMs) {
      acLruOrder_.splice(acLruOrder_.begin(), acLruOrder_, it->second);
      cb(it->first.items, {});
      return token;
    }
    acLruOrder_.erase(it->second);
    acCache_.erase(it);
  }

  autocompleteToken_ = token;
  const QStringList params = {
      encodeQueryParam(QStringLiteral("search[name_matches]"), term + QLatin1Char('*')),
      encodeQueryParam(QStringLiteral("search[order]"), QStringLiteral("count")),
      encodeQueryParam(QStringLiteral("limit"), QStringLiteral("10")),
  };

  QueuedTask task;
  task.method = "GET";
  task.pathAndQuery = QStringLiteral("/tags.json?") + params.join(QLatin1Char('&'));
  task.auth = credentials_;
  task.capturedAuthGen = authGeneration_;
  task.cancel = token;
  task.done = [this, term, cb = std::move(cb)](HttpResult res) {
    if (res.cancelled || !res.error.isEmpty()) {
      cb({}, res.error);
      return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    QJsonArray arr;
    if (doc.isArray()) arr = doc.array();
    else if (doc.isObject()) arr = doc.object().value(QStringLiteral("tags")).toArray();

    QVector<TagSuggestion> items;
    items.reserve(arr.size());
    for (const auto &v : arr) {
      if (v.isObject()) items.push_back(TagSuggestion::fromJson(v.toObject()));
    }
    // Insert into 128-entry LRU cache
    if (auto existing = acCache_.find(term); existing != acCache_.end()) {
      acLruOrder_.erase(existing->second);
      acCache_.erase(existing);
    }
    acLruOrder_.push_front(term);
    acCache_.insert(term, {{items, QDateTime::currentMSecsSinceEpoch()}, acLruOrder_.begin()});
    while (acCache_.size() > kAutocompleteCacheMax) {
      const QString oldest = acLruOrder_.back();
      acLruOrder_.pop_back();
      acCache_.remove(oldest);
    }
    cb(std::move(items), {});
  };
  enqueue(std::move(task));
  return token;
}

CancelTokenPtr E621Client::detail(qint64 postId, DetailCb cb, bool useAuth,
                                  std::optional<Credentials> explicitAuth,
                                  std::optional<qint64> pinnedAuthGen,
                                  CancelTokenPtr cancel) {
  auto token = cancel ? cancel : makeCancelToken();
  if (postId <= 0) {
    cb(std::nullopt, QStringLiteral("Invalid post ID"));
    return token;
  }
  QueuedTask task;
  task.method = "GET";
  task.pathAndQuery = QStringLiteral("/posts/%1.json").arg(postId);
  if (explicitAuth.has_value()) {
    task.auth = explicitAuth;
    task.capturedAuthGen = pinnedAuthGen.value_or(authGeneration_);
  } else if (useAuth) {
    task.auth = credentials_;
    task.capturedAuthGen = authGeneration_;
  }
  task.cancel = token;
  task.done = [cb = std::move(cb)](HttpResult res) {
    if (res.cancelled || !res.error.isEmpty()) {
      cb(std::nullopt, res.error);
      return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    if (!doc.isObject()) {
      cb(std::nullopt, QStringLiteral("Invalid post detail response"));
      return;
    }
    const QJsonObject root = doc.object();
    const QJsonObject postObj = root.value(QStringLiteral("post")).isObject()
                                    ? root.value(QStringLiteral("post")).toObject()
                                    : root;
    if (postObj.value(QStringLiteral("id")).toInteger(0) <= 0) {
      cb(std::nullopt, QStringLiteral("Invalid post detail response"));
      return;
    }
    cb(PostDetail::fromJson(postObj), {});
  };
  enqueue(std::move(task));
  return token;
}

CancelTokenPtr E621Client::validateCredentials(const Credentials &creds, ProfileCb cb) {
  auto token = makeCancelToken();
  QueuedTask task;
  task.method = "GET";
  task.pathAndQuery = QStringLiteral("/users/me.json");
  task.auth = creds;
  task.capturedAuthGen = authGeneration_;
  task.allowStaleAuth = true;
  task.cancel = token;
  task.done = [creds, cb = std::move(cb)](HttpResult res) {
    if (res.cancelled || !res.error.isEmpty()) {
      cb(std::nullopt, res.error);
      return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    if (!doc.isObject()) {
      cb(std::nullopt, QStringLiteral("Invalid account response from e621"));
      return;
    }
    const Profile p = Profile::fromJson(doc.object());
    // Fix bug #20: guard missing/invalid profile.name cleanly instead of crashing.
    if (!p.isValid() || p.name.compare(creds.username, Qt::CaseInsensitive) != 0) {
      cb(std::nullopt, QStringLiteral("Account credentials do not match username"));
      return;
    }
    cb(p, {});
  };
  enqueue(std::move(task));
  return token;
}

CancelTokenPtr E621Client::fetchProfile(ProfileCb cb, CancelTokenPtr cancel,
                                        std::optional<Credentials> explicitAuth,
                                        std::optional<qint64> pinnedAuthGen) {
  auto token = cancel ? cancel : makeCancelToken();
  const auto auth = explicitAuth.has_value() ? explicitAuth : credentials_;
  if (!auth.has_value()) {
    cb(std::nullopt, QStringLiteral("Not signed in"));
    return token;
  }
  QueuedTask task;
  task.method = "GET";
  task.pathAndQuery = QStringLiteral("/users/me.json");
  task.auth = auth;
  task.capturedAuthGen = pinnedAuthGen.value_or(authGeneration_);
  task.cancel = token;
  task.done = [cb = std::move(cb)](HttpResult res) {
    if (res.cancelled || !res.error.isEmpty()) {
      cb(std::nullopt, res.error);
      return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    if (!doc.isObject()) {
      cb(std::nullopt, QStringLiteral("Invalid profile response"));
      return;
    }
    const Profile p = Profile::fromJson(doc.object());
    if (!p.isValid()) {
      cb(std::nullopt, QStringLiteral("Invalid profile fields"));
      return;
    }
    cb(p, {});
  };
  enqueue(std::move(task));
  return token;
}

CancelTokenPtr E621Client::updateBlacklist(qint64 userId, const QString &rules, ProfileCb cb) {
  auto token = makeCancelToken();
  if (!credentials_.has_value() || userId <= 0) {
    cb(std::nullopt, QStringLiteral("Sign in to update blacklist"));
    return token;
  }
  const Credentials capturedAuth = *credentials_;
  const qint64 capturedGen = authGeneration_;
  QueuedTask task;
  task.method = "PATCH";
  task.pathAndQuery = QStringLiteral("/users/%1.json").arg(userId);
  task.body = encodeQueryParam(QStringLiteral("user[blacklisted_tags]"), rules.left(50000)).toUtf8();
  task.contentType = "application/x-www-form-urlencoded";
  task.auth = capturedAuth;
  task.capturedAuthGen = capturedGen;
  task.cancel = token;
  task.done = [this, token, capturedAuth, capturedGen, cb = std::move(cb)](HttpResult res) {
    if (res.cancelled || !res.error.isEmpty()) {
      cb(std::nullopt, res.error);
      return;
    }
    if (res.body.trimmed().isEmpty()) {
      // Some 204 No Content responses need profile re-fetch; forward cancel token & pinned auth.
      fetchProfile(cb, token, capturedAuth, capturedGen);
      return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    if (doc.isObject()) {
      const Profile p = Profile::fromJson(doc.object());
      if (p.isValid()) {
        cb(p, {});
        return;
      }
    }
    fetchProfile(cb, token, capturedAuth, capturedGen);
  };
  enqueue(std::move(task));
  return token;
}

CancelTokenPtr E621Client::upvote(qint64 postId, VoidCb cb, CancelTokenPtr cancel) {
  auto token = cancel ? cancel : makeCancelToken();
  if (!credentials_.has_value()) {
    cb(QStringLiteral("Sign in to upvote"));
    return token;
  }
  const Credentials capturedAuth = *credentials_;
  const qint64 capturedGen = authGeneration_;

  QueuedTask task;
  task.method = "POST";
  task.pathAndQuery = QStringLiteral("/posts/%1/votes.json?score=1&no_unvote=true").arg(postId);
  task.contentType = "application/x-www-form-urlencoded";
  task.auth = capturedAuth;
  task.capturedAuthGen = capturedGen;
  task.cancel = token;
  task.done = [this, postId, capturedAuth, capturedGen, token, cb = std::move(cb)](HttpResult res) {
    if (res.cancelled || !res.error.isEmpty()) {
      cb(res.error);
      return;
    }
    const QJsonDocument doc = QJsonDocument::fromJson(res.body);
    const int ourScore = doc.isObject() ? doc.object().value(QStringLiteral("our_score")).toInt(-99) : -99;
    if (ourScore == 1) {
      cb({});
      return;
    }
    if (ourScore == 0) {
      QueuedTask confirm;
      confirm.method = "GET";
      confirm.pathAndQuery = QStringLiteral("/posts/%1.json").arg(postId);
      confirm.auth = capturedAuth;
      confirm.capturedAuthGen = capturedGen;  // Fix bug #7: pinned to original authGeneration!
      confirm.cancel = token;
      confirm.done = [cb](HttpResult cr) {
        if (cr.cancelled || !cr.error.isEmpty()) {
          cb(cr.error);
          return;
        }
        const QJsonDocument cdoc = QJsonDocument::fromJson(cr.body);
        const QJsonObject postObj = cdoc.object().value(QStringLiteral("post")).toObject();
        const int voteVal = postObj.value(QStringLiteral("vote")).toInt(0);
        if (voteVal == 1) cb({});
        else cb(QStringLiteral("e621 did not confirm the upvote"));
      };
      enqueue(std::move(confirm));
      return;
    }
    cb(QStringLiteral("e621 did not confirm the upvote"));
  };
  enqueue(std::move(task));
  return token;
}

CancelTokenPtr E621Client::favorite(qint64 postId, bool active, VoidCb cb, CancelTokenPtr cancel) {
  auto token = cancel ? cancel : makeCancelToken();
  if (!credentials_.has_value()) {
    cb(QStringLiteral("Sign in to favorite"));
    return token;
  }
  const Credentials capturedAuth = *credentials_;
  const qint64 capturedGen = authGeneration_;

  if (!active) {
    QueuedTask task;
    task.method = "DELETE";
    task.pathAndQuery = QStringLiteral("/favorites/%1.json").arg(postId);
    task.auth = capturedAuth;
    task.capturedAuthGen = capturedGen;
    task.cancel = token;
    task.done = [cb = std::move(cb)](HttpResult res) {
      // Fix bug #6: check exact HTTP 404 status code rather than substring match!
      if (!res.cancelled && res.status == 404) {
        cb({});
        return;
      }
      cb(res.error);
    };
    enqueue(std::move(task));
    return token;
  }

  QUrlQuery form;
  form.addQueryItem(QStringLiteral("post_id"), QString::number(postId));

  QueuedTask task;
  task.method = "POST";
  task.pathAndQuery = QStringLiteral("/favorites.json");
  task.body = form.toString(QUrl::FullyEncoded).toUtf8();
  task.contentType = "application/x-www-form-urlencoded";
  task.auth = capturedAuth;
  task.capturedAuthGen = capturedGen;
  task.cancel = token;
  task.done = [this, postId, capturedAuth, capturedGen, token, cb = std::move(cb)](HttpResult res) {
    if (res.cancelled) {
      cb(res.error);
      return;
    }
    if (res.error.isEmpty()) {
      cb({});
      return;
    }
    // On HTTP 422 ("already favorited"), confirm via GET /posts/:id.json with same pinned authGeneration!
    if (res.status == 422) {
      QueuedTask confirm;
      confirm.method = "GET";
      confirm.pathAndQuery = QStringLiteral("/posts/%1.json").arg(postId);
      confirm.auth = capturedAuth;
      confirm.capturedAuthGen = capturedGen;  // Fix bug #7!
      confirm.cancel = token;
      confirm.done = [cb, origErr = res.error](HttpResult cr) {
        if (cr.cancelled || !cr.error.isEmpty()) {
          cb(cr.error);
          return;
        }
        const QJsonDocument cdoc = QJsonDocument::fromJson(cr.body);
        const QJsonObject postObj = cdoc.object().value(QStringLiteral("post")).toObject();
        if (postObj.value(QStringLiteral("is_favorited")).toBool(false)) cb({});
        else cb(origErr);
      };
      enqueue(std::move(confirm));
      return;
    }
    cb(res.error);
  };
  enqueue(std::move(task));
  return token;
}

}  // namespace libfurry
