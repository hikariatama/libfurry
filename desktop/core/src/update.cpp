#include "update.h"
#include "storage.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <monocypher-ed25519.h>
#include <monocypher.h>
#include <optional>
#include <thread>
#include <utility>
#include <vector>
#include <zlib.h>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace libfurry::update {

namespace {

#ifndef LIBFURRY_VERSION
#define LIBFURRY_VERSION "0.0.0"
#endif

#ifdef LIBFURRY_UPDATE_PUBKEY
const char *const kPublicKey = LIBFURRY_UPDATE_PUBKEY;
#else
const char *const kPublicKey = "RWSm2WxoONLkUrQ5BURwGxOYfOIo+U5E49LvEHXr8CZIV/sRDmKMQdYh";
#endif

const char *const kAllowedHosts[] = {
    "github.com",
    "objects.githubusercontent.com",
    "release-assets.githubusercontent.com",
};

constexpr quint64 kMaxPayloadBytes = quint64(2) << 30;
constexpr quint64 kMaxUnpackedBytes = quint64(8) << 30;

fs::path toFsPath(const QString &p) {
#ifdef Q_OS_WIN
  return fs::path(QDir::toNativeSeparators(p).toStdWString());
#else
  return fs::path(QFile::encodeName(p).constData());
#endif
}

QString siblingPath(const QString &install, const QString &suffix) {
  const QString clean = QDir::cleanPath(install);
  const QFileInfo fi(clean);
  const QString name = fi.fileName();
  if (name.isEmpty()) return {};
  return QDir(fi.path()).filePath(QStringLiteral(".%1.%2").arg(name, suffix));
}

void removePathQuiet(const QString &p) {
  if (p.isEmpty()) return;
  std::error_code ec;
  const fs::path fp = toFsPath(p);
  const auto st = fs::symlink_status(fp, ec);
  if (ec || st.type() == fs::file_type::not_found) return;
  if (st.type() == fs::file_type::directory) fs::remove_all(fp, ec);
  else fs::remove(fp, ec);
}

bool pathIsSymlink(const QString &p) {
  std::error_code ec;
  const auto st = fs::symlink_status(toFsPath(p), ec);
  return !ec && st.type() == fs::file_type::symlink;
}

bool pathExists(const QString &p) {
  std::error_code ec;
  return fs::symlink_status(toFsPath(p), ec).type() != fs::file_type::not_found;
}

bool setError(QString *out, const QString &msg) {
  if (out) *out = msg;
  return false;
}

struct PublicKey {
  QByteArray keyId;
  QByteArray key;
};

std::optional<PublicKey> parsePublicKey(const QString &base64, QString *errorOut) {
  const auto res = QByteArray::fromBase64Encoding(base64.trimmed().toLatin1(),
                                                  QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
  if (res.decodingStatus != QByteArray::Base64DecodingStatus::Ok || res.decoded.size() != 42 ||
      !res.decoded.startsWith("Ed")) {
    setError(errorOut, QStringLiteral("Invalid minisign public key encoding"));
    return std::nullopt;
  }
  return PublicKey{res.decoded.mid(2, 8), res.decoded.mid(10, 32)};
}

std::optional<std::vector<quint64>> parseVersionParts(const QString &version) {
  const QString core = version.section(QRegularExpression(QStringLiteral("[-+]")), 0, 0);
  std::vector<quint64> parts;
  for (const QString &part : core.split(QLatin1Char('.'))) {
    bool ok = false;
    const quint64 v = part.toULongLong(&ok);
    if (!ok || part.startsWith(QLatin1Char('+')) || part.startsWith(QLatin1Char('-'))) return std::nullopt;
    parts.push_back(v);
  }
  if (parts.empty() || parts.size() > 4) return std::nullopt;
  return parts;
}

bool isAllowedUpdateUrl(const QString &raw, bool allowLoopback, QString *errorOut) {
  const QUrl url(raw, QUrl::StrictMode);
  if (!url.isValid()) return setError(errorOut, url.errorString());
  if (!url.userName().isEmpty() || !url.password().isEmpty()) {
    return setError(errorOut, QStringLiteral("Update URL must not contain credentials"));
  }
  const QString host = url.host().toLower();
  if (url.scheme() == QLatin1String("https")) {
    for (const char *allowed : kAllowedHosts) {
      if (host == QLatin1String(allowed)) return true;
    }
  }
  if ((allowLoopback || qEnvironmentVariableIsSet("LIBFURRY_UPDATE_LOOPBACK")) &&
      url.scheme() == QLatin1String("http") && host == QLatin1String("127.0.0.1")) {
    return true;
  }
  return setError(errorOut, QStringLiteral("Update URL host is not allowed: %1").arg(raw));
}

class Gunzip {
public:
  bool open(const QString &path, QString *errorOut) {
    file_.setFileName(path);
    if (!file_.open(QIODevice::ReadOnly)) return setError(errorOut, file_.errorString());
    stream_ = {};
    if (inflateInit2(&stream_, 15 + 32) != Z_OK) {
      return setError(errorOut, QStringLiteral("Cannot initialize gzip decoder"));
    }
    initialized_ = true;
    return true;
  }

  ~Gunzip() {
    if (initialized_) inflateEnd(&stream_);
  }

  // Returns 1 on full read, 0 on clean EOF at offset 0, -1 on error.
  int read(char *out, size_t size, QString *errorOut) {
    size_t done = 0;
    while (done < size) {
      if (size_t(buffered_.size()) > position_) {
        const size_t n = std::min(size - done, size_t(buffered_.size()) - position_);
        std::memcpy(out + done, buffered_.constData() + position_, n);
        position_ += n;
        done += n;
        continue;
      }
      if (finished_) {
        if (done == 0) return 0;
        setError(errorOut, QStringLiteral("Unexpected end of update archive"));
        return -1;
      }
      if (!fill(errorOut)) return -1;
    }
    return 1;
  }

  bool skip(quint64 size, QString *errorOut) {
    char sink[65536];
    while (size > 0) {
      const size_t n = size_t(std::min<quint64>(size, sizeof(sink)));
      if (read(sink, n, errorOut) != 1) {
        if (errorOut && errorOut->isEmpty()) *errorOut = QStringLiteral("Unexpected end of update archive");
        return false;
      }
      size -= n;
    }
    return true;
  }

private:
  bool fill(QString *errorOut) {
    buffered_.resize(1 << 20);
    position_ = 0;
    stream_.next_out = reinterpret_cast<Bytef *>(buffered_.data());
    stream_.avail_out = uInt(buffered_.size());
    while (stream_.avail_out == uInt(buffered_.size()) && !finished_) {
      if (stream_.avail_in == 0) {
        input_ = file_.read(1 << 20);
        if (input_.isEmpty()) {
          if (file_.error() != QFileDevice::NoError) return setError(errorOut, file_.errorString());
          return setError(errorOut, QStringLiteral("Unexpected end of update archive"));
        }
        stream_.next_in = reinterpret_cast<Bytef *>(input_.data());
        stream_.avail_in = uInt(input_.size());
      }
      const int rc = inflate(&stream_, Z_NO_FLUSH);
      if (rc == Z_STREAM_END) {
        if (stream_.avail_in == 0 && file_.atEnd()) finished_ = true;
        else inflateReset(&stream_);
      } else if (rc != Z_OK && rc != Z_BUF_ERROR) {
        return setError(errorOut, QStringLiteral("Corrupt update archive: %1")
                                      .arg(QString::fromLatin1(stream_.msg ? stream_.msg : "inflate error")));
      }
    }
    buffered_.resize(qsizetype(buffered_.size() - qsizetype(stream_.avail_out)));
    return true;
  }

  QFile file_;
  z_stream stream_{};
  bool initialized_ = false;
  QByteArray input_;
  QByteArray buffered_;
  size_t position_ = 0;
  bool finished_ = false;
};

quint64 parseOctal(const char *field, size_t size) {
  if (uchar(field[0]) & 0x80) {
    quint64 value = uchar(field[0]) & 0x7f;
    for (size_t i = 1; i < size; ++i) value = (value << 8) | uchar(field[i]);
    return value;
  }
  quint64 value = 0;
  for (size_t i = 0; i < size && field[i]; ++i) {
    if (field[i] == ' ') continue;
    if (field[i] < '0' || field[i] > '7') break;
    value = value * 8 + quint64(field[i] - '0');
  }
  return value;
}

QString cstringField(const char *field, size_t size) {
  size_t len = 0;
  while (len < size && field[len] != '\0') ++len;
  return QString::fromUtf8(field, qsizetype(len));
}

QStringList safeTarComponents(const QString &p) {
  if (p.startsWith(QLatin1Char('/')) || p.startsWith(QLatin1Char('\\')) || (p.size() > 1 && p[1] == QLatin1Char(':'))) {
    return {};
  }
  QStringList parts;
  for (const QString &part : p.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
    if (part == QLatin1String(".")) continue;
    if (part == QLatin1String("..") || part.contains(QLatin1Char('\\'))) return {};
    parts << part;
  }
  return parts;
}

}  // namespace

QString defaultPublicKey() { return QString::fromLatin1(kPublicKey); }
QString currentVersion() { return QStringLiteral(LIBFURRY_VERSION); }

bool verifySignature(const QString &publicKey, const QByteArray &data, const QString &signature, QString *errorOut) {
  const auto key = parsePublicKey(publicKey, errorOut);
  if (!key) return false;
  const QStringList lines = signature.split(QLatin1Char('\n'));
  if (lines.size() < 4 || !lines[0].startsWith(QLatin1String("untrusted comment: ")) ||
      !lines[2].startsWith(QLatin1String("trusted comment: "))) {
    return setError(errorOut, QStringLiteral("Invalid minisign signature format"));
  }
  auto stripCr = [](QString text) {
    if (text.endsWith(QLatin1Char('\r'))) text.chop(1);
    return text;
  };
  const auto sigRes = QByteArray::fromBase64Encoding(stripCr(lines[1]).trimmed().toLatin1(),
                                                     QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
  const auto globRes = QByteArray::fromBase64Encoding(stripCr(lines[3]).trimmed().toLatin1(),
                                                      QByteArray::Base64Encoding | QByteArray::AbortOnBase64DecodingErrors);
  if (sigRes.decodingStatus != QByteArray::Base64DecodingStatus::Ok || sigRes.decoded.size() != 74 ||
      globRes.decodingStatus != QByteArray::Base64DecodingStatus::Ok || globRes.decoded.size() != 64) {
    return setError(errorOut, QStringLiteral("Invalid minisign base64 payload"));
  }
  const QByteArray alg = sigRes.decoded.left(2);
  const QByteArray keyId = sigRes.decoded.mid(2, 8);
  const QByteArray sig = sigRes.decoded.mid(10, 64);
  if (alg != "ED") return setError(errorOut, QStringLiteral("Legacy minisign signatures are not accepted"));
  if (keyId != key->keyId) return setError(errorOut, QStringLiteral("Signing key identifier mismatch"));

  uint8_t digest[64];
  crypto_blake2b(digest, sizeof(digest), reinterpret_cast<const uint8_t *>(data.constData()), size_t(data.size()));
  if (crypto_ed25519_check(reinterpret_cast<const uint8_t *>(sig.constData()),
                           reinterpret_cast<const uint8_t *>(key->key.constData()), digest, sizeof(digest)) != 0) {
    return setError(errorOut, QStringLiteral("Update signature verification failed"));
  }
  const QByteArray trusted = stripCr(lines[2]).mid(17).toUtf8();
  const QByteArray global = sig + trusted;
  if (crypto_ed25519_check(reinterpret_cast<const uint8_t *>(globRes.decoded.constData()),
                           reinterpret_cast<const uint8_t *>(key->key.constData()),
                           reinterpret_cast<const uint8_t *>(global.constData()), size_t(global.size())) != 0) {
    return setError(errorOut, QStringLiteral("Update trusted-comment signature verification failed"));
  }
  return true;
}

bool isNewerVersion(const QString &candidate, const QString &current, QString *errorOut) {
  auto a = parseVersionParts(candidate);
  if (!a) return setError(errorOut, QStringLiteral("Invalid candidate version"));
  auto b = parseVersionParts(current);
  if (!b) return setError(errorOut, QStringLiteral("Invalid current version"));
  a->resize(4, 0);
  b->resize(4, 0);
  return *a > *b;
}

CheckResult checkManifest(const QByteArray &manifest, const QByteArray &signature, const QString &currentVer,
                          const QString &platformKey, const QString &publicKeyOverride, bool allowLoopback) {
  CheckResult res;
  const QString pubKey = publicKeyOverride.isEmpty() ? defaultPublicKey() : publicKeyOverride;
  if (!verifySignature(pubKey, manifest, QString::fromUtf8(signature), &res.error)) return res;

  QJsonParseError perr{};
  const QJsonDocument doc = QJsonDocument::fromJson(manifest, &perr);
  if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
    res.error = perr.error != QJsonParseError::NoError ? perr.errorString() : QStringLiteral("Manifest must be an object");
    return res;
  }
  const QJsonObject obj = doc.object();
  const QJsonValue verVal = obj.value(QLatin1String("version"));
  if (!verVal.isString() || verVal.toString().trimmed().isEmpty()) {
    res.error = QStringLiteral("Manifest missing version");
    return res;
  }
  res.version = verVal.toString().trimmed();
  res.notes = obj.value(QLatin1String("notes")).isString() ? obj.value(QLatin1String("notes")).toString() : QString();
  const QJsonValue platsVal = obj.value(QLatin1String("platforms"));
  if (!platsVal.isObject()) {
    res.error = QStringLiteral("Manifest missing platforms");
    return res;
  }

  QString verErr;
  const bool newer = isNewerVersion(res.version, currentVer, &verErr);
  if (!verErr.isEmpty()) {
    res.error = verErr;
    return res;
  }
  if (!newer) {
    res.ok = true;
    res.available = false;
    return res;
  }

  const QJsonValue entryVal = platsVal.toObject().value(platformKey);
  if (!entryVal.isObject()) {
    res.ok = true;
    res.available = false;
    return res;
  }
  const QJsonObject entry = entryVal.toObject();
  const QString url = entry.value(QLatin1String("url")).toString().trimmed();
  const QString sha = entry.value(QLatin1String("sha256")).toString().trimmed();
  const QString kind = entry.value(QLatin1String("kind")).toString().trimmed();
  const double sizeD = entry.value(QLatin1String("size")).toDouble(-1.0);
  if (url.isEmpty() || !isAllowedUpdateUrl(url, allowLoopback, &res.error)) return res;
  static const QRegularExpression hex64(QStringLiteral("^[0-9a-fA-F]{64}$"));
  if (!hex64.match(sha).hasMatch()) {
    res.error = QStringLiteral("Invalid payload sha256 in manifest");
    return res;
  }
  if (sizeD <= 0.0 || sizeD > double(kMaxPayloadBytes) || sizeD != std::floor(sizeD)) {
    res.error = QStringLiteral("Invalid payload size in manifest");
    return res;
  }
  if (kind != QLatin1String("tar.gz") && kind != QLatin1String("appimage")) {
    res.error = QStringLiteral("Unsupported update payload kind: %1").arg(kind);
    return res;
  }

  res.ok = true;
  res.available = true;
  res.url = url;
  res.sha256 = sha.toLower();
  res.size = qint64(sizeD);
  res.kind = kind;
  return res;
}

bool unpackTarGz(const QString &archivePath, const QString &destinationDir, QString *errorOut) {
  Gunzip in;
  if (!in.open(archivePath, errorOut)) return false;

  quint64 written = 0;
  QString longName;
  QString longLink;
  QHash<QString, QString> pax;
  std::vector<std::pair<QString, quint32>> directoryModes;

  for (;;) {
    char header[512];
    const int rr = in.read(header, sizeof(header), errorOut);
    if (rr < 0) return false;
    if (rr == 0) break;
    if (std::all_of(header, header + 512, [](char c) { return c == 0; })) break;

    const char type = header[156];
    const quint64 size = parseOctal(header + 124, 12);
    const quint64 padded = ((size + 511) / 512) * 512;

    if (type == 'x' || type == 'g' || type == 'L' || type == 'K') {
      if (size > (1u << 20)) return setError(errorOut, QStringLiteral("Update archive header too large"));
      QByteArray data(qsizetype(padded), Qt::Uninitialized);
      if (in.read(data.data(), size_t(padded), errorOut) != 1) {
        if (errorOut && errorOut->isEmpty()) *errorOut = QStringLiteral("Unexpected end of update archive");
        return false;
      }
      data.truncate(qsizetype(size));
      if (type == 'L') {
        const qsizetype z = data.indexOf('\0');
        longName = QString::fromUtf8(z < 0 ? data : data.left(z));
      } else if (type == 'K') {
        const qsizetype z = data.indexOf('\0');
        longLink = QString::fromUtf8(z < 0 ? data : data.left(z));
      } else if (type == 'x') {
        qsizetype at = 0;
        while (at < data.size()) {
          const qsizetype space = data.indexOf(' ', at);
          if (space < 0) break;
          const qsizetype len = data.mid(at, space - at).toLongLong();
          if (len <= 0 || at + len > data.size()) break;
          const QByteArray rec = data.mid(space + 1, len - (space - at) - 2);
          const qsizetype eq = rec.indexOf('=');
          if (eq > 0) pax.insert(QString::fromUtf8(rec.left(eq)), QString::fromUtf8(rec.mid(eq + 1)));
          at += len;
        }
      }
      continue;
    }

    QString name = cstringField(header, 100);
    if (std::memcmp(header + 257, "ustar", 5) == 0) {
      const QString prefix = cstringField(header + 345, 155);
      if (!prefix.isEmpty()) name = prefix + QLatin1Char('/') + name;
    }
    if (!longName.isEmpty()) name = longName;
    if (pax.contains(QStringLiteral("path"))) name = pax.value(QStringLiteral("path"));

    QString link = cstringField(header + 157, 100);
    if (!longLink.isEmpty()) link = longLink;
    if (pax.contains(QStringLiteral("linkpath"))) link = pax.value(QStringLiteral("linkpath"));

    quint64 entrySize = size;
    if (pax.contains(QStringLiteral("size"))) entrySize = pax.value(QStringLiteral("size")).toULongLong();
    const quint64 entryPadded = ((entrySize + 511) / 512) * 512;

    longName.clear();
    longLink.clear();
    pax.clear();

    const QStringList parts = safeTarComponents(name);
    if (parts.isEmpty() && name != QLatin1String(".") && name != QLatin1String("./")) {
      return setError(errorOut, QStringLiteral("Unsafe path in update archive: %1").arg(name));
    }
    const quint32 mode = quint32(parseOctal(header + 100, 8));
    const QString target = parts.isEmpty() ? destinationDir : QDir(destinationDir).filePath(parts.join(QLatin1Char('/')));

    if (type == '2') {
      if (link.startsWith(QLatin1Char('/')) || link.startsWith(QLatin1Char('\\'))) {
        return setError(errorOut, QStringLiteral("Unsafe symlink in update archive: %1").arg(name));
      }
      qint64 depth = qint64(parts.size()) - 1;
      for (const QString &part : link.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (part == QLatin1String(".")) continue;
        if (part == QLatin1String("..")) --depth;
        else ++depth;
        if (depth < 0) return setError(errorOut, QStringLiteral("Symlink escapes staging dir: %1").arg(name));
      }
      if (!in.skip(entryPadded, errorOut)) return false;
      if (!parts.isEmpty()) {
        QDir().mkpath(QFileInfo(target).path());
        removePathQuiet(target);
#ifndef Q_OS_WIN
        if (::symlink(link.toUtf8().constData(), QFile::encodeName(target).constData()) != 0) {
          return setError(errorOut, QStringLiteral("Cannot create symlink %1").arg(name));
        }
#else
        return setError(errorOut, QStringLiteral("Symlink entries are unsupported on Windows: %1").arg(name));
#endif
      }
      continue;
    }

    if (type != '0' && type != '\0' && type != '5' && type != '7') {
      return setError(errorOut, QStringLiteral("Unsupported tar entry type in update: %1").arg(name));
    }

    written += entrySize;
    if (written > kMaxUnpackedBytes) {
      return setError(errorOut, QStringLiteral("Update archive exceeds unpacked size limit"));
    }

    if (type == '5') {
      QDir().mkpath(target);
      if (!in.skip(entryPadded, errorOut)) return false;
      directoryModes.emplace_back(target, mode);
      continue;
    }

    QDir().mkpath(QFileInfo(target).path());
    if (pathIsSymlink(target)) {
      return setError(errorOut, QStringLiteral("Refusing to write through symlink: %1").arg(name));
    }
    QFile out(target);
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      return setError(errorOut, QStringLiteral("%1: %2").arg(target, out.errorString()));
    }
    quint64 remaining = entrySize;
    char chunk[65536];
    while (remaining > 0) {
      const size_t n = size_t(std::min<quint64>(remaining, sizeof(chunk)));
      if (in.read(chunk, n, errorOut) != 1) {
        out.close();
        if (errorOut && errorOut->isEmpty()) *errorOut = QStringLiteral("Unexpected end of update archive");
        return false;
      }
      if (out.write(chunk, qint64(n)) != qint64(n)) {
        out.close();
        return setError(errorOut, out.errorString());
      }
      remaining -= n;
    }
    out.close();
    if (!in.skip(entryPadded - entrySize, errorOut)) return false;
#ifndef Q_OS_WIN
    ::chmod(QFile::encodeName(target).constData(), mode & 07777);
#endif
  }

#ifndef Q_OS_WIN
  for (auto it = directoryModes.rbegin(); it != directoryModes.rend(); ++it) {
    ::chmod(QFile::encodeName(it->first).constData(), it->second & 07777);
  }
#endif
  return true;
}

