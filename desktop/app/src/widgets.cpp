#include "widgets.h"

#include <QApplication>
#include <QFontMetrics>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QScrollBar>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

namespace libfurry {

namespace {
QColor scaledAlpha(QColor c, qreal t) {
  c.setAlphaF(c.alphaF() * std::clamp(t, 0.0, 1.0));
  return c;
}
}  // namespace

// --- HoverFade ---

HoverFade::HoverFade(QWidget *widget, int durationMs) : QObject(nullptr), widget_(widget), durationMs_(durationMs) {
  anim_.setEasingCurve(QEasingCurve::OutCubic);
  QObject::connect(&anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
    value_ = v.toReal();
    if (widget_) widget_->update();
  });
  if (widget_) widget_->installEventFilter(this);
}

HoverFade::~HoverFade() {
  anim_.stop();
  if (widget_) widget_->removeEventFilter(this);
}

bool HoverFade::eventFilter(QObject *obj, QEvent *ev) {
  if (widget_ && obj == widget_) {
    if (ev->type() == QEvent::Hide ||
        (ev->type() == QEvent::EnabledChange && !widget_->isEnabled())) {
      anim_.stop();
      if (value_ != 0.0) {
        value_ = 0.0;
        widget_->update();
      }
    }
  }
  return QObject::eventFilter(obj, ev);
}

void HoverFade::setTarget(bool hovered) {
  if (!widget_) return;
  const qreal end = (hovered && widget_->isEnabled()) ? 1.0 : 0.0;
  const int ms = Theme::motionMs(end > 0.0 ? durationMs_ : durationMs_ + 60);
  anim_.stop();
  if (qFuzzyCompare(value_ + 1.0, end + 1.0)) {
    value_ = end;
    return;
  }
  if (ms <= 0 || !widget_->isVisible()) {
    value_ = end;
    widget_->update();
    return;
  }
  anim_.setDuration(ms);
  anim_.setStartValue(value_);
  anim_.setEndValue(end);
  anim_.start();
}

// --- IconButton ---

IconButton::IconButton(const QString &iconName, int buttonSize, int iconSize, QWidget *parent)
    : QAbstractButton(parent), iconName_(iconName), size_(buttonSize), iconSize_(iconSize) {
  setFixedSize(size_, size_);
  setCursor(Qt::PointingHandCursor);
  // Like the Electron buttons (mousedown preventDefault): clicks keep focus where it was; Tab still reaches them.
  setFocusPolicy(Qt::TabFocus);
}

void IconButton::setIconName(const QString &name) {
  if (iconName_ != name) {
    iconName_ = name;
    update();
  }
}

void IconButton::setActiveHighlight(bool active) {
  if (activeHighlight_ != active) {
    activeHighlight_ = active;
    update();
  }
}

void IconButton::setSubtle(bool subtle) {
  if (subtle_ != subtle) {
    subtle_ = subtle;
    update();
  }
}

void IconButton::setGlassCircle(bool glass) {
  if (glassCircle_ != glass) {
    glassCircle_ = glass;
    update();
  }
}

void IconButton::setRotationDegrees(qreal deg) {
  rotation_ = deg;
  update();
}

void IconButton::enterEvent(QEnterEvent *) {
  hovered_ = true;
  fade_.setTarget(true);
}

void IconButton::leaveEvent(QEvent *) {
  hovered_ = false;
  fade_.setTarget(false);
}

void IconButton::keyPressEvent(QKeyEvent *ev) {
  if (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) {
    if (!ev->isAutoRepeat()) click();
    ev->accept();
    return;
  }
  QAbstractButton::keyPressEvent(ev);
}

void IconButton::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

  const qreal hover = isEnabled() ? fade_.value() : 0.0;
  if (!isEnabled()) p.setOpacity(0.42);
  else if (subtle_) p.setOpacity(0.55 + 0.45 * hover);

  if (glassCircle_) {
    Theme::drawGlassSurface(p, r, r.height() * 0.5, false);
  }

  if (activeHighlight_) {
    QColor fill = pal.accentFill;
    if (isDown()) fill.setAlpha(std::min(255, fill.alpha() + 36));
    else if (hover > 0.0) fill.setAlpha(std::min(255, fill.alpha() + int(24 * hover)));
    p.setBrush(fill);
    p.setPen(QPen(pal.accentBorder, 1.0));
    p.drawEllipse(r);
  } else if (isDown()) {
    p.setBrush(pal.activeFill);
    p.setPen(Qt::NoPen);
    p.drawEllipse(r);
  } else if (hover > 0.0) {
    p.setBrush(scaledAlpha(pal.hoverFill, hover));
    p.setPen(Qt::NoPen);
    p.drawEllipse(r);
  }

  if (hasFocus()) {
    if (activeHighlight_) {
      p.setBrush(Qt::NoBrush);
      p.setPen(QPen(pal.focusRing, 1.5));
      p.drawEllipse(r.adjusted(0.75, 0.75, -0.75, -0.75));
    } else {
      // `.icon-button:focus-visible`: a soft lavender fill, no ring.
      p.setBrush(QColor(170, 164, 210, 41));
      p.setPen(Qt::NoPen);
      p.drawEllipse(r);
    }
  }

  p.save();
  const qreal scale = isDown() ? 0.94 : 1.0;
  const qreal dy = (!isDown() && !glassCircle_) ? -0.5 * hover : 0.0;
  p.translate(r.center().x(), r.center().y() + dy);
  if (scale != 1.0) p.scale(scale, scale);
  if (rotation_ != 0.0) p.rotate(rotation_);
  const QRectF glyph(-iconSize_ * 0.5, -iconSize_ * 0.5, iconSize_, iconSize_);
  if (glyphPainter_) glyphPainter_(p, glyph);
  else Theme::drawIcon(p, iconName_, glyph, pal.iconTint);
  p.restore();
}

// --- PillButton ---

PillButton::PillButton(const QString &text, Style style, QWidget *parent)
    : QAbstractButton(parent), style_(style) {
  setText(text);
  setFont(Theme::font(12, QFont::Medium));
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::TabFocus);
}

void PillButton::setIconName(const QString &name, int iconSize, qreal rotationDeg) {
  iconName_ = name;
  iconSize_ = iconSize;
  iconRotation_ = rotationDeg;
  updateGeometry();
  update();
}

QSize PillButton::sizeHint() const {
  const QFontMetrics fm(font());
  int w = 20 + fm.horizontalAdvance(text());
  if (!iconName_.isEmpty()) w += iconSize_ + (text().isEmpty() ? 0 : 6);
  return {std::max(34, w), 34};
}

