#include "gallery.h"
#include "theme.h"
#include "widgets.h"

#include <QCursor>
#include <QHelpEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QToolTip>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace libfurry {

GalleryView::GalleryView(ThumbPipeline *thumbs, QWidget *parent)
    : QAbstractScrollArea(parent), thumbs_(thumbs) {
  setFrameShape(QFrame::NoFrame);
  setFocusPolicy(Qt::StrongFocus);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  viewport()->setAttribute(Qt::WA_OpaquePaintEvent);
  viewport()->setAttribute(Qt::WA_NoSystemBackground);
  viewport()->setMouseTracking(true);

  scrollIdleTimer_.setSingleShot(true);
  scrollIdleTimer_.setInterval(140);
  connect(&scrollIdleTimer_, &QTimer::timeout, this, [this]() {
    scrolling_ = false;
    if (loading_ && slots_.isEmpty()) viewport()->update();
  });

  scrollbarHoldTimer_.setSingleShot(true);
  scrollbarHoldTimer_.setInterval(800);
  connect(&scrollbarHoldTimer_, &QTimer::timeout, this, [this]() { scrollbarFadeTimer_.start(); });
  scrollbarFadeTimer_.setInterval(16);
  connect(&scrollbarFadeTimer_, &QTimer::timeout, this, [this]() {
    scrollbarOpacity_ = std::max(0.0, scrollbarOpacity_ - 0.08);
    if (scrollbarOpacity_ <= 0.0) scrollbarFadeTimer_.stop();
    viewport()->update(QRect(viewport()->width() - 12, 0, 12, viewport()->height()));
  });

  demandTimer_.setSingleShot(true);
  demandTimer_.setInterval(0);
  connect(&demandTimer_, &QTimer::timeout, this, &GalleryView::emitVisibleAndDemand);

  // Subtle shimmer animation: only ticks while showing the initial loading skeleton (zero idle CPU!).
  shimmerTimer_.setInterval(33);
  connect(&shimmerTimer_, &QTimer::timeout, this, [this]() {
    if (scrolling_ || !loading_ || !slots_.isEmpty() || Theme::motionMs(100) == 0 || !isVisible()) {
      syncShimmerTimer();
      return;
    }
    shimmerPhase_ = std::fmod(shimmerPhase_ + 0.018, 1.0);
    viewport()->update();
  });
  syncShimmerTimer();

  if (thumbs_) {
    connect(thumbs_, &ThumbPipeline::ready, this, [this](qint64 postId) {
      if (!isVisible()) return;
      auto it = idToIndex_.constFind(postId);
      if (it == idToIndex_.constEnd()) return;
      const QRect dirty = tileDirtyRect(*it);
      if (!dirty.isEmpty()) {
        Theme::bumpBackdropGeneration();
        viewport()->update(dirty);
      }
    });
    connect(thumbs_, &ThumbPipeline::failed, this, [this](qint64 postId) {
      if (!isVisible()) return;
      auto it = idToIndex_.constFind(postId);
      if (it == idToIndex_.constEnd()) return;
      const QRect dirty = tileDirtyRect(*it);
      if (!dirty.isEmpty()) {
        Theme::bumpBackdropGeneration();
        viewport()->update(dirty);
      }
    });
  }

  emptyBtn_ = new PillButton(QString(), PillButton::Glass, viewport());
  emptyBtn_->setPillRadius(17.0);
  emptyBtn_->hide();
  connect(emptyBtn_, &QAbstractButton::clicked, this, &GalleryView::emptyActionTriggered);

  retryNextBtn_ = new PillButton(QStringLiteral("Retry loading next page"), PillButton::Glass, viewport());
  retryNextBtn_->setPillRadius(17.0);
  retryNextBtn_->hide();
  connect(retryNextBtn_, &QAbstractButton::clicked, this, &GalleryView::nextRetryTriggered);
}

void GalleryView::setSlots(const QVector<Slot> &items, const QString &submittedQuery) {
  const bool geometryChanged = [&]() {
    if (items.size() != slots_.size()) return true;
    for (int i = 0; i < items.size(); ++i) {
      if (items[i].id != slots_[i].id || std::abs(items[i].ratio - slots_[i].ratio) > 1e-4) return true;
    }
    return false;
  }();

  const qint64 prevFocusedId = focusedPostId();
  slots_ = items;
  submittedQuery_ = submittedQuery;
  dimReactedPosts_ = !requestsReactedPosts(submittedQuery_);
  idToIndex_.clear();
  idToIndex_.reserve(slots_.size());
  for (int i = 0; i < slots_.size(); ++i) idToIndex_.insert(slots_[i].id, i);

  // Remap focus by post ID instead of raw index so filtering/rebuilds never drift focus to an unrelated post.
  focusedIndex_ = prevFocusedId > 0 ? idToIndex_.value(prevFocusedId, -1) : -1;
  if (focusedPostId() != prevFocusedId) {
    emit focusedPostChanged(focusedPostId());
  }
  if (geometryChanged || hoveredIndex_ >= slots_.size()) {
    hoveredIndex_ = -1;
    viewport()->setCursor(Qt::ArrowCursor);
  }
  if (geometryChanged || pressedIndex_ >= slots_.size()) pressedIndex_ = -1;

  syncShimmerTimer();
  Theme::bumpBackdropGeneration();
  if (geometryChanged) {
    relayout(false);
  } else {
    syncHoverUnderMouse();
    updateOverlayButtons();
    viewport()->update();
  }
  scheduleDemandAndVisibility();
}

void GalleryView::updateSlotPosts(const QVector<Slot> &items) {
  setSlots(items, submittedQuery_);
}

void GalleryView::updateSingleSlot(int index, const Slot &slot) {
  if (index < 0 || index >= slots_.size() || slots_[index].id != slot.id) return;
  slots_[index] = slot;
  const QRect dirty = tileDirtyRect(index);
  if (!dirty.isEmpty()) {
    Theme::bumpBackdropGeneration();
    viewport()->update(dirty);
  }
}

void GalleryView::setGridStyle(GridStyle style) {
  if (style_ == style) return;
  style_ = style;
  relayout(true);
}

