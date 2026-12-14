#pragma once

#include "blacklist.h"
#include "types.h"
#include <QRectF>
#include <QSet>
#include <QSizeF>
#include <QString>
#include <QVector>
#include <optional>
#include <vector>

namespace libfurry {

// --- Search Query & Pagination ---

QString composeSearchQuery(const QString &input, RatingFilter rating);
bool requestsReactedPosts(const QString &query);
// Returns next page cursor, or std::nullopt if no further page exists.
std::optional<QString> cursorAfter(const QString &query, const QString &currentCursor, const QVector<Post> &rawPosts);
bool isValidCursor(const QString &cursor);
bool shouldLoadNextPage(int lastVisibleIndex, int totalSlots, int columns, int prefetchRows = 75);

// --- Pools ---
QVector<qint64> parsePoolIds(const QString &poolsString);

// --- Search Result Filtering ---
struct FilterResult {
  QVector<Post> visible;
  int rawCount = 0;
  int availableCount = 0;
  int blacklistedCount = 0;
  int reactedHiddenCount = 0;
};

FilterResult filterSearchPosts(const QVector<Post> &rawPosts, const CompiledBlacklist &blacklist,
                               const QString &submittedQuery, QSet<qint64> *seenRawIds = nullptr);

// Whether a tile should appear dimmed as "reacted".
// Fixes UX bug #13: does NOT dim tiles when the query explicitly requests reacted posts (fav:me, votedup:, etc.).
bool shouldDimReactedSlot(bool slotReacted, const QString &submittedQuery);

// --- Resident Pages ---
struct StoredPage {
  QString cursor;
  QString snapshotKey;
  QVector<SlotMeta> items;
  std::optional<QVector<std::optional<Post>>> posts;  // nullopt when evicted from RAM
  bool restoreFailed = false;
};

// Evicts page.posts outside [firstVisiblePage - margin, lastVisiblePage + margin] when loaded > maxLoaded.
// Returns number of pages evicted.
int pruneResidentPages(QVector<StoredPage> &pages, int firstVisiblePage, int lastVisiblePage,
                       int maxLoaded = 24, int margin = 3);

// --- Scroll Anchor ---
qint64 nearestSurvivingId(const QVector<qint64> &previousIds, const QSet<qint64> &survivingIds, qint64 anchorId);

// --- Watchlist ---
QVector<WatchedTag> normalizeWatchedTags(const QVector<WatchedTag> &tags);
void applyWatchedPage(WatchedTag &tag, const QVector<Post> &posts, bool isFirstSync);
bool markWatchedPostSeen(QVector<WatchedTag> &tags, const Post &post);
void markWatchedTagAllRead(WatchedTag &tag);

// --- Grid Layout Math (apple / square / masonry) ---
double gridGap(int columns);
double gridTileRadius(int columns);
int effectiveGridColumns(int requestedColumns, double viewportWidth);
QSizeF appleTileSize(double ratio, double cellWidth);

struct TilePlacement {
  int index = 0;
  int lane = 0;  // column / lane index (for smart masonry arrow navigation)
  QRectF rect;   // in content coordinates
};

struct GridLayoutResult {
  int columns = 2;
  double gap = 10.0;
  double radius = 6.0;
  double cellWidth = 120.0;
  double contentHeight = 0.0;
  std::vector<TilePlacement> tiles;
  // Row start/end bounds for O(log N) visibility lookup
  std::vector<double> rowTops;
  std::vector<double> rowBottoms;
  // Lane-ordered tile indices for O(log N) masonry visibility & smart Up/Down navigation
  std::vector<std::vector<int>> laneTiles;
};

GridLayoutResult computeGridLayout(const std::vector<double> &ratios, int requestedColumns,
                                   double viewportWidth, GridStyle style,
                                   double topInset = 48.0, double sidePadding = 16.0, double bottomPadding = 52.0);

// Finds nearest tile visually above or below currentIndex in the same lane (fixes masonry arrow UX bug #27).
int navigateGridIndex(const GridLayoutResult &layout, int currentIndex, int dx, int dy);

}  // namespace libfurry