void PillButton::enterEvent(QEnterEvent *) {
  hovered_ = true;
  fade_.setTarget(true);
}

void PillButton::leaveEvent(QEvent *) {
  hovered_ = false;
  fade_.setTarget(false);
}

void PillButton::keyPressEvent(QKeyEvent *ev) {
  if (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) {
    if (!ev->isAutoRepeat()) click();
    ev->accept();
    return;
  }
  QAbstractButton::keyPressEvent(ev);
}

void PillButton::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  if (!isEnabled()) p.setOpacity(0.45);
  const qreal hover = isEnabled() ? fade_.value() : 0.0;

  if (style_ == Glass) {
    Theme::drawGlassBackdrop(p, this, r, radius_);
    Theme::drawGlassSurface(p, r, radius_, false);
    if (hover > 0.0) {
      p.setBrush(scaledAlpha(pal.hoverFill, hover));
      p.setPen(Qt::NoPen);
      p.drawRoundedRect(r, radius_, radius_);
    }
  } else if (style_ == Accent) {
    QColor fill = pal.accentFill;
    fill.setAlpha(std::min(255, fill.alpha() + int(36 * hover)));
    p.setBrush(fill);
    p.setPen(QPen(pal.accentBorder, 1.0));
    p.drawRoundedRect(r, radius_, radius_);
  } else if (style_ == Danger) {
    QColor fill = pal.light ? QColor(200, 60, 70, 24 + int(16 * hover)) : QColor(220, 80, 90, 44 + int(26 * hover));
    p.setBrush(fill);
    p.setPen(QPen(pal.issueText, 1.0));
    p.drawRoundedRect(r, radius_, radius_);
  } else {
    p.setBrush(scaledAlpha(pal.hoverFill, hover));
    p.setPen(QPen(pal.glassBorder, 1.0));
    p.drawRoundedRect(r, radius_, radius_);
  }

  if (hasFocus()) {
    p.setBrush(QColor(170, 164, 210, 46));
    p.setPen(Qt::NoPen);
    p.drawRoundedRect(r, radius_, radius_);
  }

  const QFontMetrics fm(font());
  const int textW = fm.horizontalAdvance(text());
  const int iconPart = iconName_.isEmpty() ? 0 : (iconSize_ + (text().isEmpty() ? 0 : 6));
  const qreal startX = r.center().x() - (textW + iconPart) * 0.5;
  qreal cursorX = startX;

  if (!iconName_.isEmpty()) {
    p.save();
    p.translate(cursorX + iconSize_ * 0.5, r.center().y());
    if (iconRotation_ != 0.0) p.rotate(iconRotation_);
    Theme::drawIcon(p, iconName_, QRectF(-iconSize_ * 0.5, -iconSize_ * 0.5, iconSize_, iconSize_),
                    style_ == Danger ? pal.issueText : pal.iconTint);
    p.restore();
    cursorX += iconSize_ + 6;
  }

  if (!text().isEmpty()) {
    p.setFont(font());
    p.setPen(style_ == Danger ? pal.issueText : pal.text);
    p.drawText(QRectF(cursorX, r.top(), textW + 2, r.height()), Qt::AlignVCenter | Qt::AlignLeft, text());
  }
}

// --- ShortcutHint ---

ShortcutHint::ShortcutHint(const QString &key, const QString &label, bool clickable, QWidget *parent)
    : QAbstractButton(parent), key_(key), clickable_(clickable) {
  setText(label);
  setFont(Theme::font(12));
  setFixedHeight(26);
  if (clickable) {
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
  } else {
    setFocusPolicy(Qt::NoFocus);
    setAttribute(Qt::WA_TransparentForMouseEvents);
  }
}

static int keycapWidth(const QString &key) {
  return std::max(18, QFontMetrics(Theme::kbdFont()).horizontalAdvance(key) + 10);
}

QSize ShortcutHint::sizeHint() const {
  const int pad = clickable_ ? 2 : 0;
  return {pad * 2 + keycapWidth(key_) + 5 + QFontMetrics(font()).horizontalAdvance(text()), 26};
}

void ShortcutHint::enterEvent(QEnterEvent *) {
  hovered_ = true;
  fade_.setTarget(true);
}

void ShortcutHint::leaveEvent(QEvent *) {
  hovered_ = false;
  fade_.setTarget(false);
}

void ShortcutHint::keyPressEvent(QKeyEvent *ev) {
  if (clickable_ && (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter)) {
    if (!ev->isAutoRepeat()) click();
    ev->accept();
    return;
  }
  QAbstractButton::keyPressEvent(ev);
}

void ShortcutHint::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  if (!isEnabled()) p.setOpacity(0.45);
  const qreal hover = !isEnabled() ? 0.0 : ((hasFocus() || isDown()) ? 1.0 : fade_.value());
  if (clickable_ && hover > 0.0) {
    p.setPen(Qt::NoPen);
    p.setBrush(scaledAlpha(pal.hoverFill, hover));
    p.drawRoundedRect(QRectF(rect()), 6, 6);
  }
  const qreal x0 = clickable_ ? 2 : 0;
  const int capW = keycapWidth(key_);
  const QRectF cap(x0, (height() - 20) / 2.0, capW, 20);
  p.setPen(Qt::NoPen);
  p.setBrush(pal.kbdBg);
  p.drawRoundedRect(cap, 4, 4);
  p.setFont(Theme::kbdFont());
  p.setPen(pal.kbdFg);
  p.drawText(cap, Qt::AlignCenter, key_);
  p.setFont(font());
  p.setPen(pal.text);
  const qreal textW = std::max<qreal>(0.0, width() - cap.right() - 5.0);
  p.drawText(QRectF(cap.right() + 5, 0, textW, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
}

// --- GlassPill ---

GlassPill::GlassPill(qreal radius, QWidget *parent) : QWidget(parent), radius_(radius) {
  setAttribute(Qt::WA_TranslucentBackground);
}

void GlassPill::paintEvent(QPaintEvent *) {
  QPainter p(this);
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  Theme::drawGlassBackdrop(p, this, r, radius_);
  Theme::drawGlassSurface(p, QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), radius_, false);
}

// --- WindowControlsPill ---

namespace {

QColor blendColor(const QColor &a, const QColor &b, qreal t) {
  t = std::clamp(t, 0.0, 1.0);
  return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t,
                          a.greenF() + (b.greenF() - a.greenF()) * t,
                          a.blueF() + (b.blueF() - a.blueF()) * t,
                          a.alphaF() + (b.alphaF() - a.alphaF()) * t);
}