void GalleryView::setRequestedColumns(int columns) {
  columns = std::clamp(columns, kMinColumns, kMaxColumns);
  if (requestedColumns_ == columns) return;
  requestedColumns_ = columns;
  relayout(true);
}

void GalleryView::setLoading(bool loading) {
  loading_ = loading;
  syncShimmerTimer();
  updateOverlayButtons();
  Theme::bumpBackdropGeneration();
  viewport()->update();
}

void GalleryView::syncShimmerTimer() {
  const bool need = loading_ && slots_.isEmpty() && isVisible() && Theme::motionMs(100) > 0;
  if (need) {
    if (!shimmerTimer_.isActive()) shimmerTimer_.start();
  } else {
    if (shimmerTimer_.isActive()) shimmerTimer_.stop();
  }
}

QRect GalleryView::tileDirtyRect(int idx) const {
  if (idx < 0 || idx >= int(layout_.tiles.size())) return {};
  const QRectF r = layout_.tiles[size_t(idx)].rect.translated(0, -verticalScrollBar()->value());
  // Compute full hover (1.027x) + focus halo (8.5px) padding before rejecting off-viewport tiles.
  const qreal pad = std::max(16.0, std::max(r.width(), r.height()) * 0.02 + 12.0);
  if (r.bottom() + pad < 0 || r.top() - pad > viewport()->height()) return {};
  return r.adjusted(-pad, -pad, pad, pad).toAlignedRect().intersected(viewport()->rect());
}

void GalleryView::setEmptyState(const QString &message, const QString &actionLabel) {
  emptyMessage_ = message;
  emptyActionLabel_ = actionLabel;
  Theme::bumpBackdropGeneration();
  updateOverlayButtons();
  viewport()->update();
}

void GalleryView::setNextPageError(const QString &error) {
  const bool hadError = !nextPageError_.isEmpty();
  nextPageError_ = error;
  const bool hasError = !nextPageError_.isEmpty();
  if (hadError != hasError) {
    relayout(true);
    return;
  }
  updateOverlayButtons();
  viewport()->update();
}

void GalleryView::refreshTheme() {
  Theme::bumpBackdropGeneration();
  viewport()->update();
  emptyBtn_->update();
  retryNextBtn_->update();
}

qint64 GalleryView::focusedPostId() const {
  if (focusedIndex_ >= 0 && focusedIndex_ < slots_.size()) return slots_[focusedIndex_].id;
  return 0;
}

void GalleryView::relayout(bool preserveScrollAnchor) {
  const bool wasAtTop = verticalScrollBar()->value() == 0;
  const ScrollAnchor anchor = (preserveScrollAnchor && !wasAtTop) ? captureAnchor() : ScrollAnchor{};
  const int prevEffCols = layout_.columns;

  std::vector<double> ratios;
  ratios.reserve(size_t(slots_.size()));
  for (const auto &s : slots_) ratios.push_back(s.ratio);

  const double w = std::max(240.0, double(viewport()->width()));
  // Reserve extra bottom padding when the next-page retry button is shown so footerBar_ never covers it.
  const double bottomPad = nextPageError_.isEmpty() ? 52.0 : 96.0;
  layout_ = computeGridLayout(ratios, requestedColumns_, w, style_, 48.0, 16.0, bottomPad);
  updateScrollRange();

  if (layout_.columns != prevEffCols) {
    emit effectiveColumnsChanged(layout_.columns);
  }
  if (preserveScrollAnchor) {
    if (wasAtTop) verticalScrollBar()->setValue(0);
    else if (anchor.valid) restoreAnchor(anchor);
  }
  syncHoverUnderMouse();
  updateOverlayButtons();
  Theme::bumpBackdropGeneration();
  viewport()->update();
  scheduleDemandAndVisibility();
}

void GalleryView::updateScrollRange() {
  const int maxScroll = std::max(0, int(std::ceil(layout_.contentHeight)) - viewport()->height());
  verticalScrollBar()->setRange(0, maxScroll);
  verticalScrollBar()->setPageStep(viewport()->height());
  verticalScrollBar()->setSingleStep(48);
}

ScrollAnchor GalleryView::captureAnchor() const {
  if (slots_.isEmpty() || layout_.tiles.empty()) return {};
  const int scrollY = verticalScrollBar()->value();
  if (scrollY <= 0) {
    return {slots_[0].id, layout_.tiles[0].rect.top(), true};
  }
  std::vector<int> vis;
  collectVisibleIndices(scrollY, viewport()->height(), vis, 0);
  if (vis.empty()) return {};

  int bestIdx = vis.front();
  double bestDist = std::abs(layout_.tiles[size_t(bestIdx)].rect.top() - scrollY);
  for (int idx : vis) {
    const double d = std::abs(layout_.tiles[size_t(idx)].rect.top() - scrollY);
    if (d < bestDist) {
      bestDist = d;
      bestIdx = idx;
    }
  }
  return {slots_[bestIdx].id, layout_.tiles[size_t(bestIdx)].rect.top() - scrollY, true};
}

void GalleryView::restoreAnchor(const ScrollAnchor &anchor) {
  if (!anchor.valid || anchor.id <= 0) return;
  auto it = idToIndex_.constFind(anchor.id);
  if (it == idToIndex_.constEnd()) return;
  const int idx = *it;
  if (idx < 0 || idx >= int(layout_.tiles.size())) return;
  // Single-pass exact pixel scroll restore (fixes double-scroll jitter bug #9!).
  const int targetY = int(std::round(layout_.tiles[size_t(idx)].rect.top() - anchor.offset));
  verticalScrollBar()->setValue(std::clamp(targetY, 0, verticalScrollBar()->maximum()));
}

