#include "video_stream_proxy.h"

#include <QDir>
#include <QHostAddress>
#include <QMetaObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace libfurry {

namespace {
constexpr qint64 kMaxHeaderBytes = 16 * 1024;
constexpr qint64 kHighWaterBytes = 512 * 1024;
constexpr qint64 kCacheReadChunk = 64 * 1024;
constexpr qint64 kUpstreamReadBuf = 256 * 1024;
constexpr qint64 kMaxPendingCacheBytes = 8LL * 1024 * 1024;

QString sanitizeExt(QString ext) {
  ext = ext.trimmed().toLower();
  if (ext.isEmpty() || ext.size() > 8) return QStringLiteral("mp4");
  for (QChar ch : ext) {
    if (!ch.isLetterOrNumber()) return QStringLiteral("mp4");
  }
  return ext;
}

QString generateToken() {
  auto *rng = QRandomGenerator::system();
  QString out;
  out.reserve(32);
  for (int i = 0; i < 4; ++i) {
    out += QString::number(rng->generate(), 16).rightJustified(8, QLatin1Char('0'));
  }
  return out;
}

bool parseSingleByteRange(const QByteArray &headerVal, qint64 totalSize, qint64 *startOut, qint64 *endOut) {
  const QByteArray trimmed = headerVal.trimmed();
  if (!trimmed.toLower().startsWith("bytes=")) return false;
  const QByteArray spec = trimmed.mid(6).trimmed();
  // Reject multi-range requests (e.g. "bytes=0-10, 20-30").
  if (spec.isEmpty() || spec.contains(',')) return false;
  const int dash = spec.indexOf('-');
  if (dash < 0) return false;
  const QByteArray left = spec.left(dash).trimmed();
  const QByteArray right = spec.mid(dash + 1).trimmed();

  if (left.isEmpty()) {
    // Suffix-byte-range-spec: bytes=-N
    if (right.isEmpty() || totalSize <= 0) return false;
    bool ok = false;
    const qint64 suffix = right.toLongLong(&ok);
    if (!ok || suffix <= 0) return false;
    *startOut = std::max<qint64>(0, totalSize - suffix);
    *endOut = totalSize - 1;
    return true;
  }

  bool okStart = false;
  const qint64 start = left.toLongLong(&okStart);
  if (!okStart || start < 0) return false;

  if (right.isEmpty()) {
    *startOut = start;
    *endOut = -1;
    return true;
  }

  bool okEnd = false;
  const qint64 end = right.toLongLong(&okEnd);
  if (!okEnd || end < start) return false;
  *startOut = start;
  *endOut = end;
  return true;
}

bool parseContentRange(const QByteArray &headerVal, qint64 *startOut, qint64 *endOut, qint64 *totalOut) {
  static const QRegularExpression re(QStringLiteral(R"(^\s*bytes\s+(\d+)-(\d+)/(\d+|\*)\s*$)"),
                                     QRegularExpression::CaseInsensitiveOption);
  const QRegularExpressionMatch m = re.match(QString::fromLatin1(headerVal));
  if (!m.hasMatch()) return false;
  bool okS = false, okE = false;
  const qint64 s = m.captured(1).toLongLong(&okS);
  const qint64 e = m.captured(2).toLongLong(&okE);
  if (!okS || !okE || s < 0 || e < s) return false;
  qint64 total = -1;
  if (m.captured(3) != QLatin1String("*")) {
    bool okT = false;
    total = m.captured(3).toLongLong(&okT);
    if (!okT || total <= e) return false;
  }
  *startOut = s;
  *endOut = e;
  *totalOut = total;
  return true;
}

}  // namespace

VideoStreamProxy::VideoStreamProxy(QNetworkAccessManager *nam, QObject *parent)
    : QObject(parent), nam_(nam) {
  cachePool_.setMaxThreadCount(1);
  connect(&server_, &QTcpServer::newConnection, this, &VideoStreamProxy::onNewConnection);
}

VideoStreamProxy::~VideoStreamProxy() {
  stopStream();
  cachePool_.waitForDone();
  if (server_.isListening()) server_.close();
}

