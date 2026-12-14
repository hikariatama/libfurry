#pragma once

#include "platform.h"
#include "theme.h"
#include <QAbstractButton>
#include <QLabel>
#include <QPointer>
#include <QTimer>
#include <QVariantAnimation>
#include <QWidget>
#include <functional>

namespace libfurry {

// Eases a widget's hover state in and out (0 = idle, 1 = hovered) and repaints it on every step.
class HoverFade : public QObject {
public:
  explicit HoverFade(QWidget *widget, int durationMs = 120);
  ~HoverFade() override;
  void setTarget(bool hovered);
  qreal value() const { return value_; }

protected:
  bool eventFilter(QObject *obj, QEvent *ev) override;

private:
  QPointer<QWidget> widget_;
  int durationMs_;
  qreal value_ = 0.0;
  QVariantAnimation anim_;
};

class IconButton : public QAbstractButton {
  Q_OBJECT
public:
  explicit IconButton(const QString &iconName, int buttonSize = 28, int iconSize = 16, QWidget *parent = nullptr);

  void setIconName(const QString &name);
  void setActiveHighlight(bool active);
  void setSubtle(bool subtle);
  void setGlassCircle(bool glass);
  void setRotationDegrees(qreal deg);
  // Paints a custom glyph in place of the PNG icon (e.g. the current rating badge); pass {} to reset.
  void setGlyphPainter(std::function<void(QPainter &, const QRectF &)> fn) {
    glyphPainter_ = std::move(fn);
    update();
  }
  QSize sizeHint() const override { return {size_, size_}; }

protected:
  void paintEvent(QPaintEvent *) override;
  void enterEvent(QEnterEvent *) override;
  void leaveEvent(QEvent *) override;
  void keyPressEvent(QKeyEvent *ev) override;

private:
  QString iconName_;
  int size_;
  int iconSize_;
  bool hovered_ = false;
  bool activeHighlight_ = false;
  bool subtle_ = false;
  bool glassCircle_ = false;
  qreal rotation_ = 0.0;
  std::function<void(QPainter &, const QRectF &)> glyphPainter_;
  HoverFade fade_{this};
};

class PillButton : public QAbstractButton {
  Q_OBJECT
public:
  enum Style { Glass, Accent, Subtle, Danger };
  explicit PillButton(const QString &text, Style style = Glass, QWidget *parent = nullptr);

  void setIconName(const QString &name, int iconSize = 16, qreal rotationDeg = 0.0);
  void setPillRadius(qreal r) { radius_ = r; update(); }
  void setPillStyle(Style s) { style_ = s; update(); }
  QSize sizeHint() const override;

protected:
  void paintEvent(QPaintEvent *) override;
  void enterEvent(QEnterEvent *) override;
  void leaveEvent(QEvent *) override;
  void keyPressEvent(QKeyEvent *ev) override;

private:
  Style style_;
  QString iconName_;
  int iconSize_ = 16;
  qreal iconRotation_ = 0.0;
  qreal radius_ = 11.0;
  bool hovered_ = false;
  HoverFade fade_{this};
};

// A keycap followed by a label (`<kbd>⌘S</kbd>All`), as in the footer shortcut strip.
// Clickable hints get the rounded hover fill of the Electron `.shortcut-open` button.
class ShortcutHint : public QAbstractButton {
  Q_OBJECT
public:
  ShortcutHint(const QString &key, const QString &label, bool clickable, QWidget *parent = nullptr);
  QSize sizeHint() const override;
  QSize minimumSizeHint() const override { return sizeHint(); }

protected:
  void paintEvent(QPaintEvent *) override;
  void enterEvent(QEnterEvent *) override;
  void leaveEvent(QEvent *) override;
  void keyPressEvent(QKeyEvent *ev) override;

private:
  QString key_;
  bool clickable_;
  bool hovered_ = false;
  HoverFade fade_{this};
};

// An iOS-style on/off switch with an eased knob; checkable, toggles on click and Space.
class ToggleSwitch : public QAbstractButton {
  Q_OBJECT
public:
  explicit ToggleSwitch(bool checked, QWidget *parent = nullptr, QSize size = QSize(34, 20));
  QSize sizeHint() const override { return size_; }

protected:
  void paintEvent(QPaintEvent *) override;
  void enterEvent(QEnterEvent *) override;
  void leaveEvent(QEvent *) override;
  void keyPressEvent(QKeyEvent *ev) override;
  void hideEvent(QHideEvent *ev) override;
  void nextCheckState() override;
  void checkStateSet() override;

private:
  QSize size_;
  qreal pos_ = 0.0;
  QVariantAnimation anim_;
  HoverFade fade_{this};
};

// A row of mutually exclusive options with a sliding selection thumb (macOS segmented control).
class SegmentedControl : public QWidget {
  Q_OBJECT
public:
  explicit SegmentedControl(const QStringList &options, int current, QWidget *parent = nullptr);
  int currentIndex() const { return current_; }
  void setCurrentIndex(int idx);
  QSize sizeHint() const override;

signals:
  void currentChanged(int index);

protected:
  void paintEvent(QPaintEvent *) override;
  void mousePressEvent(QMouseEvent *) override;
  void mouseMoveEvent(QMouseEvent *) override;
  void leaveEvent(QEvent *) override;
  void keyPressEvent(QKeyEvent *) override;
  void focusInEvent(QFocusEvent *) override { update(); }
  void focusOutEvent(QFocusEvent *) override { update(); }

private:
  int indexAt(qreal x) const;
  QStringList options_;
  int current_ = 0;
  int hover_ = -1;
  qreal thumb_ = 0.0;
  QVariantAnimation anim_;
};

class GlassPill : public QWidget {
  Q_OBJECT
public:
  explicit GlassPill(qreal radius = 11.0, QWidget *parent = nullptr);
  void setRadius(qreal r) { radius_ = r; update(); }

protected:
  void paintEvent(QPaintEvent *) override;

private:
  qreal radius_;
};

// Non-macOS window control pill (Windows right-side / Linux OS-detected left or right).
class WindowControlsPill : public GlassPill {
  Q_OBJECT
public:
  explicit WindowControlsPill(const QVector<Platform::WindowControlButton> &buttons, QWidget *parent = nullptr);
  void setMaximized(bool maximized);

signals:
  void minimizeRequested();
  void maximizeRequested();
  void closeRequested();

private:
  QAbstractButton *maxBtn_ = nullptr;
};

class ColumnSlider : public QWidget {
  Q_OBJECT
public:
  explicit ColumnSlider(int minVal = 2, int maxVal = 16, QWidget *parent = nullptr);
  int value() const { return value_; }
  void setValue(int v);
  void setEffectiveMax(int maxEffective);
  QSize sizeHint() const override { return {150, 22}; }

signals:
  void valueChanged(int value);

protected:
  void paintEvent(QPaintEvent *) override;
  void mousePressEvent(QMouseEvent *e) override;
  void mouseMoveEvent(QMouseEvent *e) override;
  void mouseReleaseEvent(QMouseEvent *e) override;
  void wheelEvent(QWheelEvent *e) override;
  void keyPressEvent(QKeyEvent *e) override;
  void focusInEvent(QFocusEvent *) override { update(); }
  void focusOutEvent(QFocusEvent *) override { update(); }

private:
  int valueFromX(int x) const;
  int minVal_;
  int maxVal_;
  int value_ = 8;
  int effectiveMax_ = 16;
  bool dragging_ = false;
};

// Frosted-glass floating popover with clean per-instance lifecycle and keyboard focus trapping.
class Popover : public QWidget {
  Q_OBJECT
public:
  explicit Popover(QWidget *host, int width = 290, int maxHeight = 520);
  ~Popover() override;