StageResult stageUpdate(const StagePlan &plan) {
  StageResult res;
  if (plan.payloadPath.isEmpty() || plan.install.isEmpty() || plan.version.isEmpty() || plan.size <= 0) {
    res.error = QStringLiteral("Incomplete update stage plan");
    return res;
  }

  QFile payloadFile(plan.payloadPath);
  if (!payloadFile.open(QIODevice::ReadOnly)) {
    res.error = payloadFile.errorString();
    return res;
  }
  const qint64 actualSize = payloadFile.size();
  if (actualSize != plan.size) {
    res.error = QStringLiteral("Update size mismatch: got %1, expected %2").arg(actualSize).arg(plan.size);
    return res;
  }
  QCryptographicHash hasher(QCryptographicHash::Sha256);
  if (!hasher.addData(&payloadFile)) {
    res.error = payloadFile.errorString();
    return res;
  }
  payloadFile.close();
  const QString actualHex = QString::fromLatin1(hasher.result().toHex());
  if (actualHex.compare(plan.sha256, Qt::CaseInsensitive) != 0) {
    res.error = QStringLiteral("Update SHA-256 verification failed");
    return res;
  }

  const QString staged = siblingPath(plan.install, QStringLiteral("update-new"));
  const QString backup = siblingPath(plan.install, QStringLiteral("update-old"));
  if (staged.isEmpty() || backup.isEmpty()) {
    res.error = QStringLiteral("Install path has no name");
    return res;
  }
  removePathQuiet(staged);

  if (plan.kind == QLatin1String("tar.gz")) {
    if (!QDir().mkpath(staged)) {
      res.error = QStringLiteral("Cannot create staging directory: %1").arg(staged);
      return res;
    }
    if (!unpackTarGz(plan.payloadPath, staged, &res.error)) {
      removePathQuiet(staged);
      return res;
    }
  } else if (plan.kind == QLatin1String("appimage")) {
    if (!QFile::copy(plan.payloadPath, staged)) {
      removePathQuiet(staged);
      res.error = QStringLiteral("Cannot stage AppImage to %1").arg(staged);
      return res;
    }
#ifndef Q_OS_WIN
    ::chmod(QFile::encodeName(staged).constData(), 0755);
#endif
  } else {
    res.error = QStringLiteral("Unknown update payload kind: %1").arg(plan.kind);
    return res;
  }

  const QString probePath = plan.probe.isEmpty() ? staged : QDir(staged).filePath(plan.probe);
  if (!QFileInfo(probePath).isFile()) {
    removePathQuiet(staged);
    res.error = QStringLiteral("Staged update is missing %1").arg(plan.probe);
    return res;
  }

  if (plan.kind == QLatin1String("tar.gz")) {
    QProcess probe;
    probe.start(probePath, {QStringLiteral("--version")});
    if (!probe.waitForFinished(20000) || probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0) {
      removePathQuiet(staged);
      res.error = QStringLiteral("Staged update probe failed to execute");
      return res;
    }
    const QString reported = QString::fromUtf8(probe.readAllStandardOutput()).trimmed();
    if (reported != plan.version) {
      removePathQuiet(staged);
      res.error = QStringLiteral("Staged update reports version '%1', expected '%2'").arg(reported, plan.version);
      return res;
    }
  }

  res.ok = true;
  res.stagedPath = staged;
  res.backupPath = backup;
  return res;
}

