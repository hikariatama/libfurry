#include "theme.h"
#include "platform.h"

#include <QApplication>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHash>
#include <QPainterPath>
#include <QRadialGradient>
#include <QStyleFactory>
#include <QWidget>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <vector>

namespace libfurry::Theme {

static ThemeMode gMode = ThemeMode::System;

static Palette makeDarkPalette() {
  Palette p;
  p.light = false;
  p.bg = QColor(0x20, 0x20, 0x20);
  p.text = QColor(0xf1, 0xee, 0xee);
  p.muted = QColor(0x8d, 0x87, 0x8b);
  p.placeholder = QColor(0x81, 0x7d, 0x80);
  p.glassFill = QColor(32, 32, 32, 184);
  p.glassBorder = QColor(255, 255, 255, 28);
  p.glassInnerHighlight = QColor(255, 255, 255, 14);
  p.glassShadow = QColor(0, 0, 0, 72);
  p.popoverFill = QColor(29, 28, 31, 246);
  p.hoverFill = QColor(255, 255, 255, 26);
  p.activeFill = QColor(255, 255, 255, 36);
  p.separator = QColor(255, 255, 255, 32);
  p.accent = QColor(0x9b, 0x94, 0xed);
  p.accentFill = QColor(146, 139, 246, 72);
  p.accentBorder = QColor(166, 157, 255, 122);
  p.focusRing = QColor(0xd7, 0xd0, 0xff);
  p.focusGlow = QColor(154, 143, 255, 230);
  p.tileBg = QColor(32, 32, 32, 108);
  p.tileBorder = QColor(255, 255, 255, 26);
  p.skeletonA = QColor(0x29, 0x27, 0x29);
  p.skeletonB = QColor(0x34, 0x31, 0x35);
  p.skeletonShimmer = QColor(255, 255, 255, 24);
  p.skeletonFailed = QColor(32, 32, 32, 166);
  // rgba(12,11,12,.96) over an 18px blur: the blurred grid only shifts the tone, so paint it opaque.
  p.viewerBackdrop = QColor(13, 12, 13);
  p.motionBadgeBg = QColor(0x1a, 0x18, 0x18, 195);
  p.motionBadgeFg = QColor(0xf1, 0xee, 0xee);
  p.blacklistWarnRing = QColor(0xf5, 0x9e, 0x0b, 235);
  p.blacklistWarnTint = QColor(0xf5, 0x9e, 0x0b, 28);
  p.blacklistBadgeBg = QColor(0x22, 0x16, 0x06, 218);
  p.blacklistBadgeFg = QColor(0xfb, 0xbf, 0x24);
  p.issueText = QColor(0xe7, 0xb6, 0xb6);
  p.inputBg = QColor(0x28, 0x26, 0x28);
  p.inputBorder = QColor(255, 255, 255, 30);
  p.kbdBg = QColor(0x21, 0x21, 0x21);
  p.kbdFg = QColor(0xff, 0xff, 0xff);
  p.scrollbarThumb = QColor(0x4b, 0x48, 0x4a, 200);
  p.tagText = QColor(0xdd, 0xd7, 0xea);
  p.tagHover = QColor(0xa9, 0xa1, 0xff);
  p.tagToggle = QColor(255, 255, 255, 22);
  p.tagToggleActive = QColor(0x67, 0x4c, 0x5a);
  p.iconTint = QColor(0xf4, 0xf1, 0xf1, 220);
  return p;
}

static Palette makeLightPalette() {
  Palette p;
  p.light = true;
  p.bg = QColor(0xef, 0xed, 0xf0);
  p.text = QColor(0x28, 0x25, 0x2a);
  p.muted = QColor(0x6f, 0x68, 0x72);
  p.placeholder = QColor(0x8e, 0x89, 0x90);
  p.glassFill = QColor(250, 248, 251, 232);
  p.glassBorder = QColor(63, 48, 65, 36);
  p.glassInnerHighlight = QColor(255, 255, 255, 215);
  p.glassShadow = QColor(58, 42, 64, 34);
  p.popoverFill = QColor(250, 248, 251, 248);
  p.hoverFill = QColor(42, 30, 44, 20);
  p.activeFill = QColor(42, 30, 44, 32);
  p.separator = QColor(55, 44, 57, 38);
  p.accent = QColor(0x76, 0x68, 0xbf);
  p.accentFill = QColor(118, 104, 191, 46);
  p.accentBorder = QColor(118, 104, 191, 105);
  p.focusRing = QColor(0x72, 0x5f, 0xc9);
  p.focusGlow = QColor(117, 98, 217, 210);
  p.tileBg = QColor(255, 255, 255, 118);
  p.tileBorder = QColor(56, 43, 58, 34);
  p.skeletonA = QColor(0xd9, 0xd6, 0xdc);
  p.skeletonB = QColor(0xeb, 0xe8, 0xed);
  p.skeletonShimmer = QColor(255, 255, 255, 96);
  p.skeletonFailed = QColor(0xe5, 0xe2, 0xe7);
  p.viewerBackdrop = QColor(233, 230, 235);
  // Fixed UX bug #25: high-contrast light-theme motion badge & error text!
  p.motionBadgeBg = QColor(26, 24, 28, 205);
  p.motionBadgeFg = QColor(255, 255, 255);
  p.blacklistWarnRing = QColor(0xd9, 0x77, 0x06, 235);
  p.blacklistWarnTint = QColor(0xd9, 0x77, 0x06, 24);
  p.blacklistBadgeBg = QColor(0x2b, 0x1a, 0x06, 218);
  p.blacklistBadgeFg = QColor(0xfb, 0xbf, 0x24);
  p.issueText = QColor(0xa6, 0x2b, 0x35);
  p.inputBg = QColor(0xf8, 0xf6, 0xf9);
  p.inputBorder = QColor(55, 44, 57, 42);
  p.kbdBg = QColor(0x3b, 0x38, 0x40);
  p.kbdFg = QColor(0xff, 0xff, 0xff);
  p.scrollbarThumb = QColor(0xaa, 0xa3, 0xac, 200);
  p.tagText = QColor(0x4b, 0x42, 0x5e);
  p.tagHover = QColor(0x6d, 0x56, 0xb8);
  p.tagToggle = QColor(0xe7, 0xe2, 0xe9);
  p.tagToggleActive = QColor(0xcb, 0xb5, 0xc3);
  p.iconTint = QColor(0x28, 0x25, 0x2a, 196);
  return p;
}

void setMode(ThemeMode mode) { gMode = mode; }
ThemeMode mode() { return gMode; }

bool isLight() {
  if (gMode == ThemeMode::Light) return true;
  if (gMode == ThemeMode::Dark) return false;
  return Platform::systemPrefersLightTheme();
}

const Palette &palette() {
  static const Palette kDark = makeDarkPalette();
  static const Palette kLight = makeLightPalette();
  return isLight() ? kLight : kDark;
}

void applyApplicationFont() {
  QFont f = QApplication::font();
#ifdef Q_OS_MACOS
  f.setFamily(QStringLiteral(".AppleSystemUIFont"));
#elif defined(Q_OS_WIN)
  f.setFamily(QStringLiteral("Segoe UI"));
#endif
  f.setPixelSize(12);
  f.setStyleStrategy(QFont::PreferAntialias);
  QApplication::setFont(f);
}

void applyApplicationStyle() {
  if (QStyle *fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
    QApplication::setStyle(fusion);
  }
}

QFont font(int pixelSize, QFont::Weight weight) {
  QFont f = QApplication::font();
  f.setPixelSize(pixelSize);
  f.setWeight(weight);
  return f;
}

QFont fontPx(qreal px, QFont::Weight weight) {
  QFont f = QApplication::font();
  const QScreen *screen = QGuiApplication::primaryScreen();
  const qreal dpi = screen ? screen->logicalDotsPerInchY() : 72.0;
  f.setPointSizeF(px * 72.0 / (dpi > 0 ? dpi : 72.0));
  f.setWeight(weight);
  return f;
}

QFont kbdFont() {
  return font(11);
}

QString elided(const QFont &f, const QString &text, int width) {
  if (width <= 0) return {};
  return QFontMetrics(f).elidedText(text, Qt::ElideRight, width);
}

static QHash<int, QPixmap> &carpetCache() {
  static QHash<int, QPixmap> cache;
  return cache;
}

struct IconCacheKey {
  QString name;
  int size;
  QRgb tint;
  int dpr100;
  bool operator==(const IconCacheKey &o) const {
    return size == o.size && tint == o.tint && dpr100 == o.dpr100 && name == o.name;
  }
};

static size_t qHash(const IconCacheKey &k, size_t seed = 0) {
  return qHashMulti(seed, k.name, k.size, k.tint, k.dpr100);
}

static QHash<IconCacheKey, QPixmap> &iconCache() {
  static QHash<IconCacheKey, QPixmap> cache;
  return cache;
}

static QHash<QString, QPixmap> &logoCache() {
  static QHash<QString, QPixmap> cache;
  return cache;
}

static bool gPixmapCleanupRegistered = false;

static void registerPixmapCacheCleanupOnce() {
  if (gPixmapCleanupRegistered) return;
  gPixmapCleanupRegistered = true;
  qAddPostRoutine([]() {
    carpetCache().clear();
    iconCache().clear();
    logoCache().clear();
    gPixmapCleanupRegistered = false;
  });
}

static QPixmap tiledCarpet(qreal dpr) {
  registerPixmapCacheCleanupOnce();
  auto &cache = carpetCache();
  const int key = qRound(dpr * 100.0);
  if (auto it = cache.constFind(key); it != cache.constEnd()) return *it;
  QImage raw(QStringLiteral(":/bg.png"));
  if (raw.isNull()) return {};
  const int targetW = qMax(1, qRound(128.0 * dpr));
  const int targetH = qMax(1, qRound(double(raw.height()) * targetW / double(raw.width())));
  QPixmap pm = QPixmap::fromImage(raw.scaled(targetW, targetH, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
  pm.setDevicePixelRatio(dpr);
  cache.insert(key, pm);
  return pm;
}

void paintPage(QPainter &painter, const QRect &rect, const QPoint &windowOffset, const QSize &canvasSize) {
  const Palette &pal = palette();
  const qreal dpr = painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
  if (pal.light) {
    // Anchor gradient to the full logical canvas size so partial repaints & Retina 2x never shift/seam!
    const qreal fullW = canvasSize.isValid() && !canvasSize.isEmpty() ? qreal(canvasSize.width()) : qreal(rect.width());
    const qreal fullH = canvasSize.isValid() && !canvasSize.isEmpty() ? qreal(canvasSize.height()) : qreal(rect.height());
    QRadialGradient grad(fullW * 0.5 - windowOffset.x(), -fullH * 0.3 - windowOffset.y(), std::max(fullW, fullH) * 1.2);
    grad.setColorAt(0.0, QColor(0xfa, 0xf8, 0xfb));
    grad.setColorAt(0.58, QColor(0xef, 0xed, 0xf0));
    grad.setColorAt(1.0, QColor(0xe9, 0xe7, 0xeb));
    painter.fillRect(rect, grad);
  } else {
    painter.fillRect(rect, pal.bg);
  }

  const QPixmap tile = tiledCarpet(dpr);
  if (!tile.isNull()) {
    painter.save();
    if (pal.light) {
      painter.setOpacity(0.055);
      painter.setCompositionMode(QPainter::CompositionMode_Multiply);
    }
    const QPoint origin(-windowOffset.x(), -windowOffset.y());
    painter.drawTiledPixmap(rect, tile, QPoint(rect.left() - origin.x(), rect.top() - origin.y()));
    painter.restore();
  }
}

void drawGlassSurface(QPainter &painter, const QRectF &rect, qreal radius, bool opaquePopover) {
  const Palette &pal = palette();
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);

  QPainterPath path;
  path.addRoundedRect(rect, radius, radius);
  painter.fillPath(path, opaquePopover ? pal.popoverFill : pal.glassFill);

  // Subtle top inner highlight (inset 0 1px) — use save/restore + IntersectClip so caller clips stay intact.
  painter.save();
  painter.setClipPath(path, Qt::IntersectClip);
  painter.setPen(QPen(pal.glassInnerHighlight, 1.0));
  painter.drawLine(QPointF(rect.left() + radius * 0.4, rect.top() + 1.0),
                   QPointF(rect.right() - radius * 0.4, rect.top() + 1.0));
  painter.restore();

  // Crisp 1px border
  painter.setPen(QPen(pal.glassBorder, 1.0));
  painter.setBrush(Qt::NoBrush);
  painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), radius, radius);
  painter.restore();
}

