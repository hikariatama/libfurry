#include "search_logic.h"

#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace libfurry {

static const QRegularExpression &unicodeWsRe() {
  static const QRegularExpression re(QStringLiteral("\\s+"), QRegularExpression::UseUnicodePropertiesOption);
  return re;
}

static QString clampQueryCleanly(const QString &s, int maxLen) {
  if (maxLen <= 0) return {};
  if (s.size() <= maxLen) return s;
  int cut = maxLen;
  // Never split a UTF-16 surrogate pair.
  if (cut > 0 && s.at(cut - 1).isHighSurrogate()) --cut;
  // If cut already lands on a whitespace boundary, keep the intact token right before it.
  if (cut < s.size() && s.at(cut).isSpace()) {
    const QString exact = s.left(cut).trimmed();
    if (!exact.isEmpty()) return exact;
  }
  // Prefer truncating at a whitespace boundary when one exists so we don't mangle a tag.
  for (int i = cut; i > 0; --i) {
    if (s.at(i - 1).isSpace()) {
      const QString prefix = s.left(i).trimmed();
      if (!prefix.isEmpty()) return prefix;
      break;
    }
  }
  return s.left(cut).trimmed();
}

QString composeSearchQuery(const QString &input, RatingFilter rating) {
  QString trimmed = input.trimmed();
  if (trimmed.isEmpty()) trimmed = QStringLiteral("order:hot");
  // Clamp to e621's 500-char limit BEFORE inspecting tokens so E621Client::search never truncates rating: off!
  trimmed = clampQueryCleanly(trimmed, 500);
  if (rating == RatingFilter::All) return trimmed;

  // Don't append duplicate rating: if the user already specified a valid positive rating: token.
  const QStringList tokens = trimmed.split(unicodeWsRe(), Qt::SkipEmptyParts);
  for (const QString &t : tokens) {
    if (t.startsWith(QLatin1String("rating:"), Qt::CaseInsensitive)) {
      const QString val = t.mid(7).toLower();
      if (val == QLatin1String("s") || val == QLatin1String("safe") ||
          val == QLatin1String("q") || val == QLatin1String("questionable") ||
          val == QLatin1String("e") || val == QLatin1String("explicit")) {
        return trimmed;
      }
    }
  }
  const QString suffix = QLatin1String(" rating:") + ratingFilterToString(rating);
  if (trimmed.size() + suffix.size() > 500) {
    trimmed = clampQueryCleanly(trimmed, 500 - int(suffix.size()));
  }
  return trimmed.isEmpty() ? suffix.trimmed() : (trimmed + suffix);
}

bool requestsReactedPosts(const QString &query) {
  const QStringList tokens = query.split(unicodeWsRe(), Qt::SkipEmptyParts);
  for (const QString &raw : tokens) {
    int p = 0;
    bool negated = false;
    while (p < raw.size() && (raw[p] == QLatin1Char('-') || raw[p] == QLatin1Char('~'))) {
      if (raw[p] == QLatin1Char('-')) negated = true;
      ++p;
    }
    if (negated) continue;
    const QString t = raw.mid(p).toLower();
    if (t.startsWith(QLatin1String("fav:")) ||
        t.startsWith(QLatin1String("favoritedby:")) ||
        t.startsWith(QLatin1String("voted:")) ||
        t.startsWith(QLatin1String("votedup:")) ||
        t.startsWith(QLatin1String("upvote:"))) {
      return true;
    }
  }
  return false;
}

bool isValidCursor(const QString &cursor) {
  if (cursor.isEmpty()) return true;
  if (cursor.size() > 32) return false;
  static const QRegularExpression kCursorRe(QStringLiteral("\\Ab?[1-9][0-9]*\\z"));
  return kCursorRe.match(cursor).hasMatch();
}