void GalleryView::scrollToPost(qint64 postId, bool center) {
  auto it = idToIndex_.constFind(postId);
  if (it == idToIndex_.constEnd()) return;
  const int idx = *it;
  const int prevFocused = focusedIndex_;
  focusedIndex_ = idx;
  emit focusedPostChanged(postId);
  bool scrolled = false;
  if (idx >= 0 && idx < int(layout_.tiles.size())) {
    const QRectF r = layout_.tiles[size_t(idx)].rect;
    const int vh = viewport()->height();
    const int curY = verticalScrollBar()->value();
    int target = curY;
    if (center) {
      target = std::clamp(int(std::round(r.center().y() - vh * 0.5)), 0, verticalScrollBar()->maximum());
    } else if (r.top() < curY + 48) {
      target = std::max(0, int(std::floor(r.top() - 56)));
    } else if (r.bottom() > curY + vh - 48) {
      target = std::min(verticalScrollBar()->maximum(), int(std::ceil(r.bottom() - vh + 56)));
    }
    if (target != curY) {
      verticalScrollBar()->setValue(target);
      scrolled = true;
    }
  }
  if (!scrolled) {
    const QRect d1 = tileDirtyRect(prevFocused);
    const QRect d2 = tileDirtyRect(focusedIndex_);
    if (!d1.isEmpty()) viewport()->update(d1);
    if (!d2.isEmpty()) viewport()->update(d2);
  }
}

void GalleryView::scrollToTop() {
  const int prevFocused = focusedIndex_;
  const bool scrolled = verticalScrollBar()->value() != 0;
  verticalScrollBar()->setValue(0);
  if (!slots_.isEmpty()) {
    focusedIndex_ = 0;
    emit focusedPostChanged(slots_[0].id);
  }
  if (!scrolled) {
    const QRect d1 = tileDirtyRect(prevFocused);
    const QRect d2 = tileDirtyRect(focusedIndex_);
    if (!d1.isEmpty()) viewport()->update(d1);
    if (!d2.isEmpty()) viewport()->update(d2);
  }
}

void GalleryView::moveFocus(int dx, int dy, bool stepFromInitial) {
  if (slots_.isEmpty()) return;
  int next = 0;
  if (focusedIndex_ < 0) {
    // Start from the first visible post in the current scroll position instead of jumping to top!
    std::vector<int> vis;
    collectVisibleIndices(verticalScrollBar()->value(), viewport()->height(), vis, 0);
    const int start = vis.empty() ? 0 : vis.front();
    // Paging (PageUp/PageDown) steps immediately from the first visible tile; arrow keys acquire initial focus there.
    next = stepFromInitial ? navigateGridIndex(layout_, start, dx, dy) : start;
  } else {
    next = navigateGridIndex(layout_, focusedIndex_, dx, dy);
  }
  if (next >= 0 && next < slots_.size()) {
    scrollToPost(slots_[next].id, false);
  }
}

void GalleryView::collectVisibleIndices(int scrollY, int viewH, std::vector<int> &out, int overscanPx) const {
  out.clear();
  if (layout_.tiles.empty()) return;
  const double top = scrollY - overscanPx;
  const double bottom = scrollY + viewH + overscanPx;

  if (style_ != GridStyle::Masonry && !layout_.rowBottoms.empty()) {
    // O(log N) binary search over rows!
    auto itFirst = std::lower_bound(layout_.rowBottoms.begin(), layout_.rowBottoms.end(), top);
    const int firstRow = int(itFirst - layout_.rowBottoms.begin());
    auto itLast = std::upper_bound(layout_.rowTops.begin(), layout_.rowTops.end(), bottom);
    const int lastRow = int(itLast - layout_.rowTops.begin()) - 1;
    if (firstRow > lastRow || firstRow >= int(layout_.rowTops.size())) return;
    const int cols = layout_.columns;
    const int startIdx = firstRow * cols;
    const int endIdx = std::min(int(layout_.tiles.size()) - 1, (lastRow + 1) * cols - 1);
    out.reserve(size_t(std::max(0, endIdx - startIdx + 1)));
    for (int i = startIdx; i <= endIdx; ++i) out.push_back(i);
    return;
  }

  // O(cols * log(N/cols)) binary search per masonry lane!
  for (const auto &lane : layout_.laneTiles) {
    if (lane.empty()) continue;
    auto itFirst = std::lower_bound(lane.begin(), lane.end(), top, [this](int tileIdx, double y) {
      return layout_.tiles[size_t(tileIdx)].rect.bottom() < y;
    });
    for (auto it = itFirst; it != lane.end(); ++it) {
      const int idx = *it;
      if (layout_.tiles[size_t(idx)].rect.top() > bottom) break;
      out.push_back(idx);
    }
  }
  std::sort(out.begin(), out.end());
}

void GalleryView::scheduleDemandAndVisibility() {
  if (!demandTimer_.isActive()) demandTimer_.start();
}

