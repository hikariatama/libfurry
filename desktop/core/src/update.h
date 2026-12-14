#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace libfurry::update {

// Production minisign Ed25519 public key (matches trust-public-key.txt and LIBFURRY_UPDATER_PRIVATE_KEY).
QString defaultPublicKey();
QString currentVersion();

bool verifySignature(const QString &publicKey, const QByteArray &data, const QString &signature,
                     QString *errorOut = nullptr);
bool isNewerVersion(const QString &candidate, const QString &current, QString *errorOut = nullptr);

struct CheckResult {
  bool ok = false;
  bool available = false;
  QString version;
  QString notes;
  QString url;
  QString sha256;
  qint64 size = 0;
  QString kind;  // "tar.gz" or "appimage"
  QString error;
};

CheckResult checkManifest(const QByteArray &manifest, const QByteArray &signature, const QString &currentVer,
                          const QString &platformKey, const QString &publicKeyOverride = {},
                          bool allowLoopback = false);

bool unpackTarGz(const QString &archivePath, const QString &destinationDir, QString *errorOut = nullptr);

struct StagePlan {
  QString payloadPath;
  QString sha256;
  qint64 size = 0;
  QString kind;      // "tar.gz" or "appimage"
  QString install;   // directory (app bundle / install dir) or file (AppImage)
  QString probe;     // relative path inside staged dir to verify with --version (empty for appimage)
  QString version;
};

struct StageResult {
  bool ok = false;
  QString stagedPath;
  QString backupPath;
  QString error;
};

StageResult stageUpdate(const StagePlan &plan);

struct HelperPlan {
  qint64 waitPid = 0;
  QString install;
  QString staged;
  QString backup;
  QStringList launch;
  QString healthFile;
  QString resultFile;
  int healthTimeoutSecs = 90;
  QString helperSourcePath;  // optional override for tests; defaults to sibling libfurry-update-helper(.exe)
};

bool launchUpdateHelper(const HelperPlan &plan, QString *errorOut = nullptr);
bool cleanupOldUpdate(const QString &installPath, QString *errorOut = nullptr);

}  // namespace libfurry::update