std::optional<QString> cursorAfter(const QString &query, const QString &currentCursor, const QVector<Post> &rawPosts) {
  if (rawPosts.size() < kSearchPageSize) return std::nullopt;

  bool usesNumericPage = false;
  const QStringList tokens = query.split(unicodeWsRe(), Qt::SkipEmptyParts);
  for (const QString &raw : tokens) {
    const QString t = raw.toLower();
    if (t.startsWith(QLatin1String("order:"))) {
      usesNumericPage = (t != QLatin1String("order:id_desc"));
    }
  }

  if (usesNumericPage) {
    int page = 1;
    if (!currentCursor.isEmpty()) {
      if (!isValidCursor(currentCursor) || currentCursor.startsWith(QLatin1Char('b'))) return std::nullopt;
      bool ok = false;
      const int parsed = currentCursor.toInt(&ok);
      if (!ok || parsed < 1) return std::nullopt;
      page = parsed;
    }
    if (page >= kMaxSearchPages) return std::nullopt;
    return QString::number(page + 1);
  }

  const qint64 lastId = rawPosts.last().id;
  if (lastId <= 1) return std::nullopt;
  if (!currentCursor.isEmpty()) {
    if (!isValidCursor(currentCursor) || !currentCursor.startsWith(QLatin1Char('b'))) return std::nullopt;
    bool ok = false;
    const qint64 prevId = currentCursor.mid(1).toLongLong(&ok);
    if (!ok || lastId >= prevId) return std::nullopt;
  }
  return QLatin1Char('b') + QString::number(lastId);
}

bool shouldLoadNextPage(int lastVisibleIndex, int totalSlots, int columns, int prefetchRows) {
  if (totalSlots <= 0) return false;
  const int cols = std::max(1, columns);
  const int remainingSlots = std::max(0, totalSlots - 1 - lastVisibleIndex);
  const int remainingRows = (remainingSlots + cols - 1) / cols;
  return remainingRows <= prefetchRows;
}

QVector<qint64> parsePoolIds(const QString &poolsString) {
  QVector<qint64> out;
  QSet<qint64> seen;
  static const QRegularExpression kSep(QStringLiteral("[,;\\s]+"), QRegularExpression::UseUnicodePropertiesOption);
  for (const QString &part : poolsString.split(kSep, Qt::SkipEmptyParts)) {
    bool ok = false;
    const qint64 id = part.toLongLong(&ok);
    if (ok && id > 0 && !seen.contains(id)) {
      seen.insert(id);
      out.push_back(id);
    }
  }
  return out;
}

FilterResult filterSearchPosts(const QVector<Post> &rawPosts, const CompiledBlacklist &blacklist,
                               const QString &submittedQuery, QSet<qint64> *seenRawIds) {
  FilterResult out;
  const bool keepReacted = requestsReactedPosts(submittedQuery);
  out.visible.reserve(rawPosts.size());
  for (const Post &post : rawPosts) {
    if (post.id <= 0) continue;
    // Fix bug #11: deduplicate consistently against ALL raw post IDs across pages.
    if (seenRawIds) {
      if (seenRawIds->contains(post.id)) continue;
      seenRawIds->insert(post.id);
    }
    ++out.rawCount;
    if (!post.hasPreview()) continue;
    ++out.availableCount;
    if (!blacklist.isAllowed(post)) {
      ++out.blacklistedCount;
      continue;
    }
    const bool reacted = (post.vote == 1 || post.isFavorited);
    if (reacted && !keepReacted) {
      ++out.reactedHiddenCount;
      continue;
    }
    out.visible.push_back(post);
  }
  return out;
}

bool shouldDimReactedSlot(bool slotReacted, const QString &submittedQuery) {
  return slotReacted && !requestsReactedPosts(submittedQuery);
}

int pruneResidentPages(QVector<StoredPage> &pages, int firstVisiblePage, int lastVisiblePage,
                       int maxLoaded, int margin) {
  int loadedCount = 0;
  for (const auto &p : pages) {
    if (p.posts.has_value()) ++loadedCount;
  }
  if (loadedCount <= maxLoaded) return 0;

  const int keepLo = firstVisiblePage - margin;
  const int keepHi = lastVisiblePage + margin;
  // Evict farthest pages first while keeping [keepLo, keepHi] resident.
  struct Candidate {
    int index;
    int distance;
  };
  std::vector<Candidate> candidates;
  candidates.reserve(size_t(loadedCount));
  for (int i = 0; i < pages.size(); ++i) {
    if (!pages[i].posts.has_value()) continue;
    if (i >= keepLo && i <= keepHi) continue;
    const int dist = i < keepLo ? (keepLo - i) : (i - keepHi);
    candidates.push_back({i, dist});
  }
  std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) {
    return a.distance > b.distance;
  });

  int evicted = 0;
  for (const auto &c : candidates) {
    if (loadedCount - evicted <= maxLoaded) break;
    pages[c.index].posts.reset();
    ++evicted;
  }
  return evicted;
}