class WindowControlBtn : public QAbstractButton {
public:
  WindowControlBtn(Platform::WindowControlButton kind, QWidget *parent)
      : QAbstractButton(parent), kind_(kind) {
    setFixedSize(30, 28);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::NoFocus);
    updateTooltip();
  }

  void setMaximized(bool max) {
    if (maximized_ == max) return;
    maximized_ = max;
    updateTooltip();
    update();
  }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }

  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    const qreal hover = fade_.value();
    const bool closeKind = (kind_ == Platform::WindowControlButton::Close);

    if (closeKind) {
      if (isDown()) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(196, 18, 34, 240));
        p.drawRoundedRect(r, 8.0, 8.0);
      } else if (hover > 0.0) {
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(232, 17, 35, int(222 * hover)));
        p.drawRoundedRect(r, 8.0, 8.0);
      }
    } else if (isDown()) {
      p.setPen(Qt::NoPen);
      p.setBrush(pal.activeFill);
      p.drawRoundedRect(r, 8.0, 8.0);
    } else if (hover > 0.0) {
      p.setPen(Qt::NoPen);
      p.setBrush(scaledAlpha(pal.hoverFill, hover));
      p.drawRoundedRect(r, 8.0, 8.0);
    }

    QColor fg = pal.iconTint;
    if (closeKind) {
      fg = blendColor(fg, QColor(255, 255, 255, 255), isDown() ? 1.0 : hover);
    } else if (hover > 0.0 || isDown()) {
      fg = blendColor(fg, pal.text, isDown() ? 1.0 : hover);
    }

    QPen pen(fg, 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const QPointF c = r.center();

    if (kind_ == Platform::WindowControlButton::Minimize) {
      p.drawLine(QPointF(c.x() - 4.75, c.y() + 0.5), QPointF(c.x() + 4.75, c.y() + 0.5));
    } else if (kind_ == Platform::WindowControlButton::Maximize) {
      if (maximized_) {
        // Restore: front rounded square + back top-right corner peeking out cleanly.
        const QRectF front(c.x() - 4.75, c.y() - 2.75, 7.25, 7.25);
        p.drawRoundedRect(front, 1.2, 1.2);
        QPainterPath back;
        back.moveTo(c.x() - 2.5, c.y() - 4.75);
        back.lineTo(c.x() + 3.5, c.y() - 4.75);
        back.quadTo(c.x() + 4.75, c.y() - 4.75, c.x() + 4.75, c.y() - 3.5);
        back.lineTo(c.x() + 4.75, c.y() + 2.25);
        p.drawPath(back);
      } else {
        const QRectF sq(c.x() - 4.5, c.y() - 4.5, 9.0, 9.0);
        p.drawRoundedRect(sq, 1.4, 1.4);
      }
    } else {
      const qreal d = 4.25;
      p.drawLine(QPointF(c.x() - d, c.y() - d), QPointF(c.x() + d, c.y() + d));
      p.drawLine(QPointF(c.x() + d, c.y() - d), QPointF(c.x() - d, c.y() + d));
    }
  }

private:
  void updateTooltip() {
    if (kind_ == Platform::WindowControlButton::Minimize) setToolTip(QStringLiteral("Minimize"));
    else if (kind_ == Platform::WindowControlButton::Maximize)
      setToolTip(maximized_ ? QStringLiteral("Restore") : QStringLiteral("Maximize"));
    else setToolTip(QStringLiteral("Close"));
  }

  Platform::WindowControlButton kind_;
  bool maximized_ = false;
  HoverFade fade_{this, 100};
};

}  // namespace

WindowControlsPill::WindowControlsPill(const QVector<Platform::WindowControlButton> &buttons, QWidget *parent)
    : GlassPill(11.0, parent) {
  setFixedHeight(34);
  auto *lay = new QHBoxLayout(this);
  lay->setContentsMargins(3, 3, 3, 3);
  lay->setSpacing(1);
  for (const auto kind : buttons) {
    auto *btn = new WindowControlBtn(kind, this);
    if (kind == Platform::WindowControlButton::Minimize) {
      connect(btn, &QAbstractButton::clicked, this, &WindowControlsPill::minimizeRequested);
    } else if (kind == Platform::WindowControlButton::Maximize) {
      maxBtn_ = btn;
      connect(btn, &QAbstractButton::clicked, this, &WindowControlsPill::maximizeRequested);
    } else {
      connect(btn, &QAbstractButton::clicked, this, &WindowControlsPill::closeRequested);
    }
    lay->addWidget(btn);
  }
  adjustSize();
}

void WindowControlsPill::setMaximized(bool maximized) {
  if (auto *btn = static_cast<WindowControlBtn *>(maxBtn_)) {
    btn->setMaximized(maximized);
  }
}

// --- ColumnSlider ---

ColumnSlider::ColumnSlider(int minVal, int maxVal, QWidget *parent)
    : QWidget(parent), minVal_(minVal), maxVal_(maxVal),
      value_(std::clamp(8, minVal, maxVal)), effectiveMax_(maxVal) {
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::TabFocus);
  setFixedHeight(22);
  setMinimumWidth(40);
}

void ColumnSlider::setValue(int v) {
  v = std::clamp(v, minVal_, maxVal_);
  if (value_ != v) {
    value_ = v;
    update();
  }
}

void ColumnSlider::setEffectiveMax(int maxEffective) {
  maxEffective = std::clamp(maxEffective, minVal_, maxVal_);
  if (effectiveMax_ != maxEffective) {
    effectiveMax_ = maxEffective;
    update();
  }
}

// Geometry of Chromium's native range input (`accent-color: #d1ced2`): 3px side inset,
// 8px rounded track, 16px thumb whose centre travels between the track's rounded ends.
static constexpr qreal kSliderMargin = 3.0;
static constexpr qreal kSliderTrackH = 8.0;
static constexpr qreal kSliderThumbR = 8.0;

int ColumnSlider::valueFromX(int x) const {
  const qreal span = std::max(1.0, width() - 2 * (kSliderMargin + kSliderThumbR));
  const double t = std::clamp((x - kSliderMargin - kSliderThumbR) / span, 0.0, 1.0);
  return std::clamp(minVal_ + int(std::round(t * (maxVal_ - minVal_))), minVal_, maxVal_);
}