bool launchUpdateHelper(const HelperPlan &plan, QString *errorOut) {
  if (plan.install.isEmpty() || plan.staged.isEmpty() || plan.backup.isEmpty() || plan.launch.isEmpty() ||
      plan.healthFile.isEmpty() || plan.resultFile.isEmpty() || plan.waitPid <= 0) {
    return setError(errorOut, QStringLiteral("Incomplete update helper plan"));
  }
  const QString dir = QFileInfo(plan.resultFile).absolutePath();
  if (dir.isEmpty() || !QDir().mkpath(dir)) {
    return setError(errorOut, QStringLiteral("Cannot create update helper directory"));
  }

  QJsonArray launchArr;
  for (const QString &arg : plan.launch) launchArr.append(arg);
  QJsonObject obj;
  obj.insert(QStringLiteral("waitPid"), double(plan.waitPid));
  obj.insert(QStringLiteral("install"), plan.install);
  obj.insert(QStringLiteral("staged"), plan.staged);
  obj.insert(QStringLiteral("backup"), plan.backup);
  obj.insert(QStringLiteral("launch"), launchArr);
  obj.insert(QStringLiteral("healthFile"), plan.healthFile);
  obj.insert(QStringLiteral("resultFile"), plan.resultFile);
  obj.insert(QStringLiteral("healthTimeoutSecs"), std::clamp(plan.healthTimeoutSecs, 1, 300));

  const QString planPath = QDir(dir).filePath(QStringLiteral("update-plan.json"));
  if (!writeAtomicFile(planPath, QJsonDocument(obj).toJson(QJsonDocument::Compact), false, nullptr, errorOut)) {
    return false;
  }

#ifdef Q_OS_WIN
  const QString defaultSrc = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("libfurry-update-helper.exe"));
  const QString helperCopy = QDir(dir).filePath(QStringLiteral("libfurry-update-helper.exe"));