// Fast 3-pass separable box blur (O(N) regardless of radius).
QImage blurred(QImage image, qreal radius) {
  if (image.isNull() || !std::isfinite(radius) || radius < 1.0) return image;
  QImage src = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  const int w = src.width();
  const int h = src.height();
  if (w < 2 || h < 2) return src;
  const int r = int(std::round(std::clamp(radius, qreal(1.0), qreal(24.0))));
  const int span = 2 * r + 1;
  // Exact 20-bit rounded fixed-point reciprocal: zero color/alpha drift across all radii 1..24.
  const uint32_t invSpan = uint32_t(((1u << 20) + uint32_t(span / 2)) / uint32_t(span));
  constexpr uint32_t kHalf = 1u << 19;
  QImage tmp(w, h, QImage::Format_ARGB32_Premultiplied);
  if (tmp.isNull()) return src;

  for (int pass = 0; pass < 2; ++pass) {
    // Horizontal
    for (int y = 0; y < h; ++y) {
      const QRgb *in = reinterpret_cast<const QRgb *>(src.constScanLine(y));
      QRgb *out = reinterpret_cast<QRgb *>(tmp.scanLine(y));
      uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
      for (int i = -r; i <= r; ++i) {
        const QRgb px = in[std::clamp(i, 0, w - 1)];
        sa += qAlpha(px); sr += qRed(px); sg += qGreen(px); sb += qBlue(px);
      }
      for (int x = 0; x < w; ++x) {
        out[x] = qRgba((sr * invSpan + kHalf) >> 20, (sg * invSpan + kHalf) >> 20,
                       (sb * invSpan + kHalf) >> 20, (sa * invSpan + kHalf) >> 20);
        const QRgb add = in[std::min(x + r + 1, w - 1)];
        const QRgb sub = in[std::max(x - r, 0)];
        sa += uint32_t(qAlpha(add)) - uint32_t(qAlpha(sub));
        sr += uint32_t(qRed(add)) - uint32_t(qRed(sub));
        sg += uint32_t(qGreen(add)) - uint32_t(qGreen(sub));
        sb += uint32_t(qBlue(add)) - uint32_t(qBlue(sub));
      }
    }
    // Vertical (row-major scan using fixed stride for better L1 cache locality)
    const int tmpStride = int(tmp.bytesPerLine() / sizeof(QRgb));
    const int srcStride = int(src.bytesPerLine() / sizeof(QRgb));
    const QRgb *tmpBase = reinterpret_cast<const QRgb *>(tmp.constBits());
    QRgb *srcBase = reinterpret_cast<QRgb *>(src.bits());
    for (int x = 0; x < w; ++x) {
      uint32_t sa = 0, sr = 0, sg = 0, sb = 0;
      for (int i = -r; i <= r; ++i) {
        const QRgb px = tmpBase[std::clamp(i, 0, h - 1) * tmpStride + x];
        sa += qAlpha(px); sr += qRed(px); sg += qGreen(px); sb += qBlue(px);
      }
      for (int y = 0; y < h; ++y) {
        srcBase[y * srcStride + x] = qRgba((sr * invSpan + kHalf) >> 20, (sg * invSpan + kHalf) >> 20,
                                           (sb * invSpan + kHalf) >> 20, (sa * invSpan + kHalf) >> 20);
        const QRgb add = tmpBase[std::min(y + r + 1, h - 1) * tmpStride + x];
        const QRgb sub = tmpBase[std::max(y - r, 0) * tmpStride + x];
        sa += uint32_t(qAlpha(add)) - uint32_t(qAlpha(sub));
        sr += uint32_t(qRed(add)) - uint32_t(qRed(sub));
        sg += uint32_t(qGreen(add)) - uint32_t(qGreen(sub));
        sb += uint32_t(qBlue(add)) - uint32_t(qBlue(sub));
      }
    }
  }
  return src;
}