void ColumnSlider::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  if (!isEnabled()) p.setOpacity(0.45);
  const auto &pal = Theme::palette();
  const QRectF track(kSliderMargin, height() * 0.5 - kSliderTrackH * 0.5, width() - 2 * kSliderMargin, kSliderTrackH);
  const qreal travel = std::max(1.0, track.width() - 2 * kSliderThumbR);
  const auto xFor = [&](int v) {
    return track.left() + kSliderThumbR + travel * double(v - minVal_) / std::max(1, maxVal_ - minVal_);
  };
  const QColor fill = pal.light ? QColor(0xd1, 0xce, 0xd2) : QColor(0xd9, 0xd7, 0xda);
  const QColor empty = pal.light ? QColor(0xef, 0xef, 0xef) : QColor(0x4b, 0x4b, 0x4b);
  const QColor border = pal.light ? QColor(0x76, 0x76, 0x76) : QColor(0x97, 0x97, 0x97);
  const qreal r = kSliderTrackH * 0.5;

  p.setPen(QPen(border, 0.5));
  p.setBrush(empty);
  p.drawRoundedRect(track.adjusted(0.25, 0.25, -0.25, -0.25), r, r);

  // Filled up to the columns that fit; past that the requested value shows dimmed (window too narrow).
  const qreal xReq = xFor(value_);
  const qreal xShown = xFor(std::min(value_, effectiveMax_));
  p.setPen(Qt::NoPen);
  if (xReq > xShown) {
    QColor capped = fill;
    capped.setAlphaF(0.45);
    p.setBrush(capped);
    p.drawRoundedRect(QRectF(track.left(), track.top(), xReq - track.left(), track.height()), r, r);
  }
  p.setBrush(fill);
  p.drawRoundedRect(QRectF(track.left(), track.top(), xShown - track.left(), track.height()), r, r);

  p.drawEllipse(QPointF(xReq, height() * 0.5), kSliderThumbR, kSliderThumbR);
  if (hasFocus()) {
    p.setPen(QPen(pal.focusRing, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawEllipse(QPointF(xReq, height() * 0.5), kSliderThumbR + 1.5, kSliderThumbR + 1.5);
  }
}

void ColumnSlider::mousePressEvent(QMouseEvent *e) {
  if (e->button() == Qt::LeftButton) {
    dragging_ = true;
    const int v = valueFromX(int(e->position().x()));
    if (v != value_) {
      value_ = v;
      update();
      emit valueChanged(value_);
    }
  }
}

void ColumnSlider::mouseMoveEvent(QMouseEvent *e) {
  if (dragging_ && (e->buttons() & Qt::LeftButton)) {
    const int v = valueFromX(int(e->position().x()));
    if (v != value_) {
      value_ = v;
      update();
      emit valueChanged(value_);
    }
  }
}

void ColumnSlider::mouseReleaseEvent(QMouseEvent *e) {
  if (e->button() == Qt::LeftButton) dragging_ = false;
}

void ColumnSlider::wheelEvent(QWheelEvent *e) {
  const int delta = e->angleDelta().y() > 0 ? 1 : (e->angleDelta().y() < 0 ? -1 : 0);
  if (delta != 0) {
    const int v = std::clamp(value_ + delta, minVal_, maxVal_);
    if (v != value_) {
      value_ = v;
      update();
      emit valueChanged(value_);
    }
    e->accept();
  }
}

void ColumnSlider::keyPressEvent(QKeyEvent *e) {
  int next = value_;
  switch (e->key()) {
    case Qt::Key_Left:
    case Qt::Key_Down:
    case Qt::Key_Minus:
      next = value_ - 1;
      break;
    case Qt::Key_Right:
    case Qt::Key_Up:
    case Qt::Key_Plus:
    case Qt::Key_Equal:
      next = value_ + 1;
      break;
    case Qt::Key_Home:
      next = minVal_;
      break;
    case Qt::Key_End:
      next = maxVal_;
      break;
    default:
      QWidget::keyPressEvent(e);
      return;
  }
  next = std::clamp(next, minVal_, maxVal_);
  if (next != value_) {
    value_ = next;
    update();
    emit valueChanged(value_);
  }
  e->accept();
}

// --- Popover ---

Popover::Popover(QWidget *host, int width, int maxHeight)
    : QWidget(host), host_(host), width_(width), maxHeight_(maxHeight) {
  setAttribute(Qt::WA_TranslucentBackground);
  setFocusPolicy(Qt::StrongFocus);
  content_ = new QWidget(this);
  content_->setAttribute(Qt::WA_TranslucentBackground);
  auto *outer = new QVBoxLayout(this);
  outer->setContentsMargins(7, 7, 7, 7);
  outer->addWidget(content_);

  fade_.setEasingCurve(QEasingCurve::OutCubic);
  connect(&fade_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) { applyProgress(v.toReal()); });
  connect(&fade_, &QVariantAnimation::finished, this, [this]() {
    if (closing_) {
      hide();
      emitDismissedOnce();
    } else {
      // Drop the effect once visible: it renders through an offscreen pixmap.
      setGraphicsEffect(nullptr);
    }
  });
}

Popover::~Popover() {
  if (filterInstalled_) {
    qApp->removeEventFilter(this);
    filterInstalled_ = false;
  }
}

void Popover::emitDismissedOnce() {
  if (dismissedEmitted_) return;
  dismissedEmitted_ = true;
  emit dismissed();
}

void Popover::setContentPadding(int px) {
  layout()->setContentsMargins(px, px, px, px);
}

void Popover::placeAt(const QPoint &pos, const QSize &sz) {
  const QRect bounds = host_->rect().adjusted(5, 5, -5, -5);
  const int availW = std::max(1, bounds.width());
  const int availH = std::max(1, bounds.height());
  const int w = std::clamp(sz.width(), 1, availW);
  const int h = std::clamp(sz.height(), 1, std::min(maxHeight_, availH));
  const int x = std::clamp(pos.x(), bounds.left(), std::max(bounds.left(), bounds.right() - w + 1));
  const int y = std::clamp(pos.y(), bounds.top(), std::max(bounds.top(), bounds.bottom() - h + 1));
  target_ = QRect(x, y, w, h);
  setGeometry(target_);
}

void Popover::applyProgress(qreal t) {
  if (auto *effect = qobject_cast<QGraphicsOpacityEffect *>(graphicsEffect())) effect->setOpacity(t);
  // Slides the last few pixels in from the side it opens from.
  const qreal k = 1.0 - t;
  move(target_.topLeft() + QPoint(int(std::round(slideFrom_.x() * k)), int(std::round(slideFrom_.y() * k))));
}

void Popover::animateIn() {
  fade_.stop();
  dismissedEmitted_ = false;
  dismissOnRelease_ = false;
  if (graphicsEffect()) setGraphicsEffect(nullptr);
  raise();
  show();
  if (!filterInstalled_) {
    qApp->installEventFilter(this);
    filterInstalled_ = true;
  }
  focusInitialWidget();
  const int ms = entranceAnimated_ ? Theme::motionMs(170) : 0;
  if (ms <= 0) return;
  auto *effect = new QGraphicsOpacityEffect(this);
  effect->setOpacity(0.0);
  setGraphicsEffect(effect);
  fade_.setEasingCurve(QEasingCurve::OutCubic);
  fade_.setDuration(ms);
  fade_.setStartValue(0.0);
  fade_.setEndValue(1.0);
  applyProgress(0.0);
  fade_.start();
}