  QWidget *contentWidget() const { return content_; }
  // `.membrane-content` padding: 7px, or 5px for the compact menu, settings and shortcuts panels.
  void setContentPadding(int px);
  // Opens below (or above) the anchor, `gap` px away, left- or right-aligned to it.
  void showAnchored(const QRect &anchorInHost, bool openUpward = false, Qt::Alignment align = Qt::AlignLeft, int gap = 6);
  // Opens to the right of the parent popover (left when there is no room), with its top at `top`.
  void showBeside(const QRect &parentRectInHost, int top);
  void closeAnimated();
  // Rebuilt panels (state refreshes) appear in place without replaying the entrance.
  void setEntranceAnimated(bool animated) { entranceAnimated_ = animated; }
  // Clicking the trigger button that opened this popover lets the trigger toggle it closed cleanly.
  void setTriggerWidget(QWidget *trigger) { trigger_ = trigger; }
  // Moves keyboard focus to the first interactive control inside this popover (or the popover itself).
  void focusInitialWidget();
  // Final settled geometry in host coordinates (even while an entrance slide animation is running).
  QRect targetGeometry() const { return target_; }
  bool isClosing() const { return closing_; }

signals:
  void dismissed();
  void escapeRequested();

protected:
  void paintEvent(QPaintEvent *) override;
  bool eventFilter(QObject *obj, QEvent *ev) override;
  void keyPressEvent(QKeyEvent *ev) override;
  void showEvent(QShowEvent *ev) override;
  void hideEvent(QHideEvent *ev) override;

private:
  QVector<QWidget *> focusableChildren() const;
  void moveFocusBy(int delta);
  void placeAt(const QPoint &pos, const QSize &sz);
  void animateIn();
  void emitDismissedOnce();
  QWidget *host_ = nullptr;
  QWidget *content_ = nullptr;
  QPointer<QWidget> trigger_;
  int width_;
  int maxHeight_;
  void applyProgress(qreal t);
  QVariantAnimation fade_;
  bool closing_ = false;
  bool dismissedEmitted_ = false;
  bool dismissOnRelease_ = false;
  bool filterInstalled_ = false;
  bool entranceAnimated_ = true;
  QRect target_;
  QPoint slideFrom_;
};

class ToastHost : public QWidget {
  Q_OBJECT
public:
  explicit ToastHost(QWidget *parent);
  void showMessage(const QString &text, int durationMs = 3500);
  void reposition();
  QString currentMessage() const { return text_; }

protected:
  void paintEvent(QPaintEvent *) override;

private:
  QString text_;
  qreal alpha_ = 0.0;
  int baseY_ = 52;
  QTimer dismissTimer_;
  QVariantAnimation anim_;
};

// Floating glass update banner above the footer with optional action button, progress bar, and dismiss button.
class UpdateBanner : public GlassPill {
  Q_OBJECT
public:
  explicit UpdateBanner(QWidget *parent);

  void showBanner(const QString &text, const QString &actionLabel, std::function<void()> onAction,
                  bool accentAction = true, bool dismissable = true);
  void setProgress(qreal fraction);  // < 0 hides progress bar
  void dismiss();
  void reposition();

protected:
  void paintEvent(QPaintEvent *ev) override;

private:
  QLabel *label_ = nullptr;
  PillButton *actionBtn_ = nullptr;
  IconButton *closeBtn_ = nullptr;
  std::function<void()> onAction_;
  qreal progress_ = -1.0;
};

}  // namespace libfurry