qint64 nearestSurvivingId(const QVector<qint64> &previousIds, const QSet<qint64> &survivingIds, qint64 anchorId) {
  if (survivingIds.isEmpty()) return 0;
  if (anchorId > 0 && survivingIds.contains(anchorId)) return anchorId;
  const int n = previousIds.size();
  const int idx = previousIds.indexOf(anchorId);
  if (idx >= 0) {
    for (int d = 1; idx + d < n || idx - d >= 0; ++d) {
      if (idx + d < n && survivingIds.contains(previousIds[idx + d])) return previousIds[idx + d];
      if (idx - d >= 0 && survivingIds.contains(previousIds[idx - d])) return previousIds[idx - d];
    }
  }
  for (qint64 id : previousIds) {
    if (survivingIds.contains(id)) return id;
  }
  return 0;
}

QVector<WatchedTag> normalizeWatchedTags(const QVector<WatchedTag> &tags) {
  QVector<WatchedTag> out;
  QSet<QString> seenNames;
  for (const WatchedTag &raw : tags) {
    const QString name = raw.name.trimmed().toLower();
    if (name.isEmpty() || seenNames.contains(name)) continue;
    seenNames.insert(name);
    WatchedTag w;
    w.name = name;
    w.checkpoint = std::max<qint64>(0, raw.checkpoint);

    QSet<qint64> seenSet;
    qint64 maxSeen = 0;
    for (qint64 id : raw.seen) {
      if (id > 0 && !seenSet.contains(id)) {
        seenSet.insert(id);
        maxSeen = std::max(maxSeen, id);
      }
    }
    QSet<qint64> unseenSet;
    qint64 maxUnseen = 0;
    for (qint64 id : raw.unseen) {
      if (id > 0 && !seenSet.contains(id) && !unseenSet.contains(id)) {
        unseenSet.insert(id);
        maxUnseen = std::max(maxUnseen, id);
      }
    }
    if (w.checkpoint == 0) {
      w.checkpoint = std::max(maxSeen, maxUnseen);
    }
    for (qint64 id : raw.unseen) {
      if (id > 0 && !seenSet.contains(id) && unseenSet.contains(id)) {
        w.unseen.push_back(id);
        unseenSet.remove(id);
      }
    }
    for (qint64 id : raw.seen) {
      if (id > w.checkpoint && seenSet.contains(id)) {
        w.seen.push_back(id);
        seenSet.remove(id);
      }
    }
    out.push_back(std::move(w));
  }
  return out;
}

void applyWatchedPage(WatchedTag &tag, const QVector<Post> &posts, bool isFirstSync) {
  if (posts.isEmpty()) return;
  QSet<qint64> seenSet(tag.seen.begin(), tag.seen.end());
  QSet<qint64> unseenSet(tag.unseen.begin(), tag.unseen.end());
  qint64 maxId = tag.checkpoint;
  for (const Post &p : posts) {
    if (p.id <= 0) continue;
    maxId = std::max(maxId, p.id);
    if (isFirstSync) {
      // On first sync (checkpoint == 0), establish baseline checkpoint without flooding 160 false-unseen items.
      continue;
    }
    if (p.id > tag.checkpoint && !seenSet.contains(p.id) && !unseenSet.contains(p.id)) {
      unseenSet.insert(p.id);
      tag.unseen.push_back(p.id);
    }
  }
  if (isFirstSync) {
    tag.checkpoint = maxId;
    tag.seen.clear();
    tag.unseen.clear();
  } else if (tag.unseen.isEmpty() && maxId > tag.checkpoint) {
    tag.checkpoint = maxId;
    // Keep any seen IDs above the new checkpoint (viewed directly before appearing on a watchlist page).
    tag.seen.erase(std::remove_if(tag.seen.begin(), tag.seen.end(),
                                  [cp = tag.checkpoint](qint64 id) { return id <= cp; }),
                   tag.seen.end());
  }
}