QUrl VideoStreamProxy::openStream(const QUrl &initialUrl, const QString &fileExt) {
  stopStream();
  if (!nam_ || !initialUrl.isValid() || !policy_.isAllowedMediaUrl(initialUrl)) {
    lastError_ = QStringLiteral("Video URL is not allowed by network policy");
    return {};
  }
  if (!server_.isListening() && !server_.listen(QHostAddress::LocalHost, 0)) {
    lastError_ = QStringLiteral("Could not start local video stream proxy");
    return {};
  }

  ++sessionGen_;
  fileExt_ = sanitizeExt(fileExt);
  token_ = generateToken();
  expectedPath_ = QStringLiteral("/%1.%2").arg(token_, fileExt_);
  initialUrl_ = initialUrl;
  resolvedUrl_ = initialUrl;
  contentType_.clear();
  totalSize_ = -1;
  acceptsRanges_ = true;
  lastError_.clear();
  cacheDisabled_ = false;
  cachedRanges_.clear();
  cachedBytes_ = 0;
  lastEmittedProgress_ = 0.0;
  cacheState_ = std::make_shared<CacheState>();
  cacheState_->templatePath = QDir::temp().filePath(QStringLiteral("libfurry-stream-XXXXXX.%1").arg(fileExt_));

  QUrl u;
  u.setScheme(QStringLiteral("http"));
  u.setHost(QStringLiteral("127.0.0.1"));
  u.setPort(server_.serverPort());
  u.setPath(expectedPath_);
  proxyUrl_ = u;

  emit bufferedProgressChanged(0.0);
  return proxyUrl_;
}

void VideoStreamProxy::stopStream() {
  ++sessionGen_;
  auto active = std::move(clients_);
  clients_.clear();
  for (const auto &conn : active) {
    if (!conn) continue;
    if (conn->reply) {
      abortSilently(conn->reply, this);
      conn->reply = nullptr;
    }
    if (conn->socket) {
      disconnect(conn->socket, nullptr, this, nullptr);
      conn->socket->abort();
      conn->socket->deleteLater();
      conn->socket = nullptr;
    }
  }
  token_.clear();
  expectedPath_.clear();
  initialUrl_.clear();
  resolvedUrl_.clear();
  proxyUrl_.clear();
  contentType_.clear();
  totalSize_ = -1;
  acceptsRanges_ = true;
  cachedRanges_.clear();
  cachedBytes_ = 0;
  lastEmittedProgress_ = -1.0;
  cacheDisabled_ = false;
  if (cacheState_) {
    auto oldState = std::move(cacheState_);
    oldState->closed.store(true, std::memory_order_release);
    cachePool_.start([oldState = std::move(oldState)]() {
      if (oldState->file) {
        oldState->file->close();
        oldState->file.reset();
      }
    });
  }
}

double VideoStreamProxy::bufferedFraction() const {
  if (totalSize_ <= 0) return 0.0;
  return std::clamp(double(cachedBytes_) / double(totalSize_), 0.0, 1.0);
}

QVector<std::pair<double, double>> VideoStreamProxy::bufferedSegments() const {
  QVector<std::pair<double, double>> out;
  if (totalSize_ <= 0) return out;
  out.reserve(cachedRanges_.size());
  const double inv = 1.0 / double(totalSize_);
  for (const auto &r : cachedRanges_) {
    out.push_back({std::clamp(double(r.start) * inv, 0.0, 1.0), std::clamp(double(r.end) * inv, 0.0, 1.0)});
  }
  return out;
}