static BackdropPainter &backdropPainter() {
  static BackdropPainter painter;
  return painter;
}

static quint64 gBackdropGen = 1;

struct BackdropCacheKey {
  QRect windowRect;
  bool light = false;
  bool operator==(const BackdropCacheKey &o) const {
    return windowRect == o.windowRect && light == o.light;
  }
};

struct BackdropCacheEntry {
  BackdropCacheKey key;
  quint64 gen = 0;
  QImage blurredImg;
};

static std::vector<BackdropCacheEntry> &backdropCache() {
  static std::vector<BackdropCacheEntry> cache;
  return cache;
}

void setBackdropPainter(BackdropPainter painter) {
  backdropPainter() = std::move(painter);
  bumpBackdropGeneration();
}

void bumpBackdropGeneration() {
  ++gBackdropGen;
  backdropCache().clear();
}

void drawGlassBackdrop(QPainter &painter, const QWidget *widget, const QRectF &rect, qreal radius) {
  const BackdropPainter &source = backdropPainter();
  if (!source || !widget || rect.isEmpty()) return;
  // Blur at quarter resolution: sigma 20px becomes 5px, a two-pass box blur of radius 6.
  constexpr qreal kScale = 0.25;
  constexpr int kPad = 24;
  const QRect local = rect.toAlignedRect();
  const QRect windowRect = QRect(widget->mapTo(widget->window(), local.topLeft()), local.size()).adjusted(-kPad, -kPad, kPad, kPad);
  const BackdropCacheKey key{windowRect, isLight()};

  QImage img;
  auto &cache = backdropCache();
  bool found = false;
  for (const auto &entry : cache) {
    if (entry.gen == gBackdropGen && entry.key == key) {
      img = entry.blurredImg;
      found = true;
      break;
    }
  }
  if (!found) {
    img = QImage(std::max(1, qCeil(windowRect.width() * kScale)), std::max(1, qCeil(windowRect.height() * kScale)),
                 QImage::Format_ARGB32_Premultiplied);
    if (img.isNull()) return;
    img.fill(palette().bg);
    bool drawn = false;
    {
      QPainter ip(&img);
      ip.scale(kScale, kScale);
      ip.translate(-windowRect.topLeft());
      drawn = source(ip, windowRect);
    }
    if (!drawn) {
      // Cache negative sentinel for this generation so ViewerOverlay repaints don't reallocate QImage per frame.
      if (cache.size() >= 16) cache.erase(cache.begin());
      cache.push_back({key, gBackdropGen, {}});
      return;
    }
    img = blurred(std::move(img), 6);
    if (cache.size() >= 16) cache.erase(cache.begin());
    cache.push_back({key, gBackdropGen, img});
  }
  if (img.isNull()) return;
  painter.save();
  painter.setRenderHint(QPainter::Antialiasing, true);
  painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
  QPainterPath clip;
  clip.addRoundedRect(rect, radius, radius);
  painter.setClipPath(clip, Qt::IntersectClip);
  const QRectF srcRect(0.0, 0.0, windowRect.width() * kScale, windowRect.height() * kScale);
  painter.drawImage(QRectF(local.left() - kPad, local.top() - kPad, windowRect.width(), windowRect.height()), img, srcRect);
  painter.restore();
}