bool markWatchedPostSeen(QVector<WatchedTag> &tags, const Post &post) {
  if (post.id <= 0) return false;
  bool changed = false;
  for (WatchedTag &w : tags) {
    const int idx = w.unseen.indexOf(post.id);
    if (idx >= 0) {
      w.unseen.removeAt(idx);
      if (post.id > w.checkpoint && !w.seen.contains(post.id)) w.seen.push_back(post.id);
      if (w.unseen.isEmpty() && post.id > w.checkpoint) {
        // Advance checkpoint only up to the confirmed synced unseen ID (not unsynced future seen IDs).
        w.checkpoint = post.id;
        w.seen.erase(std::remove_if(w.seen.begin(), w.seen.end(),
                                    [cp = w.checkpoint](qint64 id) { return id <= cp; }),
                     w.seen.end());
      }
      changed = true;
      continue;
    }
    // Never poison unseeded watched tags (checkpoint == 0) before their first baseline sync!
    if (w.checkpoint <= 0 || post.id <= w.checkpoint) continue;
    // Strip non-filtering sort/pagination directives (order:, limit:, page:) before evaluating tag match.
    const QStringList rawTokens = w.name.split(unicodeWsRe(), Qt::SkipEmptyParts);
    if (rawTokens.isEmpty()) continue;
    QStringList filterTokens;
    filterTokens.reserve(rawTokens.size());
    for (const QString &tok : rawTokens) {
      const QString low = tok.toLower();
      if (low.startsWith(QLatin1String("order:")) || low.startsWith(QLatin1String("limit:")) ||
          low.startsWith(QLatin1String("page:"))) {
        continue;
      }
      filterTokens.push_back(tok);
    }
    bool matched = false;
    if (filterTokens.isEmpty()) {
      matched = true;
    } else {
      const CompiledBlacklist matcher = CompiledBlacklist::compile({{filterTokens.join(QLatin1Char(' ')), true}});
      matched = !matcher.isEmpty() && !matcher.isAllowed(post);
    }
    if (matched && !w.seen.contains(post.id)) {
      w.seen.push_back(post.id);
      changed = true;
    }
  }
  return changed;
}

void markWatchedTagAllRead(WatchedTag &tag) {
  for (qint64 id : tag.unseen) tag.checkpoint = std::max(tag.checkpoint, id);
  tag.unseen.clear();
  // Retain unsynced future seen IDs above checkpoint so marking read never skips posts between checkpoint and seen.
  tag.seen.erase(std::remove_if(tag.seen.begin(), tag.seen.end(),
                                [cp = tag.checkpoint](qint64 id) { return id <= cp; }),
                 tag.seen.end());
}

double gridGap(int columns) {
  return (1.0 - std::min(columns, 12) / 12.0) * 8.0 + 8.0;
}

double gridTileRadius(int columns) {
  return std::max(3.0, (1.0 - double(columns) / 12.0) * 12.0 + 2.4);
}

int effectiveGridColumns(int requestedColumns, double viewportWidth) {
  const double safeW = (std::isfinite(viewportWidth) && viewportWidth > 0.0) ? viewportWidth : 120.0;
  const double fitD = std::clamp(std::floor((safeW - 24.0) / 128.0), double(kMinColumns), double(kMaxColumns));
  return std::clamp(requestedColumns, kMinColumns, int(fitD));
}

QSizeF appleTileSize(double ratio, double cellWidth) {
  const double safe = (std::isfinite(ratio) && ratio > 0.0) ? std::clamp(ratio, 0.12, 8.0) : 1.0;
  return QSizeF(std::max(8.0, cellWidth * std::min(1.0, safe)),
                std::max(8.0, cellWidth * std::min(1.0, 1.0 / safe)));
}

