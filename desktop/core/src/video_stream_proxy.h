#pragma once

#include "network.h"
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryFile>
#include <QThreadPool>
#include <QUrl>
#include <QVector>
#include <atomic>
#include <memory>
#include <utility>

namespace libfurry {

// Localhost-only HTTP/1.1 Range streaming proxy for QMediaPlayer / FFmpeg.
//
// Why this exists:
// - FFmpeg only ever connects to http://127.0.0.1:<port>/<random-token>.<ext>, never the public internet.
// - Every upstream request and redirect hop (max 5) is validated via NetworkPolicy + makeSecureRequest().
// - Downloaded byte ranges are stored in a bounded temporary file (<= 100 MiB) so:
//   * Playback begins immediately while the video is still streaming.
//   * Seeking to any offset issues an upstream HTTP Range request immediately (supporting MP4 moov-at-end & WebM).
//   * Looping and seeking back into already-downloaded ranges hit local disk with zero extra network traffic.
//   * Exact buffered fraction is reported to the UI scrubber in real time.
class VideoStreamProxy : public QObject {
  Q_OBJECT
public:
  static constexpr qint64 kMaxStreamBytes = 100LL * 1024 * 1024;
  static constexpr int kMaxConcurrentClients = 8;

  explicit VideoStreamProxy(QNetworkAccessManager *nam, QObject *parent = nullptr);
  ~VideoStreamProxy() override;

  void setNetworkPolicy(const NetworkPolicy &policy) { policy_ = policy; }

  // Starts a new streaming session for `initialUrl`. Returns the loopback URL for QMediaPlayer,
  // or an empty QUrl if `initialUrl` is rejected by NetworkPolicy or the loopback server cannot bind.
  QUrl openStream(const QUrl &initialUrl, const QString &fileExt = QStringLiteral("mp4"));

  // Cancels all active clients and upstream replies, deletes the temp cache file, and invalidates the token.
  void stopStream();

  bool isActive() const { return !token_.isEmpty() && server_.isListening(); }
  QUrl proxyUrl() const { return proxyUrl_; }
  qint64 totalBytes() const { return totalSize_; }
  qint64 cachedBytes() const { return cachedBytes_; }
  double bufferedFraction() const;
  bool isFullyCached() const { return totalSize_ > 0 && cachedBytes_ >= totalSize_; }
  QString lastError() const { return lastError_; }

  // Exposed for UI visualization of cached ranges (each pair is [start, end) normalized to 0..1).
  QVector<std::pair<double, double>> bufferedSegments() const;

signals:
  void bufferedProgressChanged(double fraction);
  void streamError(const QString &message);

private:
  struct ByteRange {
    qint64 start = 0;  // inclusive
    qint64 end = 0;    // exclusive
  };

  struct CacheState {
    QString templatePath;
    std::unique_ptr<QTemporaryFile> file;  // Only touched on cachePool_ thread
    std::atomic<bool> failed{false};
    std::atomic<bool> closed{false};
    std::atomic<qint64> pendingWriteBytes{0};
  };

  struct ClientConn {
    QPointer<QTcpSocket> socket;
    QPointer<QNetworkReply> reply;
    QByteArray reqBuf;
    bool reqParsed = false;
    bool isHead = false;
    bool hasRange = false;
    bool cacheReadInFlight = false;
    qint64 reqStart = 0;
    qint64 reqEnd = -1;  // inclusive; -1 means until EOF
    qint64 cursor = 0;   // next byte offset to send to socket
    qint64 sendEnd = -1; // inclusive final byte offset to send (-1 if unknown length)
    qint64 upstreamOffset = 0;
    bool headersSent = false;
    bool upstreamWaitingHeaders = false;
    bool upstreamFailed = false;
    bool upstreamIsRedirect = false;
    int redirectHops = 0;
    QUrl currentUpstreamUrl;
  };

  void onNewConnection();
  void onSocketReadyRead(const std::shared_ptr<ClientConn> &conn, quint64 gen);
  void onSocketBytesWritten(const std::shared_ptr<ClientConn> &conn, quint64 gen);
  void handleParsedRequest(const std::shared_ptr<ClientConn> &conn, quint64 gen);
  void pumpClient(const std::shared_ptr<ClientConn> &conn, quint64 gen);
  void drainUpstream(const std::shared_ptr<ClientConn> &conn, quint64 gen);
  void startUpstream(const std::shared_ptr<ClientConn> &conn, const QUrl &url,
                     qint64 rangeStart, qint64 rangeEnd, bool isHead, int hopCount, quint64 gen);
  void sendSimpleResponse(const std::shared_ptr<ClientConn> &conn, int status, const QByteArray &reason,
                          const QByteArray &extraHeaders = {});
  void sendMediaHeaders(const std::shared_ptr<ClientConn> &conn, int status, qint64 contentLength,
                        qint64 rangeStart, qint64 rangeEnd, qint64 totalSize);
  void finishClientSocket(const std::shared_ptr<ClientConn> &conn);
  void closeClient(const std::shared_ptr<ClientConn> &conn);

  void recordCachedBytes(qint64 offset, const QByteArray &chunk);
  qint64 cachedSpanEnd(qint64 offset) const;
  QByteArray effectiveContentType() const;

  QNetworkAccessManager *nam_ = nullptr;
  NetworkPolicy policy_;
  QTcpServer server_;
  quint64 sessionGen_ = 0;

  QString token_;
  QString expectedPath_;
  QString fileExt_;
  QUrl initialUrl_;
  QUrl resolvedUrl_;
  QUrl proxyUrl_;

  QByteArray contentType_;
  qint64 totalSize_ = -1;
  bool acceptsRanges_ = true;
  QString lastError_;

  QThreadPool cachePool_;
  std::shared_ptr<CacheState> cacheState_;
  bool cacheDisabled_ = false;
  QVector<ByteRange> cachedRanges_;
  qint64 cachedBytes_ = 0;
  double lastEmittedProgress_ = -1.0;

  QVector<std::shared_ptr<ClientConn>> clients_;
};

}  // namespace libfurry