void Popover::showEvent(QShowEvent *ev) {
  QWidget::showEvent(ev);
  if (!closing_ && !filterInstalled_) {
    qApp->installEventFilter(this);
    filterInstalled_ = true;
  }
}

void Popover::hideEvent(QHideEvent *ev) {
  fade_.stop();
  dismissOnRelease_ = false;
  if (graphicsEffect()) setGraphicsEffect(nullptr);
  if (filterInstalled_) {
    qApp->removeEventFilter(this);
    filterInstalled_ = false;
  }
  if (!closing_ && target_.isValid()) {
    move(target_.topLeft());
  }
  const bool spontaneousClosing = closing_ && ev->spontaneous();
  QWidget::hideEvent(ev);
  if (spontaneousClosing) {
    hide();
    emitDismissedOnce();
  }
}

QVector<QWidget *> Popover::focusableChildren() const {
  QVector<QWidget *> out;
  for (QWidget *w : content_->findChildren<QWidget *>()) {
    if (!w->isVisibleTo(this) || !w->isEnabled()) continue;
    if ((w->focusPolicy() & Qt::TabFocus) == 0 && (w->focusPolicy() & Qt::StrongFocus) != Qt::StrongFocus) continue;
    if (qobject_cast<QScrollArea *>(w)) continue;
    out.push_back(w);
  }
  return out;
}

void Popover::focusInitialWidget() {
  QWidget *cur = window() ? window()->focusWidget() : QApplication::focusWidget();
  if (cur && (cur == this || isAncestorOf(cur))) return;
  const QVector<QWidget *> items = focusableChildren();
  if (!items.isEmpty()) {
    // Prefer an explicitly tagged initial input or already-active row so keyboard users start in context.
    for (QWidget *w : items) {
      if (w->property("initialFocus").toBool() || w->property("menuActive").toBool()) {
        w->setFocus(Qt::PopupFocusReason);
        return;
      }
    }
    items.first()->setFocus(Qt::PopupFocusReason);
  } else {
    setFocus(Qt::PopupFocusReason);
  }
}

void Popover::moveFocusBy(int delta) {
  const QVector<QWidget *> items = focusableChildren();
  if (items.isEmpty()) {
    if (auto *sa = findChild<QScrollArea *>(QStringLiteral("panelScroll"))) {
      if (QScrollBar *bar = sa->verticalScrollBar()) {
        bar->setValue(bar->value() + delta * std::max(28, bar->singleStep()));
      }
    }
    setFocus(Qt::TabFocusReason);
    return;
  }
  QWidget *cur = window() ? window()->focusWidget() : QApplication::focusWidget();
  int idx = items.indexOf(cur);
  if (idx < 0) idx = (delta > 0) ? 0 : (items.size() - 1);
  else idx = (idx + delta + items.size()) % items.size();
  QWidget *target = items[idx];
  target->setFocus(delta > 0 ? Qt::TabFocusReason : Qt::BacktabFocusReason);
  if (auto *sa = findChild<QScrollArea *>(QStringLiteral("panelScroll"))) {
    if (sa->widget() && sa->widget()->isAncestorOf(target)) {
      sa->ensureWidgetVisible(target, 0, 8);
    }
  }
}

void Popover::showAnchored(const QRect &anchorInHost, bool openUpward, Qt::Alignment align, int gap) {
  closing_ = false;
  const int w = std::min(width_, std::max(1, host_->width() - 10));
  setFixedWidth(w);
  layout()->activate();
  const int h = std::min(maxHeight_, std::max(40, heightForWidth(w) > 0 ? heightForWidth(w) : sizeHint().height()));
  const int x = (align & Qt::AlignRight) ? (anchorInHost.right() - w + 1) : anchorInHost.left();
  const int y = openUpward ? (anchorInHost.top() - h - gap) : (anchorInHost.bottom() + 1 + gap);
  slideFrom_ = QPoint(0, openUpward ? 8 : -8);
  placeAt({x, y}, {w, h});
  animateIn();
}

void Popover::showBeside(const QRect &parentRectInHost, int top) {
  closing_ = false;
  const int w = std::min(width_, std::max(1, host_->width() - 10));
  setFixedWidth(w);
  layout()->activate();
  const int h = std::min(maxHeight_, std::max(40, heightForWidth(w) > 0 ? heightForWidth(w) : sizeHint().height()));
  constexpr int gap = 5;
  const int rightX = parentRectInHost.right() + 1 + gap;
  const int leftX = parentRectInHost.left() - w - gap;
  const int roomRight = host_->width() - 5 - rightX;
  const int roomLeft = parentRectInHost.left() - gap - 5;
  const bool toLeft = (roomRight < w) && (roomLeft >= w || roomLeft > roomRight);
  const int x = toLeft ? leftX : rightX;
  slideFrom_ = QPoint(toLeft ? 8 : -8, 0);
  placeAt({x, top}, {w, h});
  animateIn();
}

void Popover::closeAnimated() {
  if (closing_) return;
  closing_ = true;
  dismissOnRelease_ = false;
  if (filterInstalled_) {
    qApp->removeEventFilter(this);
    filterInstalled_ = false;
  }
  const int ms = Theme::motionMs(120);
  if (ms > 0 && isVisible()) {
    auto *effect = qobject_cast<QGraphicsOpacityEffect *>(graphicsEffect());
    const qreal from = effect ? effect->opacity() : 1.0;
    if (!effect) {
      effect = new QGraphicsOpacityEffect(this);
      setGraphicsEffect(effect);
    }
    effect->setOpacity(from);
    if (from >= 0.999) slideFrom_ /= 2;
    fade_.stop();
    fade_.setEasingCurve(QEasingCurve::InCubic);
    fade_.setDuration(ms);
    fade_.setStartValue(from);
    fade_.setEndValue(0.0);
    fade_.start();
  } else {
    hide();
    emitDismissedOnce();
  }
}

void Popover::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  // `.membrane-skin.glass`: the same frosted glass as the topbar pills.
  Theme::drawGlassBackdrop(p, this, r, 11.0);
  Theme::drawGlassSurface(p, r, 11.0, false);
}