void VideoStreamProxy::recordCachedBytes(qint64 offset, const QByteArray &chunk) {
  if (chunk.isEmpty() || offset < 0 || offset + chunk.size() > kMaxStreamBytes) return;
  if (cacheDisabled_ || !cacheState_ || cacheState_->failed.load(std::memory_order_acquire)) return;
  const qint64 chunkSize = chunk.size();
  if (cacheState_->pendingWriteBytes.load(std::memory_order_acquire) + chunkSize > kMaxPendingCacheBytes) {
    // Slow disk fallback: skip caching this chunk rather than stalling playback or growing RAM unbounded.
    return;
  }

  // Offload file creation, sparse/zero-fill seek+write, and flush onto the serial cache worker thread
  // so slow disks and MP4 moov-at-end seeks never block the GUI thread.
  cacheState_->pendingWriteBytes.fetch_add(chunkSize, std::memory_order_acq_rel);
  QPointer<VideoStreamProxy> guard(this);
  const quint64 gen = sessionGen_;
  auto state = cacheState_;
  cachePool_.start([guard, state = std::move(state), gen, offset, chunk, chunkSize]() {
    auto releasePending = [&]() { state->pendingWriteBytes.fetch_sub(chunkSize, std::memory_order_acq_rel); };
    if (state->closed.load(std::memory_order_acquire) || state->failed.load(std::memory_order_acquire)) {
      releasePending();
      return;
    }
    if (!state->file) {
      auto tf = std::make_unique<QTemporaryFile>(state->templatePath);
      tf->setAutoRemove(true);
      if (!tf->open()) {
        state->failed.store(true, std::memory_order_release);
        releasePending();
        if (guard) {
          QMetaObject::invokeMethod(
              guard,
              [guard, gen]() {
                if (!guard || gen != guard->sessionGen_) return;
                guard->cacheDisabled_ = true;
                guard->cachedRanges_.clear();
                guard->cachedBytes_ = 0;
              },
              Qt::QueuedConnection);
        }
        return;
      }
      state->file = std::move(tf);
    }
    if (!state->file->seek(offset) || state->file->write(chunk) != chunkSize) {
      state->failed.store(true, std::memory_order_release);
      releasePending();
      if (guard) {
        QMetaObject::invokeMethod(
            guard,
            [guard, gen]() {
              if (!guard || gen != guard->sessionGen_) return;
              guard->cacheDisabled_ = true;
              guard->cachedRanges_.clear();
              guard->cachedBytes_ = 0;
            },
            Qt::QueuedConnection);
      }
      return;
    }
    releasePending();
  });

  ByteRange added{offset, offset + chunkSize};
  QVector<ByteRange> merged;
  merged.reserve(cachedRanges_.size() + 1);
  bool inserted = false;
  for (const auto &r : cachedRanges_) {
    if (r.end < added.start) {
      merged.push_back(r);
    } else if (added.end < r.start) {
      if (!inserted) {
        merged.push_back(added);
        inserted = true;
      }
      merged.push_back(r);
    } else {
      added.start = std::min(added.start, r.start);
      added.end = std::max(added.end, r.end);
    }
  }
  if (!inserted) merged.push_back(added);
  cachedRanges_ = std::move(merged);

  qint64 sum = 0;
  for (const auto &r : cachedRanges_) sum += (r.end - r.start);
  cachedBytes_ = sum;

  if (totalSize_ > 0) {
    const double frac = bufferedFraction();
    if (lastEmittedProgress_ < 0.0 || frac >= 1.0 || std::abs(frac - lastEmittedProgress_) >= 0.005) {
      lastEmittedProgress_ = frac;
      emit bufferedProgressChanged(frac);
    }
  }
}

qint64 VideoStreamProxy::cachedSpanEnd(qint64 offset) const {
  if (cacheDisabled_ || !cacheState_ || cacheState_->failed.load(std::memory_order_acquire)) return offset;
  for (const auto &r : cachedRanges_) {
    if (offset >= r.start && offset < r.end) return r.end;
    if (r.start > offset) break;
  }
  return offset;
}

QByteArray VideoStreamProxy::effectiveContentType() const {
  if (!contentType_.isEmpty()) return contentType_;
  if (fileExt_ == QLatin1String("webm")) return QByteArrayLiteral("video/webm");
  if (fileExt_ == QLatin1String("mp4") || fileExt_ == QLatin1String("m4v")) return QByteArrayLiteral("video/mp4");
  if (fileExt_ == QLatin1String("ogv") || fileExt_ == QLatin1String("ogg")) return QByteArrayLiteral("video/ogg");
  if (fileExt_ == QLatin1String("mov")) return QByteArrayLiteral("video/quicktime");
  return QByteArrayLiteral("application/octet-stream");
}

void VideoStreamProxy::onNewConnection() {
  const quint64 gen = sessionGen_;
  while (QTcpSocket *sock = server_.nextPendingConnection()) {
    if (token_.isEmpty()) {
      sock->abort();
      sock->deleteLater();
      continue;
    }
    // Evict oldest active client if FFmpeg opens many connections during rapid seeking.
    while (clients_.size() >= kMaxConcurrentClients) {
      closeClient(clients_.front());
    }
    auto conn = std::make_shared<ClientConn>();
    conn->socket = sock;
    clients_.push_back(conn);

    connect(sock, &QTcpSocket::readyRead, this, [this, conn, gen]() {
      if (gen != sessionGen_) return;
      onSocketReadyRead(conn, gen);
    });
    connect(sock, &QTcpSocket::bytesWritten, this, [this, conn, gen](qint64) {
      if (gen != sessionGen_) return;
      onSocketBytesWritten(conn, gen);
    });
    connect(sock, &QTcpSocket::disconnected, this, [this, conn, gen]() {
      if (gen != sessionGen_) return;
      closeClient(conn);
    });
  }
}

void VideoStreamProxy::closeClient(const std::shared_ptr<ClientConn> &conn) {
  if (!conn) return;
  if (conn->reply) {
    abortSilently(conn->reply, this);
    conn->reply = nullptr;
  }
  if (conn->socket) {
    disconnect(conn->socket, nullptr, this, nullptr);
    conn->socket->close();
    conn->socket->deleteLater();
    conn->socket = nullptr;
  }
  clients_.removeAll(conn);
}

