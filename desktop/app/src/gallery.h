#pragma once

#include "search_logic.h"
#include "thumbs.h"
#include "types.h"
#include <QAbstractScrollArea>
#include <QElapsedTimer>
#include <QTimer>
#include <QVector>
#include <vector>

namespace libfurry {

class PillButton;

class GalleryView : public QAbstractScrollArea {
  Q_OBJECT
public:
  explicit GalleryView(ThumbPipeline *thumbs, QWidget *parent = nullptr);

  void setSlots(const QVector<Slot> &items, const QString &submittedQuery);
  void updateSlotPosts(const QVector<Slot> &items);
  void updateSingleSlot(int index, const Slot &slot);
  void setGridStyle(GridStyle style);
  void setRequestedColumns(int columns);
  void setLoading(bool loading);
  void setEmptyState(const QString &message, const QString &actionLabel = {});
  void setNextPageError(const QString &error);
  void setBlacklistPaused(bool paused);

  GridStyle gridStyle() const { return style_; }
  int requestedColumns() const { return requestedColumns_; }
  int effectiveColumns() const { return layout_.columns; }
  int slotCount() const { return slots_.size(); }
  qint64 focusedPostId() const;
  int focusedIndex() const { return focusedIndex_; }

  ScrollAnchor captureAnchor() const;
  void restoreAnchor(const ScrollAnchor &anchor);
  void scrollToPost(qint64 postId, bool center = true);
  void scrollToTop();
  void moveFocus(int dx, int dy, bool stepFromInitial = false);
  void refreshTheme();
  // Paints the gallery content under `rect` (viewport coordinates) for frosted overlays; not counted as a frame.
  void paintBackdrop(QPainter &p, const QRect &rect);

  // Instrumentation for QA & before/after performance benchmarks
  qint64 paintCount() const { return paintCount_; }
  int lastPaintedTiles() const { return lastPaintedTiles_; }
  bool isShimmerActive() const { return shimmerTimer_.isActive(); }
  const GridLayoutResult &layoutResult() const { return layout_; }

signals:
  void postActivated(qint64 postId);
  void pageRetryRequested(int pageIndex);
  void visibleRangeChanged(int firstIndex, int lastIndex, int effectiveColumns);
  void emptyActionTriggered();
  void nextRetryTriggered();
  void focusedPostChanged(qint64 postId);
  void effectiveColumnsChanged(int effectiveColumns);

protected:
  void paintEvent(QPaintEvent *ev) override;
  void resizeEvent(QResizeEvent *ev) override;
  void scrollContentsBy(int dx, int dy) override;
  void mouseMoveEvent(QMouseEvent *ev) override;
  void mousePressEvent(QMouseEvent *ev) override;
  void mouseReleaseEvent(QMouseEvent *ev) override;
  void leaveEvent(QEvent *ev) override;
  void keyPressEvent(QKeyEvent *ev) override;
  void wheelEvent(QWheelEvent *ev) override;
  void showEvent(QShowEvent *ev) override;
  void hideEvent(QHideEvent *ev) override;
  bool viewportEvent(QEvent *ev) override;

private:
  void relayout(bool preserveScrollAnchor = false);
  void updateScrollRange();
  void scheduleDemandAndVisibility();
  void emitVisibleAndDemand();
  void syncShimmerTimer();
  QRect tileDirtyRect(int idx) const;
  void collectVisibleIndices(int scrollY, int viewH, std::vector<int> &out, int overscanPx = 0) const;
  int hitTest(const QPoint &viewportPos) const;
  void syncHoverUnderMouse();
  void updateOverlayButtons();
  void paintTile(QPainter &p, int idx, const QRectF &tileRect, qreal radius, bool focused, bool hovered, bool pressed,
                 bool backdropMode = false);
  void paintInitialSkeleton(QPainter &p);
  void paintScrollbar(QPainter &p);
  void paintContents(QPainter &p, const QRect &rect, bool countTiles);

  ThumbPipeline *thumbs_ = nullptr;
  QVector<Slot> slots_;
  QHash<qint64, int> idToIndex_;
  QString submittedQuery_;
  bool dimReactedPosts_ = true;
  bool blacklistPaused_ = false;

  GridStyle style_ = GridStyle::Apple;
  int requestedColumns_ = kDefaultColumns;
  GridLayoutResult layout_;

  bool loading_ = true;
  QString emptyMessage_;
  QString emptyActionLabel_;
  QString nextPageError_;

  int hoveredIndex_ = -1;
  int pressedIndex_ = -1;
  int focusedIndex_ = -1;

  bool scrolling_ = false;
  QTimer scrollIdleTimer_;
  QTimer demandTimer_;
  QTimer shimmerTimer_;
  qreal shimmerPhase_ = 0.0;
  // Overlay scrollbar: visible while scrolling, then fades like the native macOS overlay style.
  QTimer scrollbarHoldTimer_;
  QTimer scrollbarFadeTimer_;
  qreal scrollbarOpacity_ = 0.0;

  PillButton *emptyBtn_ = nullptr;
  PillButton *retryNextBtn_ = nullptr;

  qint64 paintCount_ = 0;
  int lastPaintedTiles_ = 0;
};

}  // namespace libfurry