void GalleryView::emitVisibleAndDemand() {
  if (slots_.isEmpty() || layout_.tiles.empty()) {
    if (thumbs_) thumbs_->setDemand({});
    return;
  }
  const int scrollY = verticalScrollBar()->value();
  const int viewH = std::max(1, viewport()->height());

  std::vector<int> vis;
  collectVisibleIndices(scrollY, viewH, vis, 0);
  const int firstVis = vis.empty() ? 0 : vis.front();
  const int lastVis = vis.empty() ? 0 : vis.back();
  emit visibleRangeChanged(firstVis, lastVis, layout_.columns);

  if (!thumbs_) return;
  // Prefetch visible + 4 rows ahead/behind (bounded & viewport-prioritized, replacing 64-slot thrash!)
  const int overscan = std::max(400, viewH * 2);
  std::vector<int> window;
  collectVisibleIndices(scrollY, viewH, window, overscan);
  const qreal dpr = devicePixelRatioF();
  const int targetPx = std::clamp(qRound(layout_.cellWidth * dpr * 1.15), 140, 640);

  std::vector<ThumbDemandItem> demand;
  demand.reserve(window.size());
  auto enqueueIfNeeded = [&](int idx) {
    if (idx < 0 || idx >= slots_.size() || !slots_[idx].post.has_value()) return;
    const Post &post = *slots_[idx].post;
    // Cached or failed items are never in-flight, so skip URL building & allocation completely during scroll!
    if (thumbs_->isCached(post.id) || thumbs_->isFailed(post.id)) return;
    QStringList urls;
    urls.reserve(3);
    if (!post.previewWebp.isEmpty()) urls.push_back(post.previewWebp);
    if (!post.previewUrl.isEmpty() && !urls.contains(post.previewUrl)) urls.push_back(post.previewUrl);
    if (!post.sampleUrl.isEmpty() && !urls.contains(post.sampleUrl)) urls.push_back(post.sampleUrl);
    if (!urls.isEmpty()) demand.push_back({post.id, std::move(urls), targetPx, targetPx});
  };
  // Priority 0: visible tiles first
  for (int idx : vis) enqueueIfNeeded(idx);
  // Priority 1: overscan tiles sorted by distance from viewport center
  const double centerY = scrollY + viewH * 0.5;
  std::vector<int> offscreen;
  offscreen.reserve(window.size());
  for (int idx : window) {
    if (!std::binary_search(vis.begin(), vis.end(), idx)) {
      if (idx >= 0 && idx < slots_.size() && slots_[idx].post.has_value()) {
        const qint64 pid = slots_[idx].post->id;
        if (!thumbs_->isCached(pid) && !thumbs_->isFailed(pid)) offscreen.push_back(idx);
      }
    }
  }
  std::sort(offscreen.begin(), offscreen.end(), [&](int a, int b) {
    return std::abs(layout_.tiles[size_t(a)].rect.center().y() - centerY) <
           std::abs(layout_.tiles[size_t(b)].rect.center().y() - centerY);
  });
  for (int idx : offscreen) enqueueIfNeeded(idx);
  thumbs_->setDemand(std::move(demand));
}

int GalleryView::hitTest(const QPoint &viewportPos) const {
  if (layout_.tiles.empty()) return -1;
  const int scrollY = verticalScrollBar()->value();
  const QPointF contentPt(viewportPos.x(), viewportPos.y() + scrollY);
  std::vector<int> vis;
  collectVisibleIndices(scrollY, viewport()->height(), vis, 12);
  for (int idx : vis) {
    if (layout_.tiles[size_t(idx)].rect.contains(contentPt)) return idx;
  }
  return -1;
}