void VideoStreamProxy::onSocketReadyRead(const std::shared_ptr<ClientConn> &conn, quint64 gen) {
  if (!conn || !conn->socket || conn->reqParsed) return;
  conn->reqBuf.append(conn->socket->readAll());
  if (conn->reqBuf.size() > kMaxHeaderBytes) {
    sendSimpleResponse(conn, 431, QByteArrayLiteral("Request Header Fields Too Large"));
    return;
  }
  const int hdrEnd = conn->reqBuf.indexOf("\r\n\r\n");
  if (hdrEnd < 0) return;

  conn->reqParsed = true;
  const QByteArray rawHdr = conn->reqBuf.left(hdrEnd);
  const QList<QByteArray> lines = rawHdr.split('\n');
  if (lines.isEmpty()) {
    sendSimpleResponse(conn, 400, QByteArrayLiteral("Bad Request"));
    return;
  }
  const QList<QByteArray> parts = lines[0].trimmed().split(' ');
  if (parts.size() < 2) {
    sendSimpleResponse(conn, 400, QByteArrayLiteral("Bad Request"));
    return;
  }
  const QByteArray method = parts[0].trimmed().toUpper();
  const QByteArray rawTarget = parts[1].trimmed();
  const int qIdx = rawTarget.indexOf('?');
  const QString path = QString::fromUtf8(qIdx >= 0 ? rawTarget.left(qIdx) : rawTarget);

  if (method != "GET" && method != "HEAD") {
    sendSimpleResponse(conn, 405, QByteArrayLiteral("Method Not Allowed"), "Allow: GET, HEAD\r\n");
    return;
  }
  if (path != expectedPath_) {
    sendSimpleResponse(conn, 404, QByteArrayLiteral("Not Found"));
    return;
  }

  conn->isHead = (method == "HEAD");
  for (int i = 1; i < lines.size(); ++i) {
    const QByteArray line = lines[i].trimmed();
    const int colon = line.indexOf(':');
    if (colon <= 0) continue;
    if (line.left(colon).trimmed().toLower() == "range") {
      qint64 s = 0, e = -1;
      if (parseSingleByteRange(line.mid(colon + 1), totalSize_, &s, &e)) {
        conn->hasRange = true;
        conn->reqStart = s;
        conn->reqEnd = e;
      }
    }
  }

  handleParsedRequest(conn, gen);
}

void VideoStreamProxy::handleParsedRequest(const std::shared_ptr<ClientConn> &conn, quint64 gen) {
  if (!conn || !conn->socket) return;

  if (conn->isHead) {
    if (totalSize_ >= 0) {
      sendMediaHeaders(conn, 200, totalSize_, 0, totalSize_ > 0 ? totalSize_ - 1 : -1, totalSize_);
      finishClientSocket(conn);
      return;
    }
    startUpstream(conn, resolvedUrl_, 0, -1, true, 0, gen);
    return;
  }

  // If we already know totalSize_ and have cached data at reqStart, reply immediately from cache!
  if (totalSize_ > 0) {
    if (conn->reqStart >= totalSize_) {
      sendSimpleResponse(conn, 416, QByteArrayLiteral("Range Not Satisfiable"),
                         "Content-Range: bytes */" + QByteArray::number(totalSize_) + "\r\n");
      return;
    }
    const qint64 effectiveEnd = (conn->reqEnd >= 0) ? std::min(conn->reqEnd, totalSize_ - 1) : (totalSize_ - 1);
    if (effectiveEnd < conn->reqStart) {
      sendSimpleResponse(conn, 416, QByteArrayLiteral("Range Not Satisfiable"),
                         "Content-Range: bytes */" + QByteArray::number(totalSize_) + "\r\n");
      return;
    }
    conn->cursor = conn->reqStart;
    conn->sendEnd = effectiveEnd;

    if (cachedSpanEnd(conn->cursor) > conn->cursor) {
      const int status = conn->hasRange ? 206 : 200;
      sendMediaHeaders(conn, status, effectiveEnd - conn->reqStart + 1, conn->reqStart, effectiveEnd, totalSize_);
      pumpClient(conn, gen);
      return;
    }
    // Cache miss at reqStart: stream directly from upstream starting at reqStart.
    startUpstream(conn, resolvedUrl_, conn->reqStart, effectiveEnd, false, 0, gen);
    return;
  }

  // First request on this stream (totalSize_ unknown): fetch upstream directly.
  conn->cursor = conn->reqStart;
  conn->sendEnd = conn->reqEnd;
  startUpstream(conn, resolvedUrl_, conn->reqStart, conn->reqEnd, false, 0, gen);
}

