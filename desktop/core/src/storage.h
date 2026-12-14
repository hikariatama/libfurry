#pragma once

#include "types.h"
#include <QByteArray>
#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

namespace libfurry {

inline constexpr qint64 kSettingsMaxBytes = 64LL * 1024 * 1024;
inline constexpr qint64 kSessionMaxBytes = 128LL * 1024 * 1024;
inline constexpr qint64 kDownloadsMaxBytes = 128LL * 1024 * 1024;

// Atomic file write with optional pre-commit guard (checked immediately before rename) and fsync.
// Mode 0600 when privateMode == true.
bool writeAtomicFile(const QString &filePath, const QByteArray &data, bool privateMode,
                     const std::function<bool()> &canCommit = nullptr, QString *errorOut = nullptr);

// Cleans orphaned *.tmp files in profileDir (fixes bug #19).
void cleanupOrphanProfileTemps(const QString &profileDir);

template <typename T>
struct RecoveryResult {
  T value;
  QString issue;
  bool writable = true;
};

// Settings validation & JSON conversion (preserves exact settings.json schema!)
std::optional<Settings> parseAndValidateSettings(const QJsonValue &root, QString *errorOut = nullptr);
QJsonObject settingsToJson(const Settings &s);

// SearchSession validation & JSON conversion (preserves exact session.json schema!)
std::optional<SearchSession> parseAndValidateSession(const QJsonValue &root, QString *errorOut = nullptr);
QJsonObject sessionToJson(const SearchSession &s);

// Downloads validation & JSON conversion (preserves exact downloads.json schema + legacy Russian translation)
std::optional<QVector<DownloadJob>> parseAndValidateDownloads(const QJsonValue &root, QString *errorOut = nullptr);
QJsonArray downloadsToJson(const QVector<DownloadJob> &jobs);

// Generic corrupt-file-preserving JSON loader:
// On read/parse/validation failure, renames original to <file>.damaged-<ms>-<uuid>.
// If rename succeeds -> returns fallback, writable=true, issue populated.
// If rename fails -> leaves original intact, returns fallback, writable=false, issue populated.
RecoveryResult<Settings> loadSettings(const QString &profileDir);
bool saveSettings(const QString &profileDir, const Settings &settings, bool writable, QString *errorOut = nullptr,
                  const std::function<bool()> &canCommit = nullptr);

// Native-only preferences in `preferences.json`: kept apart from settings.json because the Electron
// build rejects unknown settings keys, so the profile stays usable by both apps.
struct UiPreferences {
  bool blacklistPaused = false;
  bool autoUpdate = true;
};
inline constexpr qint64 kPreferencesMaxBytes = 64LL * 1024;
std::optional<UiPreferences> parseUiPreferences(const QJsonValue &root, QString *errorOut = nullptr);
QJsonObject uiPreferencesToJson(const UiPreferences &prefs);
RecoveryResult<UiPreferences> loadUiPreferences(const QString &profileDir);
bool saveUiPreferences(const QString &profileDir, const UiPreferences &prefs, bool writable,
                       QString *errorOut = nullptr, const std::function<bool()> &canCommit = nullptr);

RecoveryResult<std::optional<SearchSession>> loadSearchSession(const QString &profileDir);
bool saveSearchSession(const QString &profileDir, const SearchSession &session, bool writable,
                       QString *errorOut = nullptr, const std::function<bool()> &canCommit = nullptr);

RecoveryResult<QVector<DownloadJob>> loadDownloads(const QString &profileDir);
bool saveDownloads(const QString &profileDir, const QVector<DownloadJob> &jobs, bool writable,
                   QString *errorOut = nullptr, const std::function<bool()> &canCommit = nullptr);

// Credential storage:
// - macOS: Keychain Services (Security.framework) + one-time read-only migration from legacy Electron safeStorage `credentials.bin` (`v10` AES-128-CBC).
// - Linux/Windows/Tests: isolated profile file (`credentials.json` or test backend, 0600 permissions; never touches host Keychain in tests).
class CredentialStore {
public:
  enum class Backend { PlatformDefault, FileOnly };

  explicit CredentialStore(QString profileDir, Backend backend = Backend::PlatformDefault);

  std::optional<Credentials> load(QString *errorOut = nullptr) const;
  bool save(const Credentials &creds, const std::function<bool()> &canCommit = nullptr, QString *errorOut = nullptr) const;
  bool clear(const std::function<bool()> &canCommit = nullptr, QString *errorOut = nullptr) const;

  static QString defaultProfileDir();

private:
  QString profileDir_;
  Backend backend_;
};

#ifdef Q_OS_MACOS
namespace mac_secret {
std::optional<Credentials> loadKeychain(const QString &profileDir, QString *errorOut);
bool saveKeychain(const QString &profileDir, const Credentials &creds, QString *errorOut);
bool clearKeychain(const QString &profileDir, QString *errorOut);
// Attempts read-only migration from legacy Electron safeStorage `credentials.bin`.
std::optional<Credentials> migrateElectronCredentials(const QString &profileDir);
}  // namespace mac_secret
#endif

}  // namespace libfurry
