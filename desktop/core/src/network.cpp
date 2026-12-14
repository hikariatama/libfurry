#include "network.h"

#include <QNetworkReply>

#include <QDateTime>
#include <QLocale>
#include <QRegularExpression>
#include <QTimeZone>
#include <algorithm>
#include <cmath>

namespace libfurry {

static bool hasUserInfo(const QUrl &url) {
  return !url.userName().isEmpty() || !url.password().isEmpty() || !url.userInfo().isEmpty() ||
         url.authority(QUrl::FullyEncoded).contains(QLatin1Char('@'));
}

static bool hasUserInfoOrPort(const QUrl &url) {
  return hasUserInfo(url) || url.port(-1) != -1;
}

static bool isSafeMediaPath(const QUrl &url) {
  const QString encoded = url.path(QUrl::FullyEncoded);
  const QString decoded = url.path(QUrl::FullyDecoded);
  if (!encoded.startsWith(QLatin1String("/data/")) || !decoded.startsWith(QLatin1String("/data/"))) return false;
  // Reject backslashes, encoded slashes/backslashes/nulls, and dot traversal segments.
  const QString encLower = encoded.toLower();
  if (encoded.contains(QLatin1Char('\\')) || decoded.contains(QLatin1Char('\\')) ||
      decoded.contains(QChar(0)) || encLower.contains(QLatin1String("%5c")) ||
      encLower.contains(QLatin1String("%2f")) || encLower.contains(QLatin1String("%00"))) {
    return false;
  }
  for (const QString &seg : decoded.split(QLatin1Char('/'))) {
    if (seg == QLatin1String(".") || seg == QLatin1String("..")) return false;
  }
  const QUrl norm = url.adjusted(QUrl::NormalizePathSegments);
  return norm.path(QUrl::FullyDecoded).startsWith(QLatin1String("/data/"));
}

bool isRedirectStatus(int status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

QUrl parseRedirectLocation(const QVariant &redirAttr, const QByteArray &locHeader) {
  QUrl u;
  if (!locHeader.isEmpty()) {
    const QByteArray trimmed = locHeader.trimmed();
    for (char c : trimmed) {
      const unsigned char uc = static_cast<unsigned char>(c);
      if (uc < 0x20 || uc == 0x7f || c == '\\') return QUrl();
    }
    u = QUrl::fromEncoded(trimmed, QUrl::StrictMode);
  } else if (redirAttr.isValid()) {
    u = redirAttr.toUrl();
  } else {
    return QUrl();
  }
  if (!u.isValid()) return QUrl();
  const auto hasBadChars = [](const QString &s) {
    for (QChar ch : s) {
      if (ch.unicode() < 0x20 || ch.unicode() == 0x7f || ch == QLatin1Char('\\')) return true;
    }
    return false;
  };
  if (hasBadChars(u.host(QUrl::FullyDecoded)) || hasBadChars(u.path(QUrl::FullyDecoded)) ||
      hasBadChars(u.query(QUrl::FullyDecoded)) || hasBadChars(u.fragment(QUrl::FullyDecoded))) {
    return QUrl();
  }
  const QString enc = u.toString(QUrl::FullyEncoded).toLower();
  if (enc.contains(QLatin1String("%5c")) || enc.contains(QLatin1String("%00")) ||
      enc.contains(QLatin1String("%0d")) || enc.contains(QLatin1String("%0a"))) {
    return QUrl();
  }
  return u;
}

static bool isLoopbackHost(const QString &host) {
  return host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost") || host == QLatin1String("::1");
}

bool isAllowedApiUrlDefault(const QUrl &url) {
  if (!url.isValid() || url.isRelative()) return false;
  if (url.scheme().toLower() != QLatin1String("https")) return false;
  if (hasUserInfoOrPort(url)) return false;
  return url.host().toLower() == QLatin1String("e621.net");
}

bool isAllowedMediaUrlDefault(const QUrl &url) {
  if (!url.isValid() || url.isRelative()) return false;
  if (url.scheme().toLower() != QLatin1String("https")) return false;
  if (hasUserInfoOrPort(url)) return false;
  static const QRegularExpression kHostRe(QStringLiteral("^(?:static\\d*\\.)?(?:e621|e926)\\.net$"),
                                          QRegularExpression::CaseInsensitiveOption);
  if (!kHostRe.match(url.host()).hasMatch()) return false;
  return isSafeMediaPath(url);
}

bool NetworkPolicy::isAllowedApiUrl(const QUrl &url) const {
  if (apiBaseOverride.isValid() && isLoopbackHost(apiBaseOverride.host())) {
    if (!url.isValid() || url.isRelative()) return false;
    return url.scheme() == apiBaseOverride.scheme() &&
           url.host().toLower() == apiBaseOverride.host().toLower() &&
           url.port() == apiBaseOverride.port() &&
           !hasUserInfo(url);
  }
  return isAllowedApiUrlDefault(url);
}

bool NetworkPolicy::isAllowedMediaUrl(const QUrl &url) const {
  if (mediaBaseOverride.isValid() && isLoopbackHost(mediaBaseOverride.host())) {
    if (!url.isValid() || url.isRelative()) return false;
    return url.scheme() == mediaBaseOverride.scheme() &&
           url.host().toLower() == mediaBaseOverride.host().toLower() &&
           url.port() == mediaBaseOverride.port() &&
           !hasUserInfo(url) &&
           isSafeMediaPath(url);
  }
  return isAllowedMediaUrlDefault(url);
}

QString NetworkPolicy::apiOrigin() const {
  if (apiBaseOverride.isValid() && isLoopbackHost(apiBaseOverride.host())) {
    return apiBaseOverride.toString(QUrl::RemovePath | QUrl::RemoveQuery | QUrl::RemoveFragment);
  }
  return QString::fromLatin1(kApiOrigin);
}

QUrl NetworkPolicy::resolveApiUrl(const QString &pathAndQuery) const {
  QUrl base = (apiBaseOverride.isValid() && isLoopbackHost(apiBaseOverride.host()))
                  ? apiBaseOverride
                  : QUrl(QString::fromLatin1(kApiOrigin));
  return base.resolved(QUrl(pathAndQuery));
}

QString validateRedirect(const QUrl &currentUrl, const QUrl &locationHeader, const QByteArray &method,
                         bool media, int hopCount, const NetworkPolicy &policy, QUrl *resolvedOut) {
  const QByteArray upper = method.toUpper();
  if (!media && upper != "GET" && upper != "HEAD") {
    return QStringLiteral("Redirects are not allowed for account actions");
  }
  if (hopCount >= kMaxRedirects) {
    return QStringLiteral("Too many redirects");
  }
  if (!locationHeader.isValid() || locationHeader.isEmpty()) {
    return QStringLiteral("Invalid redirect location");
  }
  const QUrl next = currentUrl.resolved(locationHeader);
  const bool allowed = media ? policy.isAllowedMediaUrl(next) : policy.isAllowedApiUrl(next);
  if (!allowed) {
    return media ? QStringLiteral("Blocked media redirect outside e621/e926")
                 : QStringLiteral("Blocked API redirect outside e621.net");
  }
  if (resolvedOut) *resolvedOut = next;
  return {};
}

int parseRetryAfterMs(const QByteArray &headerValue, qint64 nowEpochSecs) {
  const QString trimmed = QString::fromLatin1(headerValue).trimmed();
  if (trimmed.isEmpty()) return 1000;
  bool ok = false;
  const double seconds = trimmed.toDouble(&ok);
  if (ok && std::isfinite(seconds)) {
    return int(std::llround(std::clamp(seconds, 0.5, 5.0) * 1000.0));
  }
  // Support RFC 7231 HTTP-date formats (IMF-fixdate, RFC 850, asctime)
  const QLocale c(QLocale::C);
  QDateTime dt = c.toDateTime(trimmed, QStringLiteral("ddd, dd MMM yyyy HH:mm:ss 'GMT'"));
  if (!dt.isValid()) dt = c.toDateTime(trimmed, QStringLiteral("dddd, dd-MMM-yy HH:mm:ss 'GMT'"));
  if (!dt.isValid()) dt = c.toDateTime(trimmed, QStringLiteral("ddd MMM d HH:mm:ss yyyy"));
  if (dt.isValid()) {
    dt.setTimeZone(QTimeZone::utc());
    const qint64 now = nowEpochSecs >= 0 ? nowEpochSecs : QDateTime::currentSecsSinceEpoch();
    const qint64 deltaMs = (dt.toSecsSinceEpoch() - now) * 1000;
    return int(std::clamp<qint64>(deltaMs, 500, 5000));
  }
  return 1000;
}

QNetworkRequest makeSecureRequest(const QUrl &url, bool isMedia, const std::optional<Credentials> &auth) {
  QNetworkRequest req(url);
  req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
  // Stateless HTTP Basic Auth only: never load or save cookies across accounts or guest sessions.
  req.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
  req.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
  req.setTransferTimeout(kRequestTimeoutMs);
  req.setRawHeader("User-Agent", QByteArray(kUserAgent));
  if (isMedia) {
    req.setRawHeader("Referer", QByteArray(kMediaReferer));
    // Avoid transparent compression interfering with exact Content-Length vs file.size validation.
    req.setRawHeader("Accept-Encoding", "identity");
  } else {
    req.setRawHeader("Accept", "application/json");
    if (auth.has_value() && auth->isValid()) {
      const QByteArray raw = (auth->username + QLatin1Char(':') + auth->apiKey).toUtf8();
      req.setRawHeader("Authorization", "Basic " + raw.toBase64());
    }
  }
  return req;
}

void abortSilently(QNetworkReply *reply, const QObject *receiver) {
  if (!reply) return;
  QObject::disconnect(reply, nullptr, receiver, nullptr);
  reply->abort();
  reply->deleteLater();
}

}  // namespace libfurry