bool Popover::eventFilter(QObject *obj, QEvent *ev) {
  if (!isVisible() || closing_) return QWidget::eventFilter(obj, ev);

  if (ev->type() == QEvent::MouseButtonRelease && dismissOnRelease_) {
    dismissOnRelease_ = false;
    QVector<QPointer<Popover>> toClose;
    toClose.push_back(this);
    if (host_) {
      for (Popover *sib : host_->findChildren<Popover *>()) {
        if (sib != this && sib->isVisible() && !sib->isClosing()) toClose.push_back(sib);
      }
    }
    QTimer::singleShot(0, this, [toClose]() {
      for (const auto &p : toClose) {
        if (p && p->isVisible() && !p->isClosing()) p->closeAnimated();
      }
    });
    return false;
  }

  if (ev->type() == QEvent::MouseButtonPress) {
    // Do not dismiss when interacting with a native context menu (e.g. Paste) or modal dialog (e.g. folder picker).
    if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) {
      return false;
    }
    auto *me = static_cast<QMouseEvent *>(ev);
    const QPoint gp = me->globalPosition().toPoint();
    if (!rect().contains(mapFromGlobal(gp))) {
      QWidget *clicked = QApplication::widgetAt(gp);
      if (clicked && clicked->window() != window()) return false;
      if (!clicked && host_) clicked = host_->childAt(host_->mapFromGlobal(gp));
      // Clicking the trigger button that opened this popover lets its click handler toggle it closed cleanly.
      if (trigger_ && clicked && (clicked == trigger_ || trigger_->isAncestorOf(clicked))) {
        return false;
      }
      // Allow clicks inside sibling popovers (e.g. menu + nested child) without double-closing!
      bool insideAnyPopover = false;
      for (QWidget *w = clicked; w; w = w->parentWidget()) {
        if (qobject_cast<Popover *>(w)) {
          insideAnyPopover = true;
          break;
        }
      }
      if (!insideAnyPopover) {
        QVector<QPointer<Popover>> siblings;
        if (host_) {
          for (Popover *sib : host_->findChildren<Popover *>()) {
            if (sib != this && sib->isVisible() && !sib->isClosing()) siblings.push_back(sib);
          }
        }
        bool isControl = false;
        bool isEnabledButton = false;
        for (QWidget *w = clicked; w; w = w->parentWidget()) {
          if (auto *btn = qobject_cast<QAbstractButton *>(w)) {
            isControl = true;
            if (btn->isEnabled()) isEnabledButton = true;
            break;
          }
          if (qobject_cast<QLineEdit *>(w) || qobject_cast<ColumnSlider *>(w) || qobject_cast<GlassPill *>(w)) {
            isControl = true;
            break;
          }
        }
        if (!isControl) {
          closeAnimated();
          for (const auto &sib : siblings) {
            if (sib && sib->isVisible() && !sib->isClosing()) sib->closeAnimated();
          }
          // Consume clicks on gallery/viewer backdrop behind the popover so dismissing a menu
          // never accidentally opens a post or closes the viewer underneath.
          return true;
        }
        if (isEnabledButton) {
          // Wait until MouseButtonRelease so Reduce Motion / slow clicks never collapse the toolbar
          // out from under the cursor before the button's press & release fire.
          dismissOnRelease_ = true;
          return false;
        }
        // For non-button controls (e.g. searchEdit_ or ColumnSlider), defer dismissal to the next tick
        // so MouseButtonPress delivers focus/drag to the control first.
        QVector<QPointer<Popover>> toClose;
        toClose.push_back(this);
        for (const auto &sib : siblings) toClose.push_back(sib);
        QTimer::singleShot(0, this, [toClose]() {
          for (const auto &p : toClose) {
            if (p && p->isVisible() && !p->isClosing()) p->closeAnimated();
          }
        });
      }
    }
    return false;
  }

  if (ev->type() == QEvent::KeyPress) {
    auto *w = qobject_cast<QWidget *>(obj);
    if (w && (w == this || isAncestorOf(w))) {
      auto *ke = static_cast<QKeyEvent *>(ev);
      if (ke->key() == Qt::Key_Escape) {
        if (receivers(SIGNAL(escapeRequested())) > 0) emit escapeRequested();
        else closeAnimated();
        ke->accept();
        return true;
      }
      if (ke->key() == Qt::Key_Tab) {
        moveFocusBy(1);
        ke->accept();
        return true;
      }
      if (ke->key() == Qt::Key_Backtab) {
        moveFocusBy(-1);
        ke->accept();
        return true;
      }
      if (!qobject_cast<QLineEdit *>(w)) {
        if (ke->key() == Qt::Key_Down) {
          moveFocusBy(1);
          ke->accept();
          return true;
        }
        if (ke->key() == Qt::Key_Up) {
          moveFocusBy(-1);
          ke->accept();
          return true;
        }
      }
    }
  }
  return QWidget::eventFilter(obj, ev);
}

void Popover::keyPressEvent(QKeyEvent *ev) {
  if (closing_) return;
  if (ev->key() == Qt::Key_Escape) {
    if (receivers(SIGNAL(escapeRequested())) > 0) emit escapeRequested();
    else closeAnimated();
    ev->accept();
    return;
  }
  if (ev->key() == Qt::Key_Down || ev->key() == Qt::Key_Tab) {
    moveFocusBy(1);
    ev->accept();
    return;
  }
  if (ev->key() == Qt::Key_Up || ev->key() == Qt::Key_Backtab) {
    moveFocusBy(-1);
    ev->accept();
    return;
  }
  if ((ev->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier)) == Qt::NoModifier) {
    ev->accept();
    return;
  }
  QWidget::keyPressEvent(ev);
}

// --- ToastHost ---

ToastHost::ToastHost(QWidget *parent) : QWidget(parent) {
  setAttribute(Qt::WA_TransparentForMouseEvents);
  setAttribute(Qt::WA_TranslucentBackground);
  setFocusPolicy(Qt::NoFocus);
  hide();

  dismissTimer_.setSingleShot(true);
  connect(&dismissTimer_, &QTimer::timeout, this, [this]() {
    const int ms = Theme::motionMs(160);
    if (ms > 0) {
      anim_.stop();
      anim_.setDuration(ms);
      anim_.setStartValue(alpha_);
      anim_.setEndValue(0.0);
      anim_.start();
    } else {
      alpha_ = 0.0;
      hide();
    }
  });
  anim_.setEasingCurve(QEasingCurve::OutCubic);
  connect(&anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
    alpha_ = v.toReal();
    if (alpha_ <= 0.01 && !dismissTimer_.isActive()) {
      anim_.stop();
      alpha_ = 0.0;
      hide();
      return;
    }
    move(x(), baseY_ - int(std::round((1.0 - alpha_) * 10.0)));
    update();
  });
}