void VideoStreamProxy::pumpClient(const std::shared_ptr<ClientConn> &conn, quint64 gen) {
  if (gen != sessionGen_ || !conn || !conn->socket) return;
  if (conn->socket->state() != QAbstractSocket::ConnectedState) return;
  if (conn->reply || conn->cacheReadInFlight) return;  // driven by upstream reply or pending cache read

  if (conn->sendEnd >= 0 && conn->cursor <= conn->sendEnd) {
    if (conn->socket->bytesToWrite() >= kHighWaterBytes) return;  // wait for bytesWritten
    const qint64 spanEnd = cachedSpanEnd(conn->cursor);
    if (spanEnd > conn->cursor && cacheState_) {
      const qint64 avail = std::min(spanEnd - conn->cursor, conn->sendEnd - conn->cursor + 1);
      const qint64 toRead = std::min(avail, kCacheReadChunk);
      const qint64 readOffset = conn->cursor;
      conn->cacheReadInFlight = true;
      QPointer<VideoStreamProxy> guard(this);
      auto state = cacheState_;
      cachePool_.start([guard, conn, gen, state = std::move(state), readOffset, toRead]() {
        QByteArray chunk;
        if (!state->closed.load(std::memory_order_acquire) && !state->failed.load(std::memory_order_acquire) &&
            state->file && state->file->isOpen() && state->file->seek(readOffset)) {
          chunk = state->file->read(toRead);
        }
        if (!guard) return;
        QMetaObject::invokeMethod(
            guard,
            [guard, conn, gen, readOffset, chunk = std::move(chunk)]() mutable {
              if (!guard) return;
              if (gen != guard->sessionGen_ || !conn->socket ||
                  conn->socket->state() != QAbstractSocket::ConnectedState || conn->reply ||
                  conn->cursor != readOffset) {
                conn->cacheReadInFlight = false;
                return;
              }
              if (!chunk.isEmpty()) {
                conn->cursor += chunk.size();
                conn->socket->write(chunk);
                conn->cacheReadInFlight = false;
                guard->pumpClient(conn, gen);
                return;
              }
              // Cache read failed unexpectedly; disable cache and fetch remainder upstream.
              conn->cacheReadInFlight = false;
              guard->cacheDisabled_ = true;
              guard->cachedRanges_.clear();
              guard->cachedBytes_ = 0;
              guard->startUpstream(conn, guard->resolvedUrl_, conn->cursor, conn->sendEnd, false, 0, gen);
            },
            Qt::QueuedConnection);
      });
      return;
    }
    // Seamlessly continue remaining uncached tail from upstream!
    startUpstream(conn, resolvedUrl_, conn->cursor, conn->sendEnd, false, 0, gen);
    return;
  }

  if (conn->sendEnd >= 0 && conn->cursor > conn->sendEnd) {
    finishClientSocket(conn);
  }
}

void VideoStreamProxy::drainUpstream(const std::shared_ptr<ClientConn> &conn, quint64 gen) {
  if (gen != sessionGen_ || !conn || !conn->socket || !conn->reply) return;
  if (conn->upstreamWaitingHeaders || conn->upstreamIsRedirect || conn->upstreamFailed) return;

  QNetworkReply *reply = conn->reply;
  while (conn->socket && conn->reply == reply && reply->bytesAvailable() > 0 &&
         conn->socket->bytesToWrite() < kHighWaterBytes) {
    const QByteArray chunk = reply->read(kCacheReadChunk);
    if (chunk.isEmpty()) break;
    const qint64 chunkStart = conn->upstreamOffset;
    if (chunkStart + chunk.size() > kMaxStreamBytes) {
      conn->upstreamFailed = true;
      lastError_ = QStringLiteral("Video exceeds 100 MiB size limit");
      abortSilently(reply, this);
      conn->reply = nullptr;
      emit streamError(lastError_);
      closeClient(conn);
      return;
    }
    recordCachedBytes(chunkStart, chunk);
    conn->upstreamOffset += chunk.size();

    const qint64 chunkEndExcl = chunkStart + chunk.size();
    if (chunkEndExcl > conn->cursor) {
      const qint64 skip = std::max<qint64>(0, conn->cursor - chunkStart);
      qint64 count = chunk.size() - skip;
      if (conn->sendEnd >= 0) {
        const qint64 remaining = conn->sendEnd - conn->cursor + 1;
        count = std::min(count, std::max<qint64>(0, remaining));
      }
      if (count > 0) {
        conn->socket->write(chunk.constData() + skip, count);
        conn->cursor += count;
      }
      if (conn->sendEnd >= 0 && conn->cursor > conn->sendEnd) {
        abortSilently(reply, this);
        conn->reply = nullptr;
        finishClientSocket(conn);
        return;
      }
    }
  }
}