GridLayoutResult computeGridLayout(const std::vector<double> &ratios, int requestedColumns,
                                   double viewportWidth, GridStyle style,
                                   double topInset, double sidePadding, double bottomPadding) {
  GridLayoutResult out;
  const double safeW = (std::isfinite(viewportWidth) && viewportWidth > 0.0) ? std::min(viewportWidth, 1e6) : 120.0;
  const double safeTop = std::isfinite(topInset) ? std::max(0.0, topInset) : 0.0;
  const double safeSide = std::isfinite(sidePadding) ? std::max(0.0, sidePadding) : 0.0;
  const double safeBottom = std::isfinite(bottomPadding) ? std::max(0.0, bottomPadding) : 0.0;
  const int cols = effectiveGridColumns(requestedColumns, safeW);
  const double gap = gridGap(cols);
  const double avail = std::max(120.0, safeW - safeSide * 2.0);
  const double cellW = std::max(40.0, (avail - (cols - 1) * gap) / cols);

  out.columns = cols;
  out.gap = gap;
  out.radius = gridTileRadius(cols);
  out.cellWidth = cellW;
  out.tiles.resize(ratios.size());
  out.laneTiles.resize(size_t(cols));

  if (ratios.empty()) {
    out.contentHeight = safeTop + safeBottom;
    return out;
  }

  if (style == GridStyle::Masonry) {
    std::vector<double> laneY(size_t(cols), safeTop);
    for (size_t i = 0; i < ratios.size(); ++i) {
      int bestLane = 0;
      double bestY = laneY[0];
      for (int c = 1; c < cols; ++c) {
        if (laneY[size_t(c)] < bestY) {
          bestY = laneY[size_t(c)];
          bestLane = c;
        }
      }
      const double safeRatio = (std::isfinite(ratios[i]) && ratios[i] > 0.0) ? ratios[i] : 1.0;
      const double clampedRatio = std::clamp(safeRatio, 0.55, 2.2);
      const double h = cellW / clampedRatio;
      const double x = safeSide + bestLane * (cellW + gap);
      out.tiles[i] = {int(i), bestLane, QRectF(x, bestY, cellW, h)};
      out.laneTiles[size_t(bestLane)].push_back(int(i));
      laneY[size_t(bestLane)] = bestY + h + gap;
    }
    double maxY = safeTop;
    for (double y : laneY) maxY = std::max(maxY, y);
    out.contentHeight = maxY - gap + safeBottom;
    return out;
  }

  // Row-based layouts: Square and Apple
  const int rowCount = int((ratios.size() + size_t(cols) - 1) / size_t(cols));
  out.rowTops.resize(size_t(rowCount));
  out.rowBottoms.resize(size_t(rowCount));

  double y = safeTop;
  for (int row = 0; row < rowCount; ++row) {
    const size_t start = size_t(row) * size_t(cols);
    const size_t end = std::min(ratios.size(), start + size_t(cols));
    double rowH = cellW;
    if (style == GridStyle::Apple) {
      rowH = 0.0;
      for (size_t i = start; i < end; ++i) {
        rowH = std::max(rowH, appleTileSize(ratios[i], cellW).height());
      }
    }
    out.rowTops[size_t(row)] = y;
    out.rowBottoms[size_t(row)] = y + rowH;

    for (size_t i = start; i < end; ++i) {
      const int col = int(i - start);
      const double cellX = safeSide + col * (cellW + gap);
      if (style == GridStyle::Apple) {
        const QSizeF sz = appleTileSize(ratios[i], cellW);
        const double tx = cellX + (cellW - sz.width()) * 0.5;
        const double ty = y + (rowH - sz.height()) * 0.5;
        out.tiles[i] = {int(i), col, QRectF(tx, ty, sz.width(), sz.height())};
      } else {
        out.tiles[i] = {int(i), col, QRectF(cellX, y, cellW, cellW)};
      }
      out.laneTiles[size_t(col)].push_back(int(i));
    }
    y += rowH + gap;
  }
  out.contentHeight = y - gap + safeBottom;
  return out;
}

int navigateGridIndex(const GridLayoutResult &layout, int currentIndex, int dx, int dy) {
  const int n = int(layout.tiles.size());
  if (n == 0) return -1;
  if (currentIndex < 0 || currentIndex >= n) return 0;

  if (dx != 0) {
    if (layout.rowTops.empty() && !layout.laneTiles.empty()) {
      // Masonry: move horizontally to adjacent lane and pick the tile closest in vertical center.
      const auto &curTile = layout.tiles[size_t(currentIndex)];
      const int targetLane = std::clamp(curTile.lane + dx, 0, int(layout.laneTiles.size()) - 1);
      if (targetLane != curTile.lane) {
        const auto &col = layout.laneTiles[size_t(targetLane)];
        if (!col.empty()) {
          const double curCy = curTile.rect.center().y();
          int bestIdx = col.front();
          double bestDist = std::abs(layout.tiles[size_t(bestIdx)].rect.center().y() - curCy);
          for (int idx : col) {
            const double d = std::abs(layout.tiles[size_t(idx)].rect.center().y() - curCy);
            if (d < bestDist) {
              bestDist = d;
              bestIdx = idx;
            }
          }
          return bestIdx;
        }
      }
      return currentIndex;
    }
    return std::clamp(currentIndex + dx, 0, n - 1);
  }
  if (dy != 0) {
    const int lane = layout.tiles[size_t(currentIndex)].lane;
    if (lane >= 0 && lane < int(layout.laneTiles.size())) {
      const auto &col = layout.laneTiles[size_t(lane)];
      auto it = std::lower_bound(col.begin(), col.end(), currentIndex);
      if (it != col.end() && *it == currentIndex) {
        const int pos = int(it - col.begin());
        const int target = std::clamp(pos + dy, 0, int(col.size()) - 1);
        return col[size_t(target)];
      }
    }
    return std::clamp(currentIndex + dy * layout.columns, 0, n - 1);
  }
  return currentIndex;
}

}  // namespace libfurry
