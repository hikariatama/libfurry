#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <cstdint>
#include <optional>

namespace libfurry {

inline constexpr int kSearchPageSize = 160;
inline constexpr int kMaxSearchPages = 750;
inline constexpr int kRateIntervalMs = 1100;
inline constexpr int kRequestTimeoutMs = 15000;
inline constexpr int kMaxPendingRequests = 2048;
inline constexpr int kMaxRedirects = 5;
inline constexpr qint64 kApiBodyBytes = 64LL * 1024 * 1024;
inline constexpr qint64 kErrorBodyBytes = 1LL * 1024 * 1024;
inline constexpr qint64 kMediaBytes = 16LL * 1024 * 1024 * 1024;
inline constexpr int kMaxDownloads = 10000;
inline constexpr int kDownloadConcurrency = 2;
inline constexpr int kMaxFinishedDownloads = 100;
inline constexpr int kDefaultColumns = 8;
inline constexpr int kMinColumns = 2;
inline constexpr int kMaxColumns = 16;

struct Post {
  qint64 id = 0;
  int width = 0;
  int height = 0;
  QString fileExt;
  QString fileUrl;
  QString previewUrl;
  QString previewWebp;
  QString sampleUrl;
  QString tags;
  QString pools;
  QString rating;
  int score = 0;
  int favCount = 0;
  bool isFavorited = false;
  int vote = 0;
  qint64 size = 0;
  qint64 uploaderId = 0;
  QString flags;
  QString uploader;

  bool hasPreview() const { return !previewWebp.isEmpty() || !previewUrl.isEmpty() || !sampleUrl.isEmpty(); }
  bool isVideo() const {
    const QString e = fileExt.toLower();
    return e == QLatin1String("webm") || e == QLatin1String("mp4") || e == QLatin1String("mkv") || e == QLatin1String("mov");
  }
  bool isAnimation() const {
    const QString e = fileExt.toLower();
    return e == QLatin1String("gif") || e == QLatin1String("apng");
  }
  bool isMotion() const { return isVideo() || isAnimation(); }
  double ratio() const {
    if (width <= 0 || height <= 0) return 1.0;
    const double r = double(width) / double(height);
    return (r > 0.0 && r < 1000.0) ? r : 1.0;
  }

  static Post fromJson(const QJsonObject &obj);
  QJsonObject toJson() const;
  void appendJson(QByteArray &out) const;
};

QByteArray serializePostsJson(const QVector<Post> &posts);

struct PostDetail {
  qint64 id = 0;
  QString fileUrl;
  QString fileExt;
  qint64 fileSize = 0;
  QString fileMd5;
  QString sampleUrl;
  QString previewUrl;
  QMap<QString, QStringList> tags;
  QVector<qint64> pools;
  QString uploader;
  QString createdAt;
  int favCount = 0;
  int commentCount = 0;
  int score = 0;
  double duration = -1.0;
  QStringList sources;

  static PostDetail fromJson(const QJsonObject &obj);
  QJsonObject toJson() const;
};

struct TagSuggestion {
  qint64 id = 0;
  QString name;
  qint64 postCount = 0;
  int category = 0;

  static TagSuggestion fromJson(const QJsonObject &obj);
};

struct Profile {
  qint64 id = 0;
  QString name;
  QString blacklistedTags;

  bool isValid() const { return id > 0 && !name.isEmpty(); }
  static Profile fromJson(const QJsonObject &obj);
};

struct Credentials {
  QString username;
  QString apiKey;

  bool isValid() const { return !username.isEmpty() && !apiKey.isEmpty(); }
};

struct WatchedTag {
  QString name;
  QVector<qint64> unseen;
  QVector<qint64> seen;
  qint64 checkpoint = 0;
};

struct BlacklistRule {
  QString text;
  bool enabled = true;
};

enum class GridStyle { Square, Apple, Masonry };
enum class ThemeMode { System, Dark, Light };
enum class RatingFilter { All, Safe, Questionable, Explicit };

QString gridStyleToString(GridStyle style);
std::optional<GridStyle> gridStyleFromString(const QString &s);
QString themeModeToString(ThemeMode mode);
std::optional<ThemeMode> themeModeFromString(const QString &s);
QString ratingFilterToString(RatingFilter r);
std::optional<RatingFilter> ratingFilterFromString(const QString &s);

struct Settings {
  int columns = kDefaultColumns;
  GridStyle gridStyle = GridStyle::Apple;
  ThemeMode theme = ThemeMode::System;
  RatingFilter rating = RatingFilter::All;
  QStringList history;
  QVector<WatchedTag> watched;
  QStringList disabledBlacklist;
  QString downloadFolder;  // empty == null
};

enum class DownloadStatus { Waiting, Running, Complete, Failed, Cancelled };
QString downloadStatusToString(DownloadStatus s);
std::optional<DownloadStatus> downloadStatusFromString(const QString &s);

struct DownloadJob {
  QString id;
  qint64 postId = 0;
  QString folder;
  bool combined = false;
  qint64 accountRevision = -1;
  DownloadStatus status = DownloadStatus::Waiting;
  double fraction = 0.0;
  qint64 receivedBytes = 0;
  qint64 totalBytes = 0;
  QStringList result;

  bool isActive() const { return status == DownloadStatus::Waiting || status == DownloadStatus::Running; }
};

struct SearchPage {
  QVector<Post> posts;
  bool fromCache = false;
  QString snapshotKey;
};

struct SlotMeta {
  qint64 id = 0;
  double ratio = 1.0;
  bool reacted = false;
};

struct Slot {
  qint64 id = 0;
  double ratio = 1.0;
  bool reacted = false;
  std::optional<Post> post;
  int pageIndex = 0;
  bool unavailable = false;
  bool failed = false;
  QStringList bypassedBlacklistRules;
};

struct SessionPage {
  QString cursor;
  QString snapshotKey;
  QVector<SlotMeta> items;
};

struct ScrollAnchor {
  qint64 id = 0;
  double offset = 0.0;
  bool valid = false;
};

struct SearchCounts {
  int raw = 0;
  int available = 0;
  int blacklisted = 0;
  int reacted = 0;
};

struct ReactionOverride {
  qint64 id = 0;
  std::optional<int> vote;
  std::optional<bool> isFavorited;
};

struct SearchSession {
  int version = 1;
  QString query;
  QString draft;
  RatingFilter rating = RatingFilter::All;
  std::optional<qint64> accountId;
  QVector<SessionPage> pages;
  QString nextCursor;
  bool hasNextCursor = false;
  ScrollAnchor anchor;
  SearchCounts counts;
  QVector<ReactionOverride> reactions;
};

}  // namespace libfurry