void VideoStreamProxy::onSocketBytesWritten(const std::shared_ptr<ClientConn> &conn, quint64 gen) {
  if (gen != sessionGen_ || !conn || !conn->socket) return;
  if (conn->reply) {
    drainUpstream(conn, gen);
    return;
  }
  pumpClient(conn, gen);
}

void VideoStreamProxy::startUpstream(const std::shared_ptr<ClientConn> &conn, const QUrl &url,
                                     qint64 rangeStart, qint64 rangeEnd, bool isHead, int hopCount, quint64 gen) {
  if (gen != sessionGen_ || !conn || !conn->socket) return;
  if (!url.isValid() || !policy_.isAllowedMediaUrl(url)) {
    lastError_ = QStringLiteral("Blocked disallowed media URL");
    emit streamError(lastError_);
    if (!conn->headersSent) sendSimpleResponse(conn, 502, QByteArrayLiteral("Bad Gateway"));
    else closeClient(conn);
    return;
  }

  QNetworkRequest req = makeSecureRequest(url, true);
  req.setRawHeader("Accept-Encoding", "identity");
  if (!isHead && (rangeStart > 0 || rangeEnd >= 0 || conn->hasRange)) {
    QByteArray rangeHdr = "bytes=" + QByteArray::number(rangeStart) + "-";
    if (rangeEnd >= rangeStart) rangeHdr += QByteArray::number(rangeEnd);
    req.setRawHeader("Range", rangeHdr);
  }

  conn->upstreamWaitingHeaders = true;
  conn->upstreamFailed = false;
  conn->upstreamIsRedirect = false;
  conn->redirectHops = hopCount;
  conn->currentUpstreamUrl = url;
  conn->upstreamOffset = rangeStart;

  QNetworkReply *reply = isHead ? nam_->head(req) : nam_->get(req);
  reply->setReadBufferSize(kUpstreamReadBuf);
  conn->reply = reply;

  auto processHeaders = [this, conn, reply, rangeEnd, isHead]() -> bool {
    if (!conn->upstreamWaitingHeaders) return !conn->upstreamFailed && !conn->upstreamIsRedirect;
    const QVariant statusVar = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute);
    if (!statusVar.isValid()) return false;
    conn->upstreamWaitingHeaders = false;
    const int status = statusVar.toInt();

    if (isRedirectStatus(status)) {
      conn->upstreamIsRedirect = true;
      return false;
    }

    if (status != 200 && status != 206) {
      conn->upstreamFailed = true;
      lastError_ = QStringLiteral("Video server returned HTTP %1").arg(status);
      abortSilently(reply, this);
      conn->reply = nullptr;
      emit streamError(lastError_);
      if (!conn->headersSent) {
        sendSimpleResponse(conn, status == 416 ? 416 : 502,
                           status == 416 ? QByteArrayLiteral("Range Not Satisfiable") : QByteArrayLiteral("Bad Gateway"));
      } else {
        closeClient(conn);
      }
      return false;
    }

    const QByteArray ct = reply->rawHeader("Content-Type").trimmed();
    if (!ct.isEmpty()) contentType_ = ct;
    const QByteArray ar = reply->rawHeader("Accept-Ranges").trimmed().toLower();
    if (ar == "none") acceptsRanges_ = false;
    else if (ar == "bytes") acceptsRanges_ = true;

    qint64 respLen = -1;
    const QVariant clVar = reply->header(QNetworkRequest::ContentLengthHeader);
    if (clVar.isValid()) respLen = clVar.toLongLong();

    if (status == 206) {
      qint64 crStart = 0, crEnd = 0, crTotal = -1;
      if (!parseContentRange(reply->rawHeader("Content-Range"), &crStart, &crEnd, &crTotal)) {
        conn->upstreamFailed = true;
        lastError_ = QStringLiteral("Invalid Content-Range from video server");
        abortSilently(reply, this);
        conn->reply = nullptr;
        emit streamError(lastError_);
        if (!conn->headersSent) sendSimpleResponse(conn, 502, QByteArrayLiteral("Bad Gateway"));
        else closeClient(conn);
        return false;
      }
      if ((crTotal > 0 && crTotal > kMaxStreamBytes) || crEnd >= kMaxStreamBytes) {
        conn->upstreamFailed = true;
        lastError_ = QStringLiteral("Video exceeds 100 MiB size limit");
        abortSilently(reply, this);
        conn->reply = nullptr;
        emit streamError(lastError_);
        if (!conn->headersSent) sendSimpleResponse(conn, 413, QByteArrayLiteral("Payload Too Large"));
        else closeClient(conn);
        return false;
      }
      if (crTotal > 0) totalSize_ = crTotal;
      acceptsRanges_ = true;
      conn->upstreamOffset = crStart;
      if (!conn->headersSent) {
        const qint64 effectiveEnd = (rangeEnd >= 0) ? std::min(rangeEnd, crEnd) : crEnd;
        conn->cursor = std::max(conn->reqStart, crStart);
        conn->sendEnd = effectiveEnd;
        sendMediaHeaders(conn, 206, effectiveEnd - conn->cursor + 1, conn->cursor, effectiveEnd, totalSize_);
      }
    } else {
      // HTTP 200 OK
      if (respLen > kMaxStreamBytes) {
        conn->upstreamFailed = true;
        lastError_ = QStringLiteral("Video exceeds 100 MiB size limit");
        abortSilently(reply, this);
        conn->reply = nullptr;
        emit streamError(lastError_);
        if (!conn->headersSent) sendSimpleResponse(conn, 413, QByteArrayLiteral("Payload Too Large"));
        else closeClient(conn);
        return false;
      }
      if (respLen >= 0) totalSize_ = respLen;
      conn->upstreamOffset = 0;

      if (isHead) {
        if (!conn->headersSent) {
          sendMediaHeaders(conn, 200, totalSize_, 0, totalSize_ > 0 ? totalSize_ - 1 : -1, totalSize_);
        }
        return true;
      }

      if (!conn->headersSent) {
        if (conn->reqStart == 0 && conn->reqEnd < 0) {
          conn->cursor = 0;
          conn->sendEnd = (totalSize_ > 0) ? (totalSize_ - 1) : -1;
          sendMediaHeaders(conn, 200, totalSize_, 0, conn->sendEnd, totalSize_);
        } else if (totalSize_ > 0) {
          if (conn->reqStart >= totalSize_) {
            abortSilently(reply, this);
            conn->reply = nullptr;
            sendSimpleResponse(conn, 416, QByteArrayLiteral("Range Not Satisfiable"),
                               "Content-Range: bytes */" + QByteArray::number(totalSize_) + "\r\n");
            return false;
          }
          const qint64 effectiveEnd = (conn->reqEnd >= 0) ? std::min(conn->reqEnd, totalSize_ - 1) : (totalSize_ - 1);
          conn->cursor = conn->reqStart;
          conn->sendEnd = effectiveEnd;
          sendMediaHeaders(conn, conn->hasRange ? 206 : 200,
                           effectiveEnd - conn->reqStart + 1, conn->reqStart, effectiveEnd, totalSize_);
        } else {
          // Unknown length and non-zero range requested from a server that returned 200 without Content-Length.
          conn->cursor = conn->reqStart;
          conn->sendEnd = -1;
          sendMediaHeaders(conn, 200, -1, 0, -1, -1);
        }
      }
    }
    return true;
  };

  connect(reply, &QNetworkReply::metaDataChanged, this, [processHeaders, gen, this]() {
    if (gen != sessionGen_) return;
    processHeaders();
  });

  connect(reply, &QNetworkReply::readyRead, this, [this, conn, reply, processHeaders, isHead, gen]() {
    if (gen != sessionGen_ || !conn || !conn->socket || conn->reply != reply) return;
    if (isHead) {
      reply->readAll();
      return;
    }
    if (!processHeaders()) {
      if (conn->upstreamIsRedirect) reply->readAll();
      return;
    }
    drainUpstream(conn, gen);
  });

  connect(reply, &QNetworkReply::finished, this, [this, conn, reply, processHeaders, rangeStart, rangeEnd, isHead, gen]() {
    reply->deleteLater();
    if (gen != sessionGen_ || !conn || conn->reply != reply) return;
    conn->reply = nullptr;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (conn->upstreamIsRedirect || isRedirectStatus(status)) {
      const QUrl loc = parseRedirectLocation(reply->attribute(QNetworkRequest::RedirectionTargetAttribute),
                                             reply->rawHeader("Location"));
      QUrl resolved;
      const QString err = validateRedirect(conn->currentUpstreamUrl, loc, isHead ? "HEAD" : "GET",
                                           true, conn->redirectHops, policy_, &resolved);
      if (err.isEmpty()) {
        resolvedUrl_ = resolved;
        startUpstream(conn, resolved, rangeStart, rangeEnd, isHead, conn->redirectHops + 1, gen);
        return;
      }
      lastError_ = err;
      emit streamError(err);
      if (!conn->headersSent) sendSimpleResponse(conn, 502, QByteArrayLiteral("Bad Gateway"));
      else closeClient(conn);
      return;
    }

    if (conn->upstreamFailed) return;

    if (reply->error() != QNetworkReply::NoError && reply->error() != QNetworkReply::RemoteHostClosedError) {
      lastError_ = reply->errorString();
      emit streamError(lastError_);
      if (!conn->headersSent) sendSimpleResponse(conn, 502, QByteArrayLiteral("Bad Gateway"));
      else closeClient(conn);
      return;
    }

    if (conn->upstreamWaitingHeaders && !processHeaders()) return;

    if (!isHead && reply->bytesAvailable() > 0 && conn->socket) {
      const QByteArray tail = reply->readAll();
      if (!tail.isEmpty()) {
        const qint64 chunkStart = conn->upstreamOffset;
        if (chunkStart + tail.size() > kMaxStreamBytes) {
          lastError_ = QStringLiteral("Video exceeds 100 MiB size limit");
          emit streamError(lastError_);
          closeClient(conn);
          return;
        }
        recordCachedBytes(chunkStart, tail);
        conn->upstreamOffset += tail.size();
        const qint64 chunkEndExcl = chunkStart + tail.size();
        if (chunkEndExcl > conn->cursor) {
          const qint64 skip = std::max<qint64>(0, conn->cursor - chunkStart);
          qint64 count = tail.size() - skip;
          if (conn->sendEnd >= 0) {
            const qint64 remaining = conn->sendEnd - conn->cursor + 1;
            count = std::min(count, std::max<qint64>(0, remaining));
          }
          if (count > 0) {
            conn->socket->write(tail.constData() + skip, count);
            conn->cursor += count;
          }
        }
      }
    }

    // If totalSize_ was unknown on a 200 OK full transfer, finalize it now.
    if (!isHead && totalSize_ < 0 && rangeStart == 0 && conn->upstreamOffset > 0 &&
        reply->error() == QNetworkReply::NoError) {
      totalSize_ = conn->upstreamOffset;
      lastEmittedProgress_ = bufferedFraction();
      emit bufferedProgressChanged(lastEmittedProgress_);
    }

    finishClientSocket(conn);
  });
}