QPixmap frostedCopy(QWidget *source, const QRect &rect, int radius) {
  if (!source || rect.isEmpty()) return {};
  QPixmap grab = source->grab(rect);
  if (grab.isNull()) return {};
  const qreal dpr = grab.devicePixelRatio() > 0 ? grab.devicePixelRatio() : 1.0;
  // Downscale 2x before blur for 4x speed and smoother frosted look; scale radius by DPR for consistent logical blur.
  const QSize half(std::max(2, grab.width() / 2), std::max(2, grab.height() / 2));
  QImage small = grab.toImage().scaled(half, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
  QImage bl = blurred(std::move(small), std::max<qreal>(2.0, radius * dpr * 0.5));
  QPixmap out = QPixmap::fromImage(bl.scaled(grab.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
  out.setDevicePixelRatio(dpr);
  return out;
}

QPixmap icon(const QString &name, int size, const QColor &tint, qreal dpr) {
  registerPixmapCacheCleanupOnce();
  auto &cache = iconCache();
  const IconCacheKey key{name, size, tint.rgba(), qRound(dpr * 100)};
  if (auto it = cache.constFind(key); it != cache.constEnd()) return *it;

  QImage src(QStringLiteral(":/icons/%1.png").arg(name));
  if (src.isNull()) return {};
  const int px = std::max(1, qRound(size * dpr));
  QImage scaled = src.scaled(px, px, Qt::KeepAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32_Premultiplied);
  QImage tinted(px, px, QImage::Format_ARGB32_Premultiplied);
  tinted.fill(Qt::transparent);
  {
    QPainter p(&tinted);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const int ox = (px - scaled.width()) / 2;
    const int oy = (px - scaled.height()) / 2;
    p.drawImage(ox, oy, scaled);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(tinted.rect(), tint);
  }
  QPixmap pm = QPixmap::fromImage(tinted);
  pm.setDevicePixelRatio(dpr);
  if (cache.size() > 512) cache.clear();
  cache.insert(key, pm);
  return pm;
}

void drawIcon(QPainter &painter, const QString &name, const QRectF &rect, const QColor &tint, qreal opacity) {
  const qreal dpr = painter.device() ? painter.device()->devicePixelRatioF() : 1.0;
  const int sz = std::max(1, qRound(std::min(rect.width(), rect.height())));
  const QPixmap pm = icon(name, sz, tint, dpr);
  if (pm.isNull()) return;
  painter.save();
  if (opacity < 1.0) painter.setOpacity(painter.opacity() * opacity);
  const QPointF pos(rect.center().x() - sz * 0.5, rect.center().y() - sz * 0.5);
  painter.drawPixmap(pos, pm);
  painter.restore();
}

QPixmap logo(int width, int height, bool light, qreal dpr) {
  registerPixmapCacheCleanupOnce();
  auto &cache = logoCache();
  const QString key = QStringLiteral("%1x%2:%3:%4").arg(width).arg(height).arg(light ? 1 : 0).arg(qRound(dpr * 100));
  if (auto it = cache.constFind(key); it != cache.constEnd()) return *it;

  static const QImage src(QStringLiteral(":/libfurry-logo.png"));
  if (src.isNull()) return {};
  const int pw = std::max(1, qRound(width * dpr));
  const int ph = std::max(1, qRound(height * dpr));
  QImage img = src.scaled(pw, ph, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                   .convertToFormat(QImage::Format_ARGB32_Premultiplied);
  if (light) {
    QPainter p(&img);
    p.setCompositionMode(QPainter::CompositionMode_SourceIn);
    p.fillRect(img.rect(), QColor(0x28, 0x25, 0x2a));
  }
  QPixmap pm = QPixmap::fromImage(img);
  pm.setDevicePixelRatio(dpr);
  cache.insert(key, pm);
  return pm;
}

int motionMs(int ms) {
  return Platform::reduceMotionEnabled() ? 0 : ms;
}

QEasingCurve springOut() {
  QEasingCurve c(QEasingCurve::OutBack);
  c.setOvershoot(1.15);
  return c;
}

QColor mix(const QColor &a, const QColor &b, qreal t) {
  const qreal u = 1.0 - t;
  return QColor::fromRgbF(a.redF() * u + b.redF() * t,
                          a.greenF() * u + b.greenF() * t,
                          a.blueF() * u + b.blueF() * t,
                          a.alphaF() * u + b.alphaF() * t);
}

}  // namespace libfurry::Theme