void GalleryView::syncHoverUnderMouse() {
  if (!viewport()->isVisible() || !viewport()->underMouse()) {
    if (hoveredIndex_ != -1) {
      hoveredIndex_ = -1;
      viewport()->setCursor(Qt::ArrowCursor);
    }
    return;
  }
  const int hit = hitTest(viewport()->mapFromGlobal(QCursor::pos()));
  if (hit != hoveredIndex_) {
    hoveredIndex_ = hit;
    viewport()->setCursor(hit >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
  }
}

void GalleryView::updateOverlayButtons() {
  const bool showEmpty = slots_.isEmpty() && !loading_ && !emptyMessage_.isEmpty();
  if (showEmpty && !emptyActionLabel_.isEmpty()) {
    emptyBtn_->setText(emptyActionLabel_);
    const QSize sz = emptyBtn_->sizeHint();
    const int textW = std::max(120, viewport()->width() - 48);
    const int textH = QFontMetrics(Theme::font(15, QFont::Medium))
                          .boundingRect(QRect(0, 0, textW, std::max(36, viewport()->height() / 2)),
                                        Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, emptyMessage_)
                          .height();
    const int baseY = int(viewport()->height() * 0.38) - 10;
    emptyBtn_->setGeometry((viewport()->width() - sz.width()) / 2, baseY + std::max(28, textH) + 14, sz.width(), sz.height());
    emptyBtn_->show();
  } else {
    emptyBtn_->hide();
  }

  if (!nextPageError_.isEmpty() && !slots_.isEmpty()) {
    const QSize sz = retryNextBtn_->sizeHint();
    // Place above footerBar_ (y in [h-86, h-52] at max scroll when bottomPad == 96).
    const int y = int(layout_.contentHeight - 86) - verticalScrollBar()->value();
    retryNextBtn_->setGeometry((viewport()->width() - sz.width()) / 2, y, sz.width(), sz.height());
    retryNextBtn_->setVisible(y + sz.height() >= 0 && y <= viewport()->height());
  } else {
    retryNextBtn_->hide();
  }
}

void GalleryView::paintTile(QPainter &p, int idx, const QRectF &tileRect, qreal radius,
                            bool focused, bool hovered, bool pressed, bool backdropMode) {
  const auto &pal = Theme::palette();
  const Slot &slot = slots_[idx];
  const bool dimReacted = slot.reacted && dimReactedPosts_;

  if (backdropMode) {
    // Fast path for quarter-res frosted glass backdrop (about to be heavily blurred; borders/clips/badges are invisible).
    const QImage *img = (thumbs_ && slot.post.has_value()) ? thumbs_->get(slot.id) : nullptr;
    if (img && !img->isNull()) {
      p.drawImage(tileRect, *img);
    } else {
      p.fillRect(tileRect, pal.skeletonA);
    }
    return;
  }

  qreal tileOpacity = 1.0;
  if (dimReacted) {
    if (focused) tileOpacity = 1.0;
    else if (hovered) tileOpacity = 0.65;
    else tileOpacity = 0.30;
  }

  p.save();
  if (tileOpacity < 1.0) p.setOpacity(tileOpacity);

  QRectF r = tileRect;
  if (pressed) {
    const QPointF c = r.center();
    r = QRectF(c.x() - r.width() * 0.49, c.y() - r.height() * 0.49, r.width() * 0.98, r.height() * 0.98);
  } else if (hovered) {
    const QPointF c = r.center();
    r = QRectF(c.x() - r.width() * 0.5135, c.y() - r.height() * 0.5135, r.width() * 1.027, r.height() * 1.027);
  }

  const QImage *img = (thumbs_ && slot.post.has_value()) ? thumbs_->get(slot.id) : nullptr;
  const bool thumbFailed = thumbs_ && slot.post.has_value() && thumbs_->isFailed(slot.id);

  if (img && !img->isNull()) {
    const qreal sx = r.width() / std::max(1, img->width());
    const qreal sy = r.height() / std::max(1, img->height());
    const qreal coverScale = std::max(sx, sy);
    const qreal dpr = p.device() ? p.device()->devicePixelRatioF() : 1.0;
    const bool useDirectBrush = [&]() {
      // Avoid Qt::TexturePattern bilinear wrap bleed when upscaling in physical device pixels (coverScale * dpr >= 1.0) or with alpha.
      if (img->hasAlphaChannel() || coverScale * dpr >= 1.0) return false;
      if (style_ != GridStyle::Apple) return true;
      const QSizeF scaled = QSizeF(img->size()).scaled(r.size(), Qt::KeepAspectRatio);
      return std::abs(scaled.width() - r.width()) <= 1.5 && std::abs(scaled.height() - r.height()) <= 1.5;
    }();
    if (useDirectBrush) {
      // Single-pass textured rounded rect avoids software QPainterPath clip mask rasterization per tile!
      QTransform xf;
      xf.translate(r.center().x() - img->width() * coverScale * 0.5, r.center().y() - img->height() * coverScale * 0.5);
      xf.scale(coverScale, coverScale);
      QBrush brush(*img);
      brush.setTransform(xf);
      p.setRenderHint(QPainter::SmoothPixmapTransform, true);
      p.setPen(Qt::NoPen);
      p.setBrush(brush);
      p.drawRoundedRect(r, radius, radius);
      if (r.width() > 1.0 && r.height() > 1.0) {
        p.setPen(QPen(pal.tileBorder, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
      }
    } else {
      QPainterPath clip;
      clip.addRoundedRect(r, radius, radius);
      p.save();
      p.setClipPath(clip, Qt::IntersectClip);
      p.setRenderHint(QPainter::SmoothPixmapTransform, true);
      if (style_ == GridStyle::Apple) {
        p.fillRect(r, pal.tileBg);
        QSizeF scaled = QSizeF(img->size()).scaled(r.size(), Qt::KeepAspectRatio);
        QRectF dst(r.center().x() - scaled.width() * 0.5, r.center().y() - scaled.height() * 0.5,
                   scaled.width(), scaled.height());
        p.drawImage(dst, *img);
      } else {
        if (img->hasAlphaChannel()) p.fillRect(r, pal.tileBg);
        const qreal srcW = r.width() / coverScale;
        const qreal srcH = r.height() / coverScale;
        const QRectF srcRect((img->width() - srcW) * 0.5, (img->height() - srcH) * 0.5, srcW, srcH);
        p.drawImage(r, *img, srcRect);
      }
      p.restore();
      if (r.width() > 1.0 && r.height() > 1.0) {
        p.setPen(QPen(pal.tileBorder, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
      }
    }
  } else {
    // Skeleton or failure surface
    if (slot.failed || slot.unavailable || thumbFailed) {
      p.setPen(QPen(pal.tileBorder, 1.0));
      p.setBrush(pal.skeletonFailed);
      p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
      const bool retryable = (slot.failed && !slot.post.has_value()) || thumbFailed;
      const qreal minDim = std::min(r.width(), r.height());
      if (minDim >= 14.0) {
        const qreal icon = std::min(minDim * 0.6, std::clamp(minDim * 0.18, 16.0, 26.0));
        const bool caption = r.height() >= icon + 40 && r.width() >= 90;
        const QPointF c = r.center() - QPointF(0, caption ? 9 : 0);
        Theme::drawIcon(p, retryable ? QStringLiteral("refresh") : QStringLiteral("eyeOff"),
                        QRectF(c.x() - icon / 2, c.y() - icon / 2, icon, icon), pal.muted);
        if (caption) {
          p.setFont(Theme::font(12, QFont::Medium));
          p.setPen(pal.muted);
          p.drawText(QRectF(r.left(), c.y() + icon / 2 + 4, r.width(), 18), Qt::AlignHCenter | Qt::AlignTop,
                     retryable ? QStringLiteral("Click to retry") : QStringLiteral("Unavailable"));
        }
      }
    } else {
      QLinearGradient bg(r.topLeft(), r.bottomRight());
      bg.setColorAt(0.0, pal.skeletonA);
      bg.setColorAt(0.55, pal.skeletonB);
      bg.setColorAt(1.0, pal.skeletonA);
      p.setPen(QPen(pal.tileBorder, 1.0));
      p.setBrush(bg);
      p.drawRoundedRect(r.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
    }
  }

  // Bypassed blacklist warning highlight (posts that match paused blacklist or disabled rules).
  if (!slot.bypassedBlacklistRules.isEmpty() && r.width() > 4.0 && r.height() > 4.0) {
    p.setPen(Qt::NoPen);
    p.setBrush(pal.blacklistWarnTint);
    p.drawRoundedRect(r, radius, radius);

    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(pal.blacklistWarnRing, 2.0));
    p.drawRoundedRect(r.adjusted(1.0, 1.0, -1.0, -1.0), std::max(0.0, radius - 1.0), std::max(0.0, radius - 1.0));

    if (r.width() >= 30.0 && r.height() >= 30.0) {
      constexpr qreal kPad = 6.0;
      constexpr qreal kBadgeH = 22.0;
      const qreal maxBadgeW = std::max(22.0, r.width() - kPad * 2.0);
      QString label;
      if (r.width() >= 96.0) {
        const QString &first = slot.bypassedBlacklistRules.first();
        const int extra = slot.bypassedBlacklistRules.size() - 1;
        label = extra > 0 ? QStringLiteral("%1 +%2").arg(first).arg(extra) : first;
      } else if (r.width() >= 54.0 && slot.bypassedBlacklistRules.size() > 1) {
        label = QString::number(slot.bypassedBlacklistRules.size());
      }
      QFont badgeFont = Theme::font(10, QFont::DemiBold);
      QFontMetrics fm(badgeFont);
      qreal badgeW = 22.0;
      QString shownLabel;
      if (!label.isEmpty() && maxBadgeW > 34.0) {
        const int maxTextW = std::min(124, int(maxBadgeW) - 28);
        shownLabel = Theme::elided(badgeFont, label, maxTextW);
        badgeW = std::min(maxBadgeW, 24.0 + fm.horizontalAdvance(shownLabel) + 6.0);
      }
      const QRectF badge(r.left() + kPad, r.top() + kPad, badgeW, kBadgeH);
      p.setPen(QPen(pal.blacklistWarnRing, 1.0));
      p.setBrush(pal.blacklistBadgeBg);
      p.drawRoundedRect(badge, 6.5, 6.5);
      const qreal iconX = shownLabel.isEmpty() ? (badge.center().x() - 6.0) : (badge.left() + 6.0);
      Theme::drawIcon(p, QStringLiteral("eyeOff"), QRectF(iconX, badge.center().y() - 6.0, 12.0, 12.0), pal.blacklistBadgeFg);
      if (!shownLabel.isEmpty()) {
        p.setFont(badgeFont);
        p.setPen(pal.blacklistBadgeFg);
        p.drawText(QRectF(badge.left() + 21.0, badge.top(), badge.width() - 25.0, badge.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, shownLabel);
      }
    }
  }

  // Motion badge (video / gif / apng) — crisp high contrast in both dark & light themes!
  if (slot.post.has_value() && slot.post->isMotion() && r.width() >= 28.0 && r.height() >= 28.0) {
    const QRectF badge(r.right() - 28, r.bottom() - 28, 22, 22);
    p.setPen(Qt::NoPen);
    p.setBrush(pal.motionBadgeBg);
    p.drawRoundedRect(badge, 6.5, 6.5);
    p.setFont(Theme::font(10, QFont::Bold));
    p.setPen(pal.motionBadgeFg);
    p.drawText(badge.adjusted(1, 0, 0, 0), Qt::AlignCenter, QStringLiteral("▶"));
  }

  // Purple focus glow ring
  // `.post-tile.focused`: 3px inner outline, then 4px and 8px rings outside the tile.
  if (focused) {
    const QColor halo = pal.light ? QColor(117, 98, 217, 46) : QColor(130, 109, 255, 61);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(halo, 4.0));
    p.drawRoundedRect(r.adjusted(-6.0, -6.0, 6.0, 6.0), radius + 6.0, radius + 6.0);
    p.setPen(QPen(pal.focusGlow, 4.0));
    p.drawRoundedRect(r.adjusted(-2.0, -2.0, 2.0, 2.0), radius + 2.0, radius + 2.0);
    p.setPen(QPen(pal.focusRing, 3.0));
    p.drawRoundedRect(r.adjusted(1.5, 1.5, -1.5, -1.5), std::max(0.0, radius - 1.5), std::max(0.0, radius - 1.5));
  }

  p.restore();
}

void GalleryView::paintInitialSkeleton(QPainter &p) {
  const auto &pal = Theme::palette();
  static constexpr double kPreviewRatios[12] = {0.82, 1.32, 1.0, 0.72, 1.48, 0.9, 1.2, 0.78, 1.15, 0.85, 1.38, 0.95};
  std::vector<double> ratios(size_t(layout_.columns * 6));
  for (size_t i = 0; i < ratios.size(); ++i) ratios[i] = kPreviewRatios[i % 12];
  const auto skel = computeGridLayout(ratios, requestedColumns_, std::max(240.0, double(viewport()->width())), style_, 48.0, 16.0, 16.0);

  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  for (const auto &tp : skel.tiles) {
    if (tp.rect.top() > viewport()->height()) continue;
    QPainterPath path;
    path.addRoundedRect(tp.rect, skel.radius, skel.radius);
    p.save();
    p.setClipPath(path, Qt::IntersectClip);
    QLinearGradient bg(tp.rect.topLeft(), tp.rect.bottomRight());
    bg.setColorAt(0.0, pal.skeletonA);
    bg.setColorAt(0.55, pal.skeletonB);
    bg.setColorAt(1.0, pal.skeletonA);
    p.fillRect(tp.rect, bg);
    if (!scrolling_) {
      const qreal sx = tp.rect.left() + (shimmerPhase_ * 2.0 - 0.5) * tp.rect.width();
      QLinearGradient shim(sx - tp.rect.width() * 0.4, tp.rect.top(), sx + tp.rect.width() * 0.4, tp.rect.bottom());
      shim.setColorAt(0.0, Qt::transparent);
      shim.setColorAt(0.5, pal.skeletonShimmer);
      shim.setColorAt(1.0, Qt::transparent);
      p.fillRect(tp.rect, shim);
    }
    p.restore();
    p.setPen(QPen(pal.tileBorder, 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(tp.rect.adjusted(0.5, 0.5, -0.5, -0.5), skel.radius, skel.radius);
  }
  p.restore();
}

void GalleryView::paintScrollbar(QPainter &p) {
  const int maxScroll = verticalScrollBar()->maximum();
  if (maxScroll <= 0 || scrollbarOpacity_ <= 0.0) return;
  const int vh = viewport()->height();
  const int trackTop = 48;
  const int trackH = std::max(40, vh - 96);
  const qreal ratio = qreal(vh) / qreal(vh + maxScroll);
  const qreal thumbH = std::max<qreal>(28.0, trackH * ratio);
  const qreal t = qreal(verticalScrollBar()->value()) / qreal(maxScroll);
  const qreal y = trackTop + t * (trackH - thumbH);

  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setOpacity(scrollbarOpacity_);
  p.setPen(Qt::NoPen);
  p.setBrush(Theme::palette().scrollbarThumb);
  p.drawRoundedRect(QRectF(viewport()->width() - 9, y, 6, thumbH), 3.0, 3.0);
  p.restore();
}

void GalleryView::paintEvent(QPaintEvent *ev) {
  ++paintCount_;
  QPainter p(viewport());
  paintContents(p, ev->rect(), true);
  paintScrollbar(p);
}

void GalleryView::paintBackdrop(QPainter &p, const QRect &rect) {
  p.save();
  p.setClipRect(rect, Qt::IntersectClip);
  paintContents(p, rect, false);
  p.restore();
}

void GalleryView::paintContents(QPainter &p, const QRect &rect, bool countTiles) {
  p.setRenderHint(QPainter::Antialiasing, true);
  Theme::paintPage(p, rect, viewport()->mapTo(window(), QPoint(0, 0)), window() ? window()->size() : viewport()->size());

  if (slots_.isEmpty()) {
    if (countTiles) lastPaintedTiles_ = 0;
    if (loading_) {
      paintInitialSkeleton(p);
    } else if (!emptyMessage_.isEmpty()) {
      p.setFont(Theme::font(15, QFont::Medium));
      p.setPen(Theme::palette().muted);
      const int textW = std::max(120, viewport()->width() - 48);
      p.drawText(QRect(24, int(viewport()->height() * 0.38) - 10, textW, std::max(36, viewport()->height() / 2)),
                 Qt::AlignHCenter | Qt::AlignTop | Qt::TextWordWrap, emptyMessage_);
    }
    return;
  }

  const int scrollY = verticalScrollBar()->value();
  const int overscan = std::max(40, int(std::ceil(layout_.cellWidth * 0.04)) + 16);
  std::vector<int> vis;
  collectVisibleIndices(scrollY + rect.top(), rect.height(), vis, overscan);
  const QRectF dirtyRectF(rect);

  // Paint normal tiles first, then hovered/focused tile on top so scale & glow never get clipped by neighbors!
  const bool backdropMode = !countTiles;
  int topPassA = -1, topPassB = -1;
  int painted = 0;
  for (int idx : vis) {
    if (!backdropMode) {
      if (idx == hoveredIndex_) { topPassA = idx; continue; }
      if (idx == focusedIndex_) { topPassB = idx; continue; }
    }
    const QRectF r = layout_.tiles[size_t(idx)].rect.translated(0, -scrollY);
    if (!r.adjusted(-2, -2, 2, 2).intersects(dirtyRectF)) continue;
    paintTile(p, idx, r, layout_.radius, false, false, !backdropMode && idx == pressedIndex_, backdropMode);
    ++painted;
  }
  // Explicitly check hovered/focused tiles with their full hover+halo padding even if outside `vis`.
  if (!backdropMode && focusedIndex_ >= 0 && focusedIndex_ < int(layout_.tiles.size()) && focusedIndex_ != hoveredIndex_) {
    const QRect d = tileDirtyRect(focusedIndex_);
    if (!d.isEmpty() && d.intersects(rect)) topPassB = focusedIndex_;
  }
  if (!backdropMode && hoveredIndex_ >= 0 && hoveredIndex_ < int(layout_.tiles.size())) {
    const QRect d = tileDirtyRect(hoveredIndex_);
    if (!d.isEmpty() && d.intersects(rect)) topPassA = hoveredIndex_;
  }
  if (!backdropMode && topPassB >= 0 && topPassB != topPassA) {
    const QRectF r = layout_.tiles[size_t(topPassB)].rect.translated(0, -scrollY);
    paintTile(p, topPassB, r, layout_.radius, true, false, topPassB == pressedIndex_, false);
    ++painted;
  }
  if (!backdropMode && topPassA >= 0) {
    const QRectF r = layout_.tiles[size_t(topPassA)].rect.translated(0, -scrollY);
    paintTile(p, topPassA, r, layout_.radius, topPassA == focusedIndex_, true, topPassA == pressedIndex_, false);
    ++painted;
  }
  if (countTiles && rect.height() >= viewport()->height() - 4) {
    lastPaintedTiles_ = painted;
  }
}

void GalleryView::resizeEvent(QResizeEvent *ev) {
  QAbstractScrollArea::resizeEvent(ev);
  relayout(true);
}

void GalleryView::scrollContentsBy(int dx, int dy) {
  QAbstractScrollArea::scrollContentsBy(dx, dy);
  scrolling_ = true;
  scrollIdleTimer_.start();
  if (dy != 0) {
    scrollbarOpacity_ = 1.0;
    scrollbarFadeTimer_.stop();
    scrollbarHoldTimer_.start();
  }
  Theme::bumpBackdropGeneration();
  syncHoverUnderMouse();
  updateOverlayButtons();
  viewport()->update();
  scheduleDemandAndVisibility();
}

void GalleryView::mouseMoveEvent(QMouseEvent *ev) {
  const int hit = hitTest(ev->pos());
  if (hit != hoveredIndex_) {
    const int prev = hoveredIndex_;
    hoveredIndex_ = hit;
    viewport()->setCursor(hit >= 0 ? Qt::PointingHandCursor : Qt::ArrowCursor);
    const QRect d1 = tileDirtyRect(prev);
    const QRect d2 = tileDirtyRect(hit);
    if (!d1.isEmpty()) viewport()->update(d1);
    if (!d2.isEmpty()) viewport()->update(d2);
  }
}

void GalleryView::mousePressEvent(QMouseEvent *ev) {
  if (ev->button() == Qt::LeftButton) {
    pressedIndex_ = hitTest(ev->pos());
    if (pressedIndex_ >= 0) {
      const QRect d = tileDirtyRect(pressedIndex_);
      if (!d.isEmpty()) viewport()->update(d);
    }
  }
  QAbstractScrollArea::mousePressEvent(ev);
}

void GalleryView::mouseReleaseEvent(QMouseEvent *ev) {
  if (ev->button() == Qt::LeftButton) {
    const int released = hitTest(ev->pos());
    const int pressed = pressedIndex_;
    pressedIndex_ = -1;
    if (pressed >= 0) {
      const QRect d = tileDirtyRect(pressed);
      if (!d.isEmpty()) viewport()->update(d);
    }
    if (pressed >= 0 && pressed == released && pressed < slots_.size()) {
      const int prevFocused = focusedIndex_;
      const Slot &slot = slots_[pressed];
      focusedIndex_ = pressed;
      if (prevFocused != focusedIndex_) {
        const QRect dp = tileDirtyRect(prevFocused);
        if (!dp.isEmpty()) viewport()->update(dp);
      }
      emit focusedPostChanged(slot.id);
      if (slot.failed && !slot.post.has_value()) {
        emit pageRetryRequested(slot.pageIndex);
      } else if (slot.post.has_value()) {
        if (thumbs_ && thumbs_->isFailed(slot.id)) {
          thumbs_->retryPost(slot.id);
          scheduleDemandAndVisibility();
        }
        emit postActivated(slot.id);
      }
    }
  }
  QAbstractScrollArea::mouseReleaseEvent(ev);
}

void GalleryView::leaveEvent(QEvent *ev) {
  if (hoveredIndex_ != -1) {
    const int prev = hoveredIndex_;
    hoveredIndex_ = -1;
    const QRect d = tileDirtyRect(prev);
    if (!d.isEmpty()) viewport()->update(d);
  }
  viewport()->setCursor(Qt::ArrowCursor);
  QAbstractScrollArea::leaveEvent(ev);
}

void GalleryView::showEvent(QShowEvent *ev) {
  QAbstractScrollArea::showEvent(ev);
  Theme::bumpBackdropGeneration();
  syncShimmerTimer();
}

void GalleryView::hideEvent(QHideEvent *ev) {
  QAbstractScrollArea::hideEvent(ev);
  hoveredIndex_ = -1;
  pressedIndex_ = -1;
  viewport()->setCursor(Qt::ArrowCursor);
  Theme::bumpBackdropGeneration();
  syncShimmerTimer();
}

void GalleryView::keyPressEvent(QKeyEvent *ev) {
  // Strip Qt::KeypadModifier: macOS Cocoa QPA sets it on every arrow key and Numpad Enter!
  if ((ev->modifiers() & ~Qt::KeypadModifier) != Qt::NoModifier) {
    QAbstractScrollArea::keyPressEvent(ev);
    return;
  }
  switch (ev->key()) {
    case Qt::Key_Left: moveFocus(-1, 0); ev->accept(); return;
    case Qt::Key_Right: moveFocus(1, 0); ev->accept(); return;
    case Qt::Key_Up: moveFocus(0, -1); ev->accept(); return;
    case Qt::Key_Down: moveFocus(0, 1); ev->accept(); return;
    case Qt::Key_PageDown: {
      if (!slots_.isEmpty()) {
        const int rowsPerPage = std::max(1, int(viewport()->height() / std::max(60.0, layout_.cellWidth + layout_.gap)));
        moveFocus(0, rowsPerPage, true);
        ev->accept();
        return;
      }
      break;
    }
    case Qt::Key_PageUp: {
      if (!slots_.isEmpty()) {
        const int rowsPerPage = std::max(1, int(viewport()->height() / std::max(60.0, layout_.cellWidth + layout_.gap)));
        moveFocus(0, -rowsPerPage, true);
        ev->accept();
        return;
      }
      break;
    }
    case Qt::Key_Home:
      if (!slots_.isEmpty()) {
        scrollToTop();
        ev->accept();
        return;
      }
      break;
    case Qt::Key_End:
      if (!slots_.isEmpty()) {
        scrollToPost(slots_.last().id, false);
        ev->accept();
        return;
      }
      break;
    case Qt::Key_Return:
    case Qt::Key_Enter:
    case Qt::Key_Space:
      if (ev->isAutoRepeat()) {
        ev->accept();
        return;
      }
      if (!slots_.isEmpty()) {
        if (focusedIndex_ < 0 || focusedIndex_ >= slots_.size()) {
          std::vector<int> vis;
          collectVisibleIndices(verticalScrollBar()->value(), viewport()->height(), vis, 0);
          focusedIndex_ = vis.empty() ? 0 : vis.front();
          emit focusedPostChanged(slots_[focusedIndex_].id);
          const QRect df = tileDirtyRect(focusedIndex_);
          if (!df.isEmpty()) viewport()->update(df);
        }
        const Slot &slot = slots_[focusedIndex_];
        if (slot.failed && !slot.post.has_value()) {
          emit pageRetryRequested(slot.pageIndex);
          ev->accept();
          return;
        }
        if (slot.post.has_value()) {
          if (thumbs_ && thumbs_->isFailed(slot.id)) {
            thumbs_->retryPost(slot.id);
            const QRect dr = tileDirtyRect(focusedIndex_);
            if (!dr.isEmpty()) viewport()->update(dr);
            scheduleDemandAndVisibility();
          }
          emit postActivated(slot.id);
          ev->accept();
          return;
        }
      }
      break;
    default:
      break;
  }
  QAbstractScrollArea::keyPressEvent(ev);
}

void GalleryView::setBlacklistPaused(bool paused) {
  blacklistPaused_ = paused;
}

bool GalleryView::viewportEvent(QEvent *ev) {
  if (ev->type() == QEvent::ToolTip) {
    auto *he = static_cast<QHelpEvent *>(ev);
    const int idx = hitTest(he->pos());
    if (idx >= 0 && idx < slots_.size() && !slots_[idx].bypassedBlacklistRules.isEmpty()) {
      const QString prefix = blacklistPaused_
                                 ? QStringLiteral("Blacklist paused — matched: ")
                                 : QStringLiteral("Disabled blacklist — matched: ");
      const QString joined = slots_[idx].bypassedBlacklistRules.join(QStringLiteral(", "));
      const int scrollY = verticalScrollBar()->value();
      const QRect tileVpRect = layout_.tiles[size_t(idx)].rect.translated(0, -scrollY).toAlignedRect();
      QToolTip::showText(he->globalPos(), prefix + joined, viewport(), tileVpRect);
      ev->accept();
      return true;
    }
    QToolTip::hideText();
    ev->ignore();
    return true;
  }
  return QAbstractScrollArea::viewportEvent(ev);
}

void GalleryView::wheelEvent(QWheelEvent *ev) {
  const int dy = ev->pixelDelta().y() != 0 ? ev->pixelDelta().y() : (ev->angleDelta().y() * 2 / 3);
  if (dy != 0) {
    verticalScrollBar()->setValue(std::clamp(verticalScrollBar()->value() - dy, 0, verticalScrollBar()->maximum()));
    ev->accept();
    return;
  }
  QAbstractScrollArea::wheelEvent(ev);
}

}  // namespace libfurry