#else
  const QString defaultSrc = QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("libfurry-update-helper"));
  const QString helperCopy = QDir(dir).filePath(QStringLiteral("libfurry-update-helper"));
#endif
  const QString src = plan.helperSourcePath.isEmpty() ? defaultSrc : plan.helperSourcePath;
  if (!QFileInfo(src).isFile()) {
    return setError(errorOut, QStringLiteral("Update helper executable not found: %1").arg(src));
  }

  removePathQuiet(helperCopy);
  if (!QFile::copy(src, helperCopy)) {
    return setError(errorOut, QStringLiteral("Could not copy update helper to %1").arg(helperCopy));
  }
#ifndef Q_OS_WIN
  ::chmod(QFile::encodeName(helperCopy).constData(), 0755);
#endif

  QProcess process;
  process.setProgram(helperCopy);
  process.setArguments({QStringLiteral("--apply-update"), planPath});
  process.setStandardInputFile(QProcess::nullDevice());
  process.setStandardOutputFile(QProcess::nullDevice());
  process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
  process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments *args) {
    args->flags |= 0x08000000 | 0x00000008;  // CREATE_NO_WINDOW | DETACHED_PROCESS
  });
#else
  process.setChildProcessModifier([] { ::setpgid(0, 0); });
#endif
  qint64 pid = 0;
  if (!process.startDetached(&pid)) {
    return setError(errorOut, process.errorString().isEmpty() ? QStringLiteral("Failed to launch update helper")
                                                              : process.errorString());
  }
  return true;
}

bool cleanupOldUpdate(const QString &installPath, QString *errorOut) {
  if (installPath.isEmpty()) return true;
  const QString backup = siblingPath(installPath, QStringLiteral("update-old"));
  if (backup.isEmpty()) return true;

  if (!pathExists(installPath) && pathExists(backup)) {
    const auto started = std::chrono::steady_clock::now();
    for (;;) {
      std::error_code ec;
      fs::rename(toFsPath(backup), toFsPath(installPath), ec);
      if (!ec) break;
      if (std::chrono::steady_clock::now() - started > std::chrono::seconds(15)) {
        return setError(errorOut, QStringLiteral("Could not restore backup %1 -> %2: %3")
                                      .arg(backup, installPath, QString::fromLocal8Bit(ec.message().c_str())));
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
  }
  for (const char *suffix : {"update-new", "update-old", "update-failed"}) {
    removePathQuiet(siblingPath(installPath, QString::fromLatin1(suffix)));
  }
  return true;
}

}  // namespace libfurry::update
