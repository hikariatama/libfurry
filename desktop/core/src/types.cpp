#include "types.h"

#include <QJsonValue>
#include <cstdio>

namespace libfurry {

static void appendJsonEscapedString(QByteArray &out, const QString &s) {
  out.append('"');
  const QByteArray utf8 = s.toUtf8();
  const char *p = utf8.constData();
  const qsizetype n = utf8.size();
  qsizetype seg = 0;
  for (qsizetype i = 0; i < n; ++i) {
    const unsigned char c = static_cast<unsigned char>(p[i]);
    if (c == '"' || c == '\\' || c < 0x20) {
      if (i > seg) out.append(p + seg, i - seg);
      switch (c) {
        case '"': out.append("\\\""); break;
        case '\\': out.append("\\\\"); break;
        case '\b': out.append("\\b"); break;
        case '\f': out.append("\\f"); break;
        case '\n': out.append("\\n"); break;
        case '\r': out.append("\\r"); break;
        case '\t': out.append("\\t"); break;
        default: {
          char buf[7];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out.append(buf, 6);
          break;
        }
      }
      seg = i + 1;
    }
  }
  if (seg < n) out.append(p + seg, n - seg);
  out.append('"');
}

static void appendNullableString(QByteArray &out, const QString &s) {
  if (s.isEmpty()) out.append("null");
  else appendJsonEscapedString(out, s);
}

void Post::appendJson(QByteArray &out) const {
  out.append("{\"id\":");
  out.append(QByteArray::number(id));
  out.append(",\"width\":");
  out.append(width > 0 ? QByteArray::number(width) : QByteArrayLiteral("null"));
  out.append(",\"height\":");
  out.append(height > 0 ? QByteArray::number(height) : QByteArrayLiteral("null"));
  out.append(",\"file_ext\":");
  appendNullableString(out, fileExt);
  out.append(",\"file_url\":");
  appendNullableString(out, fileUrl);
  out.append(",\"preview_url\":");
  appendNullableString(out, previewUrl);
  out.append(",\"preview_webp\":");
  appendNullableString(out, previewWebp);
  out.append(",\"sample_url\":");
  appendNullableString(out, sampleUrl);
  out.append(",\"tags\":");
  appendJsonEscapedString(out, tags);
  out.append(",\"pools\":");
  appendJsonEscapedString(out, pools);
  out.append(",\"rating\":");
  appendJsonEscapedString(out, rating);
  out.append(",\"score\":");
  out.append(QByteArray::number(score));
  out.append(",\"fav_count\":");
  out.append(QByteArray::number(favCount));
  out.append(",\"is_favorited\":");
  out.append(isFavorited ? "true" : "false");
  out.append(",\"vote\":");
  out.append(QByteArray::number(vote));
  if (size > 0) {
    out.append(",\"size\":");
    out.append(QByteArray::number(size));
  }
  if (uploaderId > 0) {
    out.append(",\"uploader_id\":");
    out.append(QByteArray::number(uploaderId));
  }
  if (!flags.isEmpty()) {
    out.append(",\"flags\":");
    appendJsonEscapedString(out, flags);
  }
  out.append(",\"uploader\":");
  appendNullableString(out, uploader);
  out.append('}');
}

QByteArray serializePostsJson(const QVector<Post> &posts) {
  QByteArray out;
  out.reserve(posts.size() * 480 + 2);
  out.append('[');
  for (int i = 0; i < posts.size(); ++i) {
    if (i > 0) out.append(',');
    posts[i].appendJson(out);
  }
  out.append(']');
  return out;
}

Post Post::fromJson(const QJsonObject &obj) {
  Post p;
  p.id = obj.value(QStringLiteral("id")).toInteger(0);
  p.width = obj.value(QStringLiteral("width")).toInt(0);
  p.height = obj.value(QStringLiteral("height")).toInt(0);
  p.fileExt = obj.value(QStringLiteral("file_ext")).toString();
  p.fileUrl = obj.value(QStringLiteral("file_url")).toString();
  p.previewUrl = obj.value(QStringLiteral("preview_url")).toString();
  p.previewWebp = obj.value(QStringLiteral("preview_webp")).toString();
  p.sampleUrl = obj.value(QStringLiteral("sample_url")).toString();
  p.tags = obj.value(QStringLiteral("tags")).toString();
  if (obj.value(QStringLiteral("pools")).isArray()) {
    QStringList list;
    for (const auto &v : obj.value(QStringLiteral("pools")).toArray()) {
      const qint64 pid = v.toInteger(0);
      if (pid > 0) list.push_back(QString::number(pid));
    }
    p.pools = list.join(QLatin1Char(' '));
  } else {
    p.pools = obj.value(QStringLiteral("pools")).toString();
  }
  p.rating = obj.value(QStringLiteral("rating")).toString();
  p.score = obj.value(QStringLiteral("score")).toInt(0);
  p.favCount = obj.value(QStringLiteral("fav_count")).toInt(0);
  p.isFavorited = obj.value(QStringLiteral("is_favorited")).toBool(false);
  p.vote = obj.value(QStringLiteral("vote")).toInt(0);
  p.size = obj.value(QStringLiteral("size")).toInteger(0);
  p.uploaderId = obj.value(QStringLiteral("uploader_id")).toInteger(0);
  p.flags = obj.value(QStringLiteral("flags")).toString();
  p.uploader = obj.value(QStringLiteral("uploader")).toString();
  if (p.uploader.isEmpty()) p.uploader = obj.value(QStringLiteral("uploader_name")).toString();
  return p;
}

QJsonObject Post::toJson() const {
  QJsonObject o;
  o.insert(QStringLiteral("id"), double(id));
  o.insert(QStringLiteral("width"), width > 0 ? QJsonValue(width) : QJsonValue(QJsonValue::Null));
  o.insert(QStringLiteral("height"), height > 0 ? QJsonValue(height) : QJsonValue(QJsonValue::Null));
  o.insert(QStringLiteral("file_ext"), fileExt.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(fileExt));
  o.insert(QStringLiteral("file_url"), fileUrl.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(fileUrl));
  o.insert(QStringLiteral("preview_url"), previewUrl.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(previewUrl));
  o.insert(QStringLiteral("preview_webp"), previewWebp.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(previewWebp));
  o.insert(QStringLiteral("sample_url"), sampleUrl.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(sampleUrl));
  o.insert(QStringLiteral("tags"), tags);
  o.insert(QStringLiteral("pools"), pools);
  o.insert(QStringLiteral("rating"), rating);
  o.insert(QStringLiteral("score"), score);
  o.insert(QStringLiteral("fav_count"), favCount);
  o.insert(QStringLiteral("is_favorited"), isFavorited);
  o.insert(QStringLiteral("vote"), vote);
  if (size > 0) o.insert(QStringLiteral("size"), double(size));
  if (uploaderId > 0) o.insert(QStringLiteral("uploader_id"), double(uploaderId));
  if (!flags.isEmpty()) o.insert(QStringLiteral("flags"), flags);
  o.insert(QStringLiteral("uploader"), uploader.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(uploader));
  return o;
}

PostDetail PostDetail::fromJson(const QJsonObject &obj) {
  PostDetail d;
  d.id = obj.value(QStringLiteral("id")).toInteger(0);

  // Supports both e621 API v2 (`files`/`stats`/`tags` array) and legacy v1 (`file`/`sample`/`preview`/`tags` object).
  const QJsonObject filesV2 = obj.value(QStringLiteral("files")).toObject();
  const QJsonObject metaV2 = filesV2.value(QStringLiteral("meta")).toObject();
  const QJsonObject origV2 = filesV2.value(QStringLiteral("original")).toObject();
  const QJsonObject sampleV2 = filesV2.value(QStringLiteral("sample")).toObject();
  const QJsonObject previewV2 = filesV2.value(QStringLiteral("preview")).toObject();
  const QJsonObject statsV2 = obj.value(QStringLiteral("stats")).toObject();

  const QJsonObject fileV1 = obj.value(QStringLiteral("file")).toObject();
  d.fileUrl = origV2.value(QStringLiteral("url")).toString();
  if (d.fileUrl.isEmpty()) d.fileUrl = fileV1.value(QStringLiteral("url")).toString();
  d.fileExt = metaV2.value(QStringLiteral("ext")).toString();
  if (d.fileExt.isEmpty()) d.fileExt = fileV1.value(QStringLiteral("ext")).toString();
  d.fileSize = metaV2.contains(QStringLiteral("size")) ? metaV2.value(QStringLiteral("size")).toInteger(0)
                                                       : fileV1.value(QStringLiteral("size")).toInteger(0);
  d.fileMd5 = metaV2.value(QStringLiteral("md5")).toString();
  if (d.fileMd5.isEmpty()) d.fileMd5 = fileV1.value(QStringLiteral("md5")).toString();

  d.sampleUrl = sampleV2.value(QStringLiteral("jpg")).toString();
  if (d.sampleUrl.isEmpty()) d.sampleUrl = sampleV2.value(QStringLiteral("webp")).toString();
  if (d.sampleUrl.isEmpty()) d.sampleUrl = obj.value(QStringLiteral("sample")).toObject().value(QStringLiteral("url")).toString();

  d.previewUrl = previewV2.value(QStringLiteral("jpg")).toString();
  if (d.previewUrl.isEmpty()) d.previewUrl = previewV2.value(QStringLiteral("webp")).toString();
  if (d.previewUrl.isEmpty()) d.previewUrl = obj.value(QStringLiteral("preview")).toObject().value(QStringLiteral("url")).toString();

  const QJsonValue tagsVal = obj.value(QStringLiteral("tags"));
  if (tagsVal.isObject()) {
    const QJsonObject tagsObj = tagsVal.toObject();
    for (auto it = tagsObj.begin(); it != tagsObj.end(); ++it) {
      QStringList list;
      for (const auto &v : it.value().toArray()) {
        const QString t = v.toString();
        if (!t.isEmpty()) list.push_back(t);
      }
      if (!list.isEmpty()) d.tags.insert(it.key(), list);
    }
  } else if (tagsVal.isArray()) {
    QStringList list;
    for (const auto &v : tagsVal.toArray()) {
      const QString t = v.toString();
      if (!t.isEmpty()) list.push_back(t);
    }
    if (!list.isEmpty()) d.tags.insert(QStringLiteral("general"), list);
  }
  for (const auto &v : obj.value(QStringLiteral("pools")).toArray()) {
    const qint64 pid = v.toInteger(0);
    if (pid > 0 && !d.pools.contains(pid)) d.pools.push_back(pid);
  }
  // Fix bug #1: prefer uploader_name (returned by e621 /posts/:id.json) with fallback to uploader.
  d.uploader = obj.value(QStringLiteral("uploader_name")).toString();
  if (d.uploader.isEmpty()) d.uploader = obj.value(QStringLiteral("uploader")).toString();
  d.createdAt = obj.value(QStringLiteral("created_at")).toString();
  d.favCount = statsV2.contains(QStringLiteral("fav_count")) ? statsV2.value(QStringLiteral("fav_count")).toInt(0)
                                                             : obj.value(QStringLiteral("fav_count")).toInt(0);
  d.commentCount = statsV2.contains(QStringLiteral("comment_count")) ? statsV2.value(QStringLiteral("comment_count")).toInt(0)
                                                                     : obj.value(QStringLiteral("comment_count")).toInt(0);
  const QJsonValue scoreVal = statsV2.contains(QStringLiteral("score")) ? statsV2.value(QStringLiteral("score"))
                                                                        : obj.value(QStringLiteral("score"));
  d.score = scoreVal.isObject() ? scoreVal.toObject().value(QStringLiteral("total")).toInt(0) : scoreVal.toInt(0);
  const QJsonValue durVal = metaV2.contains(QStringLiteral("duration")) ? metaV2.value(QStringLiteral("duration"))
                                                                        : obj.value(QStringLiteral("duration"));
  d.duration = durVal.isDouble() ? durVal.toDouble(-1.0) : -1.0;
  for (const auto &v : obj.value(QStringLiteral("sources")).toArray()) {
    const QString s = v.toString();
    if (!s.isEmpty()) d.sources.push_back(s);
  }
  return d;
}

QJsonObject PostDetail::toJson() const {
  QJsonObject o;
  o.insert(QStringLiteral("id"), double(id));
  QJsonObject file;
  file.insert(QStringLiteral("url"), fileUrl);
  file.insert(QStringLiteral("ext"), fileExt);
  file.insert(QStringLiteral("size"), double(fileSize));
  file.insert(QStringLiteral("md5"), fileMd5);
  o.insert(QStringLiteral("file"), file);
  o.insert(QStringLiteral("sample"), QJsonObject{{QStringLiteral("url"), sampleUrl}});
  o.insert(QStringLiteral("preview"), QJsonObject{{QStringLiteral("url"), previewUrl}});
  QJsonObject tagsObj;
  for (auto it = tags.begin(); it != tags.end(); ++it) {
    QJsonArray arr;
    for (const auto &t : it.value()) arr.push_back(t);
    tagsObj.insert(it.key(), arr);
  }
  o.insert(QStringLiteral("tags"), tagsObj);
  QJsonArray poolsArr;
  for (qint64 pid : pools) poolsArr.push_back(double(pid));
  o.insert(QStringLiteral("pools"), poolsArr);
  o.insert(QStringLiteral("uploader_name"), uploader);
  o.insert(QStringLiteral("created_at"), createdAt);
  o.insert(QStringLiteral("fav_count"), favCount);
  o.insert(QStringLiteral("comment_count"), commentCount);
  o.insert(QStringLiteral("score"), QJsonObject{{QStringLiteral("total"), score}});
  if (duration >= 0.0) o.insert(QStringLiteral("duration"), duration);
  QJsonArray srcArr;
  for (const auto &s : sources) srcArr.push_back(s);
  o.insert(QStringLiteral("sources"), srcArr);
  return o;
}

TagSuggestion TagSuggestion::fromJson(const QJsonObject &obj) {
  TagSuggestion t;
  t.id = obj.value(QStringLiteral("id")).toInteger(0);
  t.name = obj.value(QStringLiteral("name")).toString();
  t.postCount = obj.value(QStringLiteral("post_count")).toInteger(0);
  t.category = obj.value(QStringLiteral("category")).toInt(0);
  return t;
}

Profile Profile::fromJson(const QJsonObject &obj) {
  Profile p;
  p.id = obj.value(QStringLiteral("id")).toInteger(0);
  const QJsonValue nameVal = obj.value(QStringLiteral("name"));
  if (nameVal.isString()) p.name = nameVal.toString();
  const QJsonValue blVal = obj.value(QStringLiteral("blacklisted_tags"));
  if (blVal.isString()) p.blacklistedTags = blVal.toString();
  return p;
}

QString gridStyleToString(GridStyle style) {
  switch (style) {
    case GridStyle::Square: return QStringLiteral("square");
    case GridStyle::Apple: return QStringLiteral("apple");
    case GridStyle::Masonry: return QStringLiteral("masonry");
  }
  return QStringLiteral("apple");
}

std::optional<GridStyle> gridStyleFromString(const QString &s) {
  if (s == QLatin1String("square")) return GridStyle::Square;
  if (s == QLatin1String("apple")) return GridStyle::Apple;
  if (s == QLatin1String("masonry")) return GridStyle::Masonry;
  return std::nullopt;
}

QString themeModeToString(ThemeMode mode) {
  switch (mode) {
    case ThemeMode::System: return QStringLiteral("system");
    case ThemeMode::Dark: return QStringLiteral("dark");
    case ThemeMode::Light: return QStringLiteral("light");
  }
  return QStringLiteral("system");
}

std::optional<ThemeMode> themeModeFromString(const QString &s) {
  if (s == QLatin1String("system")) return ThemeMode::System;
  if (s == QLatin1String("dark")) return ThemeMode::Dark;
  if (s == QLatin1String("light")) return ThemeMode::Light;
  return std::nullopt;
}

QString ratingFilterToString(RatingFilter r) {
  switch (r) {
    case RatingFilter::All: return QStringLiteral("all");
    case RatingFilter::Safe: return QStringLiteral("s");
    case RatingFilter::Questionable: return QStringLiteral("q");
    case RatingFilter::Explicit: return QStringLiteral("e");
  }
  return QStringLiteral("all");
}

std::optional<RatingFilter> ratingFilterFromString(const QString &s) {
  if (s == QLatin1String("all")) return RatingFilter::All;
  if (s == QLatin1String("s")) return RatingFilter::Safe;
  if (s == QLatin1String("q")) return RatingFilter::Questionable;
  if (s == QLatin1String("e")) return RatingFilter::Explicit;
  return std::nullopt;
}

QString downloadStatusToString(DownloadStatus s) {
  switch (s) {
    case DownloadStatus::Waiting: return QStringLiteral("waiting");
    case DownloadStatus::Running: return QStringLiteral("running");
    case DownloadStatus::Complete: return QStringLiteral("complete");
    case DownloadStatus::Failed: return QStringLiteral("failed");
    case DownloadStatus::Cancelled: return QStringLiteral("cancelled");
  }
  return QStringLiteral("failed");
}

std::optional<DownloadStatus> downloadStatusFromString(const QString &s) {
  if (s == QLatin1String("waiting")) return DownloadStatus::Waiting;
  if (s == QLatin1String("running")) return DownloadStatus::Running;
  if (s == QLatin1String("complete")) return DownloadStatus::Complete;
  if (s == QLatin1String("failed")) return DownloadStatus::Failed;
  if (s == QLatin1String("cancelled")) return DownloadStatus::Cancelled;
  return std::nullopt;
}

}  // namespace libfurry