void ToastHost::showMessage(const QString &text, int durationMs) {
  text_ = text;
  reposition();
  raise();
  show();
  // Start dismissTimer_ BEFORE anim_.start(): start() emits valueChanged(0.0) synchronously,
  // which would immediately hide the toast if dismissTimer_ were inactive!
  dismissTimer_.start(durationMs);
  const int ms = Theme::motionMs(220);
  anim_.stop();
  if (ms > 0 && alpha_ < 0.999) {
    anim_.setDuration(ms);
    anim_.setStartValue(alpha_);
    anim_.setEndValue(1.0);
    anim_.start();
  } else {
    alpha_ = 1.0;
    move(x(), baseY_);
  }
  update();
}

void ToastHost::reposition() {
  if (!parentWidget() || text_.isEmpty()) return;
  const QFont f = Theme::font(13);
  const QFontMetrics fm(f);
  const int parentW = parentWidget()->width();
  const int maxW = std::min(360, std::max(80, parentW - 16));
  const QRect textBounds = fm.boundingRect(QRect(0, 0, std::max(40, maxW - 32), 200), Qt::TextWordWrap | Qt::TextWrapAnywhere, text_);
  const int w = std::min(maxW, textBounds.width() + 34);
  const int h = std::max(40, textBounds.height() + 24);
  baseY_ = 52;
  const int tx = std::max(8, parentW - w - 18);
  setGeometry(tx, baseY_ - int(std::round((1.0 - alpha_) * 10.0)), w, h);
}

void ToastHost::paintEvent(QPaintEvent *) {
  if (text_.isEmpty() || alpha_ <= 0.01) return;
  QPainter p(this);
  p.setOpacity(alpha_);
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  Theme::drawGlassSurface(p, r, 14.0, true);
  p.setFont(Theme::font(13));
  p.setPen(Theme::palette().text);
  p.drawText(rect().adjusted(16, 10, -16, -10),
             Qt::AlignVCenter | Qt::AlignLeft | Qt::TextWordWrap | Qt::TextWrapAnywhere, text_);
}

// --- ToggleSwitch ---

ToggleSwitch::ToggleSwitch(bool checked, QWidget *parent, QSize size) : QAbstractButton(parent), size_(size) {
  setCheckable(true);
  setChecked(checked);
  pos_ = checked ? 1.0 : 0.0;
  setFixedSize(size_);
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::TabFocus);
  anim_.setEasingCurve(QEasingCurve::OutBack);
  connect(&anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
    pos_ = v.toReal();
    update();
  });
}

void ToggleSwitch::checkStateSet() {
  QAbstractButton::checkStateSet();
  anim_.stop();
  pos_ = isChecked() ? 1.0 : 0.0;
  update();
}

void ToggleSwitch::hideEvent(QHideEvent *ev) {
  anim_.stop();
  pos_ = isChecked() ? 1.0 : 0.0;
  QAbstractButton::hideEvent(ev);
}

void ToggleSwitch::nextCheckState() {
  const qreal prevPos = pos_;
  QAbstractButton::nextCheckState();
  const qreal end = isChecked() ? 1.0 : 0.0;
  const int ms = Theme::motionMs(200);
  anim_.stop();
  if (!isVisible() || ms <= 0 || qFuzzyCompare(prevPos + 1.0, end + 1.0)) {
    pos_ = end;
    update();
    return;
  }
  pos_ = prevPos;
  anim_.setDuration(ms);
  anim_.setStartValue(prevPos);
  anim_.setEndValue(end);
  anim_.start();
}

void ToggleSwitch::enterEvent(QEnterEvent *) { fade_.setTarget(true); }
void ToggleSwitch::leaveEvent(QEvent *) { fade_.setTarget(false); }
void ToggleSwitch::keyPressEvent(QKeyEvent *ev) {
  if (ev->key() == Qt::Key_Return || ev->key() == Qt::Key_Enter) {
    if (!ev->isAutoRepeat()) click();
    ev->accept();
    return;
  }
  QAbstractButton::keyPressEvent(ev);
}

void ToggleSwitch::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  if (!isEnabled()) p.setOpacity(0.45);
  const qreal hover = isEnabled() ? fade_.value() : 0.0;
  const QRectF track = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  const qreal r = track.height() / 2.0;
  const QColor off = pal.light ? QColor(42, 30, 44, 38 + int(14 * hover)) : QColor(255, 255, 255, 40 + int(16 * hover));
  const QColor on = pal.light ? QColor(0x76, 0x68, 0xbf) : QColor(0x7c, 0x6f, 0xd8);
  const qreal t = std::clamp(pos_, 0.0, 1.0);
  p.setPen(Qt::NoPen);
  p.setBrush(Theme::mix(off, on, t));
  p.drawRoundedRect(track, r, r);
  if (hasFocus()) {
    p.setPen(QPen(pal.focusRing, 1.5));
    p.setBrush(Qt::NoBrush);
    const QRectF ring = QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75);
    p.drawRoundedRect(ring, ring.height() / 2.0, ring.height() / 2.0);
  }
  const qreal knobD = track.height() - 4.0;
  const qreal x = track.left() + 2.0 + pos_ * (track.width() - 4.0 - knobD);
  p.setPen(Qt::NoPen);
  p.setBrush(QColor(0, 0, 0, 40));
  p.drawEllipse(QRectF(x, track.top() + 2.6, knobD, knobD));
  p.setBrush(QColor(0xfb, 0xfa, 0xfc));
  p.drawEllipse(QRectF(x, track.top() + 2.0, knobD, knobD));
}

// --- SegmentedControl ---

SegmentedControl::SegmentedControl(const QStringList &options, int current, QWidget *parent)
    : QWidget(parent), options_(options), current_(options.isEmpty() ? -1 : std::clamp(current, 0, int(options.size()) - 1)) {
  thumb_ = std::max(0, current_);
  setFixedHeight(30);
  setFont(Theme::font(12, QFont::Medium));
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::TabFocus);
  setMouseTracking(true);
  anim_.setEasingCurve(QEasingCurve::OutCubic);
  connect(&anim_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
    thumb_ = v.toReal();
    update();
  });
}

QSize SegmentedControl::sizeHint() const {
  int w = 0;
  for (const QString &o : options_) w = std::max(w, fontMetrics().horizontalAdvance(o));
  return {int(options_.size()) * (w + 20) + 4, 30};
}

