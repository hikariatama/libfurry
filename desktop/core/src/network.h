#pragma once

#include "types.h"
#include <QByteArray>
#include <QNetworkRequest>
#include <QObject>

class QNetworkReply;
#include <QUrl>
#include <functional>
#include <optional>

namespace libfurry {

// Aborts a reply without running the receiver's handlers. QNetworkReply::abort() emits finished()
// synchronously, so callers that are tearing down or have already moved on disconnect first.
// The reply is deleted later.
void abortSilently(QNetworkReply *reply, const QObject *receiver);

inline constexpr const char *kUserAgent = "libfurry/0.2 (personal Qt client; contact via e621)";
inline constexpr const char *kApiOrigin = "https://e621.net";
inline constexpr const char *kMediaReferer = "https://e621.net/";

struct NetworkPolicy {
  // In production, only https://e621.net and https://(static\d*\.)?(e621|e926).net/data/* are allowed.
  // In tests / QA mode, an explicit loopback override base URL (e.g. http://127.0.0.1:PORT) may be configured.
  QUrl apiBaseOverride;
  QUrl mediaBaseOverride;

  bool isAllowedApiUrl(const QUrl &url) const;
  bool isAllowedMediaUrl(const QUrl &url) const;
  QString apiOrigin() const;
  QUrl resolveApiUrl(const QString &pathAndQuery) const;
};

bool isAllowedApiUrlDefault(const QUrl &url);
bool isAllowedMediaUrlDefault(const QUrl &url);
bool isRedirectStatus(int status);
QUrl parseRedirectLocation(const QVariant &redirAttr, const QByteArray &locHeader);

// Validates a redirect hop before connecting. Returns error message if blocked, empty string if allowed.
QString validateRedirect(const QUrl &currentUrl, const QUrl &locationHeader, const QByteArray &method,
                         bool media, int hopCount, const NetworkPolicy &policy, QUrl *resolvedOut);

// Parses HTTP Retry-After header (delta-seconds or RFC 7231 HTTP-date).
// Returns clamped [500, 5000] ms delay. Fixes NaN bug when server sends HTTP-date.
int parseRetryAfterMs(const QByteArray &headerValue, qint64 nowEpochSecs = -1);

// Applies standard headers (User-Agent, optional Referer/Accept/Authorization) and disables automatic redirects.
QNetworkRequest makeSecureRequest(const QUrl &url, bool isMedia, const std::optional<Credentials> &auth = std::nullopt);

}  // namespace libfurry