void VideoStreamProxy::finishClientSocket(const std::shared_ptr<ClientConn> &conn) {
  if (!conn) return;
  QPointer<QTcpSocket> sock = conn->socket;
  if (!sock) return;
  sock->flush();
  // flush() can emit disconnected() synchronously on loopback, which clears conn->socket.
  if (sock && conn->socket == sock) {
    sock->disconnectFromHost();
  }
}

void VideoStreamProxy::sendSimpleResponse(const std::shared_ptr<ClientConn> &conn, int status,
                                          const QByteArray &reason, const QByteArray &extraHeaders) {
  if (!conn || !conn->socket) return;
  conn->headersSent = true;
  QByteArray resp = "HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\n" +
                    "Content-Length: 0\r\nConnection: close\r\n" + extraHeaders + "\r\n";
  conn->socket->write(resp);
  finishClientSocket(conn);
}

void VideoStreamProxy::sendMediaHeaders(const std::shared_ptr<ClientConn> &conn, int status, qint64 contentLength,
                                        qint64 rangeStart, qint64 rangeEnd, qint64 totalSize) {
  if (!conn || !conn->socket || conn->headersSent) return;
  conn->headersSent = true;
  QByteArray resp = (status == 206) ? QByteArrayLiteral("HTTP/1.1 206 Partial Content\r\n")
                                    : QByteArrayLiteral("HTTP/1.1 200 OK\r\n");
  resp += "Content-Type: " + effectiveContentType() + "\r\n";
  resp += "Accept-Ranges: " + QByteArray(acceptsRanges_ ? "bytes" : "none") + "\r\n";
  resp += "Cache-Control: no-store\r\n";
  if (contentLength >= 0) {
    resp += "Content-Length: " + QByteArray::number(contentLength) + "\r\n";
  }
  if (status == 206 && rangeStart >= 0 && rangeEnd >= rangeStart) {
    resp += "Content-Range: bytes " + QByteArray::number(rangeStart) + "-" + QByteArray::number(rangeEnd) + "/" +
            (totalSize > 0 ? QByteArray::number(totalSize) : QByteArrayLiteral("*")) + "\r\n";
  }
  resp += "Connection: close\r\n\r\n";
  conn->socket->write(resp);
}

}  // namespace libfurry
