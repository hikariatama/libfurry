#pragma once

#include "types.h"
#include <QColor>
#include <QEasingCurve>
#include <QFont>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QRect>
#include <QString>
#include <functional>

class QWidget;

namespace libfurry::Theme {

// Visual tokens cloned faithfully from libfurry's dark & light themes,
// with fixed contrast in light theme for alert banners, motion badges, and retry buttons.
struct Palette {
  bool light = false;
  QColor bg;
  QColor text;
  QColor muted;
  QColor placeholder;
  QColor glassFill;
  QColor glassBorder;
  QColor glassInnerHighlight;
  QColor glassShadow;
  QColor popoverFill;
  QColor hoverFill;
  QColor activeFill;
  QColor separator;
  QColor accent;
  QColor accentFill;
  QColor accentBorder;
  QColor focusRing;
  QColor focusGlow;
  QColor tileBg;
  QColor tileBorder;
  QColor skeletonA;
  QColor skeletonB;
  QColor skeletonShimmer;
  QColor skeletonFailed;
  QColor viewerBackdrop;
  QColor motionBadgeBg;
  QColor motionBadgeFg;
  QColor blacklistWarnRing;
  QColor blacklistWarnTint;
  QColor blacklistBadgeBg;
  QColor blacklistBadgeFg;
  QColor issueText;
  QColor inputBg;
  QColor inputBorder;
  QColor kbdBg;
  QColor kbdFg;
  QColor scrollbarThumb;
  QColor tagText;
  QColor tagHover;
  QColor tagToggle;
  QColor tagToggleActive;
  QColor iconTint;
};

void setMode(ThemeMode mode);
ThemeMode mode();
bool isLight();
const Palette &palette();

void applyApplicationFont();
void applyApplicationStyle();
QFont font(int pixelSize = 12, QFont::Weight weight = QFont::Normal);
// Fractional CSS pixel sizes such as 11.5px.
QFont fontPx(qreal px, QFont::Weight weight = QFont::Normal);
QFont kbdFont();
QString elided(const QFont &font, const QString &text, int width);

// Paints the tiled bg.png carpet at 128px logical width (dark #202020 or light radial gradient + subtle multiply tile).
void paintPage(QPainter &painter, const QRect &rect, const QPoint &windowOffset, const QSize &canvasSize = {});

// Draws a rounded frosted-glass pill/panel surface with border, inner highlight, and drop shadow.
void drawGlassSurface(QPainter &painter, const QRectF &rect, qreal radius, bool opaquePopover = false);

// CSS `backdrop-filter: blur(20px)` for floating glass over the gallery. The painter callback draws
// whatever lies under `windowRect` (window coordinates) and returns false when nothing should be blurred.
using BackdropPainter = std::function<bool(QPainter &painter, const QRect &windowRect)>;
void setBackdropPainter(BackdropPainter painter);
void bumpBackdropGeneration();
void drawGlassBackdrop(QPainter &painter, const QWidget *widget, const QRectF &rect, qreal radius);

// Fast box-blurred frosted backdrop copy of a widget region (inspired by room237's Theme::frostedCopy).
QImage blurred(QImage image, qreal radius);
QPixmap frostedCopy(QWidget *source, const QRect &rect, int radius = 14);

// Cached tinted PNG icon from :/icons/<name>.png and pre-rendered logo from :/libfurry-logo.png.
QPixmap icon(const QString &name, int size, const QColor &tint, qreal dpr);
void drawIcon(QPainter &painter, const QString &name, const QRectF &rect, const QColor &tint, qreal opacity = 1.0);
QPixmap logo(int width, int height, bool light, qreal dpr);

int motionMs(int ms);
QEasingCurve springOut();
QColor mix(const QColor &a, const QColor &b, qreal t);

}  // namespace libfurry::Theme