void SegmentedControl::setCurrentIndex(int idx) {
  if (options_.isEmpty()) return;
  idx = std::clamp(idx, 0, int(options_.size()) - 1);
  if (idx == current_) return;
  current_ = idx;
  const int ms = Theme::motionMs(180);
  anim_.stop();
  if (ms <= 0) {
    thumb_ = idx;
    update();
  } else {
    anim_.setDuration(ms);
    anim_.setStartValue(thumb_);
    anim_.setEndValue(qreal(idx));
    anim_.start();
  }
  emit currentChanged(idx);
}

int SegmentedControl::indexAt(qreal x) const {
  if (options_.isEmpty() || width() <= 4) return -1;
  const qreal segW = (width() - 4.0) / options_.size();
  return std::clamp(int((x - 2.0) / segW), 0, int(options_.size()) - 1);
}

void SegmentedControl::mousePressEvent(QMouseEvent *e) {
  if (e->button() == Qt::LeftButton) {
    const int idx = indexAt(e->position().x());
    if (idx >= 0) setCurrentIndex(idx);
  }
}

void SegmentedControl::mouseMoveEvent(QMouseEvent *e) {
  const int h = indexAt(e->position().x());
  if (h != hover_) {
    hover_ = h;
    update();
  }
}

void SegmentedControl::leaveEvent(QEvent *) {
  hover_ = -1;
  update();
}

void SegmentedControl::keyPressEvent(QKeyEvent *e) {
  if (e->key() == Qt::Key_Left) setCurrentIndex(current_ - 1);
  else if (e->key() == Qt::Key_Right) setCurrentIndex(current_ + 1);
  else QWidget::keyPressEvent(e);
}

void SegmentedControl::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  if (!isEnabled()) p.setOpacity(0.45);
  const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
  p.setPen(Qt::NoPen);
  p.setBrush(pal.light ? QColor(42, 30, 44, 18) : QColor(255, 255, 255, 16));
  p.drawRoundedRect(r, 9, 9);
  if (options_.isEmpty() || width() <= 4 || height() <= 4) return;
  const qreal segW = (width() - 4.0) / options_.size();
  if (isEnabled() && hover_ >= 0 && hover_ != current_) {
    p.setBrush(pal.light ? QColor(42, 30, 44, 12) : QColor(255, 255, 255, 12));
    p.drawRoundedRect(QRectF(2.0 + hover_ * segW, 2.0, segW, height() - 4.0), 7, 7);
  }
  const QRectF thumb(2.0 + thumb_ * segW, 2.0, segW, height() - 4.0);
  p.setBrush(QColor(0, 0, 0, pal.light ? 22 : 60));
  p.drawRoundedRect(thumb.translated(0, 0.8), 7, 7);
  p.setBrush(pal.light ? QColor(0xff, 0xff, 0xff) : QColor(0x4a, 0x46, 0x4d));
  p.drawRoundedRect(thumb, 7, 7);
  if (hasFocus()) {
    p.setPen(QPen(pal.focusRing, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(thumb.adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
  }
  p.setFont(font());
  for (int i = 0; i < options_.size(); ++i) {
    p.setPen(i == current_ ? pal.text : pal.muted);
    p.drawText(QRectF(2.0 + i * segW, 0, segW, height()), Qt::AlignCenter, options_[i]);
  }
}

// --- UpdateBanner ---

UpdateBanner::UpdateBanner(QWidget *parent) : GlassPill(13.0, parent) {
  hide();
  auto *hl = new QHBoxLayout(this);
  hl->setContentsMargins(12, 6, 8, 8);
  hl->setSpacing(8);

  label_ = new QLabel(this);
  label_->setFont(Theme::font(12, QFont::Medium));
  label_->setStyleSheet(QStringLiteral("background: transparent;"));
  hl->addWidget(label_, 1);

  actionBtn_ = new PillButton(QString(), PillButton::Accent, this);
  actionBtn_->setFixedHeight(26);
  actionBtn_->setPillRadius(8.0);
  actionBtn_->setFont(Theme::font(12, QFont::Medium));
  connect(actionBtn_, &QAbstractButton::clicked, this, [this]() {
    if (onAction_) onAction_();
  });
  hl->addWidget(actionBtn_);

  closeBtn_ = new IconButton(QStringLiteral("close"), 24, 12, this);
  closeBtn_->setSubtle(true);
  closeBtn_->setToolTip(QStringLiteral("Dismiss"));
  connect(closeBtn_, &QAbstractButton::clicked, this, &UpdateBanner::dismiss);
  hl->addWidget(closeBtn_);
}

void UpdateBanner::showBanner(const QString &text, const QString &actionLabel, std::function<void()> onAction,
                              bool accentAction, bool dismissable) {
  const auto &pal = Theme::palette();
  label_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(pal.text.name()));
  label_->setText(text);
  onAction_ = std::move(onAction);
  if (actionLabel.isEmpty()) {
    actionBtn_->hide();
  } else {
    actionBtn_->setText(actionLabel);
    actionBtn_->setPillStyle(accentAction ? PillButton::Accent : PillButton::Subtle);
    actionBtn_->show();
  }
  closeBtn_->setVisible(dismissable);
  show();
  raise();
  reposition();
  update();
}

void UpdateBanner::setProgress(qreal fraction) {
  progress_ = fraction;
  if (fraction >= 0.0 && isVisible()) {
    const int pct = int(std::round(std::clamp(fraction, 0.0, 1.0) * 100.0));
    label_->setText(QStringLiteral("Downloading update… %1%").arg(pct));
    reposition();
  }
  update();
}

void UpdateBanner::dismiss() {
  progress_ = -1.0;
  hide();
}

void UpdateBanner::reposition() {
  if (!parentWidget() || !isVisible()) return;
  const int pw = parentWidget()->width();
  const int ph = parentWidget()->height();
  adjustSize();
  const int w = std::clamp(sizeHint().width() + 4, 220, std::max(220, pw - 20));
  const int h = 42;
  setGeometry(std::max(10, pw - w - 10), std::max(46, ph - h - 48), w, h);
}

void UpdateBanner::paintEvent(QPaintEvent *ev) {
  GlassPill::paintEvent(ev);
  if (progress_ >= 0.0) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    const QRectF track(12.0, height() - 5.0, std::max<qreal>(0.0, width() - 24.0), 2.5);
    p.setPen(Qt::NoPen);
    p.setBrush(pal.light ? QColor(42, 30, 44, 28) : QColor(255, 255, 255, 28));
    p.drawRoundedRect(track, 1.25, 1.25);
    const qreal fillW = track.width() * std::clamp(progress_, 0.0, 1.0);
    if (fillW > 0.5) {
      p.setBrush(pal.accent);
      p.drawRoundedRect(QRectF(track.left(), track.top(), fillW, track.height()), 1.25, 1.25);
    }
  }
}

}  // namespace libfurry
