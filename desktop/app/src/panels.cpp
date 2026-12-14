#include "panels.h"
#include "platform.h"
#include "theme.h"

#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace libfurry {

// Panel metrics: 13px body text, 30px rows, 16px icons, 8px row radius. The palette follows the
// Electron build's popover CSS; sizes are a step up from it so panels read comfortably on macOS.

namespace {

constexpr int kRowH = 30;
constexpr int kIcon = 16;

QColor rgba(int r, int g, int b, qreal a) { return QColor(r, g, b, int(std::round(a * 255))); }

QColor mutedSmall() { return Theme::palette().light ? QColor(0x6f, 0x68, 0x72) : QColor(0x98, 0x92, 0x97); }
QColor rowHover() { return Theme::palette().light ? rgba(42, 30, 44, .075) : rgba(255, 255, 255, .085); }
QColor rowActive() { return Theme::palette().light ? rgba(42, 30, 44, .065) : rgba(255, 255, 255, .075); }
QColor rowFocus() { return Theme::palette().light ? rgba(42, 30, 44, .1) : rgba(255, 255, 255, .12); }
QColor hairline() { return Theme::palette().light ? rgba(55, 44, 57, .1) : rgba(255, 255, 255, .075); }
QColor accentText() { return Theme::palette().light ? QColor(0x67, 0x59, 0xb3) : QColor(0xb1, 0xa8, 0xf4); }
QColor successColor() { return Theme::palette().light ? QColor(0x2f, 0x8a, 0x5c) : QColor(0x6c, 0xd0, 0x9a); }
QColor errorColor() { return Theme::palette().light ? Theme::palette().issueText : QColor(0xf0, 0x9a, 0x9a); }

QColor withAlpha(QColor c, qreal a) {
  c.setAlphaF(std::clamp(a, 0.0, 1.0));
  return c;
}

// A hoverable, focusable panel row: optional icon (or custom left glyph), label, trailing text or
// badge, and an optional right-hand check mark. Hover fades in and out.
class PanelRow : public QAbstractButton {
public:
  using LeftPainter = std::function<void(QPainter &, const QRectF &)>;

  PanelRow(const QString &icon, const QString &label, QWidget *parent) : QAbstractButton(parent), icon_(icon), fade_(this) {
    setText(label);
    setFont(Theme::font(13));
    setFixedHeight(kRowH);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }

  void setTrailing(const QString &text, bool badge = false) {
    trailing_ = text;
    trailingBadge_ = badge;
    update();
  }
  void setChecked(bool on) {
    checkMark_ = on;
    update();
  }
  void setLeftPainter(LeftPainter fn) { leftPainter_ = std::move(fn); }
  void setActive(bool on) {
    setProperty("menuActive", on);
    update();
  }
  void setMuted(bool on) {
    muted_ = on;
    update();
  }
  // Space reserved on the right for child widgets laid over the row (e.g. a remove button).
  void setRightInset(int px) { rightInset_ = px; }

  QSize sizeHint() const override {
    return {12 + kIcon + 10 + fontMetrics().horizontalAdvance(text()) + (trailing_.isEmpty() ? 0 : 40) + rightInset_, kRowH};
  }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }
  void keyPressEvent(QKeyEvent *e) override {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
      if (!e->isAutoRepeat()) click();
      e->accept();
      return;
    }
    QAbstractButton::keyPressEvent(e);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    if (!isEnabled()) p.setOpacity(0.45);
    const QRectF r = QRectF(rect());
    p.setPen(Qt::NoPen);
    if (property("menuActive").toBool()) {
      p.setBrush(rowActive());
      p.drawRoundedRect(r, 8, 8);
    }
    const qreal hover = !isEnabled() ? 0.0 : (isDown() ? 1.0 : fade_.value());
    if (hover > 0.0) {
      QColor c = rowHover();
      c.setAlphaF(c.alphaF() * hover);
      p.setBrush(c);
      p.drawRoundedRect(r, 8, 8);
    }
    if (hasFocus()) {
      p.setBrush(rowFocus());
      p.drawRoundedRect(r, 8, 8);
    }

    qreal x = 8;
    const QRectF iconRect(x, (height() - kIcon) / 2.0, kIcon, kIcon);
    if (leftPainter_) {
      leftPainter_(p, iconRect);
      x += kIcon + 10;
    } else if (!icon_.isEmpty()) {
      Theme::drawIcon(p, icon_, iconRect, pal.iconTint, muted_ ? 0.55 : 1.0);
      x += kIcon + 10;
    }

    qreal right = width() - 8 - rightInset_;
    if (checkMark_) {
      Theme::drawIcon(p, QStringLiteral("check"), QRectF(right - 14, (height() - 14) / 2.0, 14, 14), accentText());
      right -= 14 + 8;
    }
    if (!trailing_.isEmpty()) {
      const QFont small = Theme::font(trailingBadge_ ? 11 : 12, trailingBadge_ ? QFont::DemiBold : QFont::Normal);
      const QFontMetricsF fm(small);
      const qreal tw = fm.horizontalAdvance(trailing_);
      p.setFont(small);
      if (trailingBadge_) {
        const qreal bw = std::max<qreal>(20, tw + 12);
        const QRectF badge(right - bw, (height() - 18) / 2.0, bw, 18);
        p.setPen(Qt::NoPen);
        p.setBrush(pal.light ? QColor(0x76, 0x68, 0xbf) : QColor(0x6d, 0x60, 0xc8));
        p.drawRoundedRect(badge, 9, 9);
        p.setPen(Qt::white);
        p.drawText(badge, Qt::AlignCenter, trailing_);
        right -= bw + 8;
      } else {
        p.setPen(mutedSmall());
        p.drawText(QRectF(right - tw, 0, tw + 1, height()), Qt::AlignVCenter | Qt::AlignRight, trailing_);
        right -= tw + 10;
      }
    }
    p.setFont(font());
    p.setPen(muted_ ? mutedSmall() : pal.text);
    const int avail = int(right - x);
    p.drawText(QRectF(x, 0, std::max(0, avail), height()), Qt::AlignVCenter | Qt::AlignLeft,
               fontMetrics().elidedText(text(), Qt::ElideRight, std::max(0, avail)));
  }

private:
  QString icon_;
  QString trailing_;
  bool trailingBadge_ = false;
  bool checkMark_ = false;
  bool muted_ = false;
  int rightInset_ = 0;
  LeftPainter leftPainter_;
  HoverFade fade_;
};

// A history entry: a PanelRow with a remove button that appears on hover or focus; Delete removes it.
class HistoryRow : public PanelRow {
public:
  HistoryRow(const QString &query, std::function<void()> onRemove, QWidget *parent)
      : PanelRow(QStringLiteral("history"), query, parent), onRemove_(std::move(onRemove)) {
    remove_ = new IconButton(QStringLiteral("close"), 24, 11, this);
    remove_->setToolTip(QStringLiteral("Remove from history"));
    remove_->setFocusPolicy(Qt::NoFocus);
    remove_->hide();
    QObject::connect(remove_, &QAbstractButton::clicked, this, [this]() { onRemove_(); });
    setRightInset(24);
  }

protected:
  void resizeEvent(QResizeEvent *) override { remove_->move(width() - 4 - remove_->width(), (height() - remove_->height()) / 2); }
  void enterEvent(QEnterEvent *e) override {
    remove_->show();
    PanelRow::enterEvent(e);
  }
  void leaveEvent(QEvent *e) override {
    if (!hasFocus()) remove_->hide();
    PanelRow::leaveEvent(e);
  }
  void focusInEvent(QFocusEvent *e) override {
    remove_->show();
    PanelRow::focusInEvent(e);
  }
  void focusOutEvent(QFocusEvent *e) override {
    if (!underMouse()) remove_->hide();
    PanelRow::focusOutEvent(e);
  }
  void keyPressEvent(QKeyEvent *e) override {
    if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
      if (!e->isAutoRepeat()) onRemove_();
      e->accept();
      return;
    }
    PanelRow::keyPressEvent(e);
  }

private:
  IconButton *remove_ = nullptr;
  std::function<void()> onRemove_;
};

// A full-width action button; `primary` is the violet action.
class WideButton : public QAbstractButton {
public:
  WideButton(const QString &label, bool primary, QWidget *parent) : QAbstractButton(parent), primary_(primary), fade_(this) {
    setText(label);
    setFont(Theme::font(13, QFont::Medium));
    setMinimumHeight(36);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  }
  void setIconName(const QString &icon) { icon_ = icon; }
  QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(text()) + 28 + (icon_.isEmpty() ? 0 : 22), 36}; }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }
  void keyPressEvent(QKeyEvent *e) override {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
      if (!e->isAutoRepeat()) click();
      e->accept();
      return;
    }
    QAbstractButton::keyPressEvent(e);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const bool light = Theme::palette().light;
    const qreal hover = !isEnabled() ? 0.0 : (isDown() ? 1.0 : fade_.value());
    QColor fill, border, textColor = Theme::palette().text;
    if (primary_) {
      fill = light ? QColor(0x76, 0x68, 0xbf) : QColor(0x66, 0x59, 0xb9);
      border = light ? QColor(0x76, 0x68, 0xbf) : QColor(0x81, 0x74, 0xda);
      textColor = Qt::white;
      fill = Theme::mix(fill, fill.lighter(114), std::max(hover, hasFocus() ? 1.0 : 0.0));
    } else {
      const QColor idle = light ? QColor(0xf1, 0xee, 0xf2) : QColor(0x2b, 0x29, 0x2c);
      const QColor hot = light ? QColor(0xe6, 0xe1, 0xe9) : QColor(0x37, 0x34, 0x38);
      fill = Theme::mix(idle, hot, hover);
      border = light ? rgba(55, 44, 57, .15) : rgba(255, 255, 255, .11);
      if (hasFocus()) border = Theme::palette().focusRing;
    }
    if (!isEnabled()) p.setOpacity(0.45);
    p.setPen(QPen(border, 1));
    p.setBrush(fill);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 10, 10);
    p.setFont(font());
    const int tw = fontMetrics().horizontalAdvance(text());
    if (!icon_.isEmpty() && tw + 22 < width() - 24) {
      const qreal x0 = (width() - tw - 22) / 2.0;
      Theme::drawIcon(p, icon_, QRectF(x0, (height() - 15) / 2.0, 15, 15), primary_ ? QColor(Qt::white) : Theme::palette().iconTint);
      p.setPen(textColor);
      p.drawText(QRectF(x0 + 22, 0, tw + 2, height()), Qt::AlignVCenter | Qt::AlignLeft, text());
      return;
    }
    p.setPen(textColor);
    p.drawText(rect().adjusted(12, 6, -12, -6), Qt::AlignCenter | Qt::TextWordWrap, text());
  }

private:
  bool primary_;
  QString icon_;
  HoverFade fade_;
};

// A compact text-only button for secondary actions in panel headers ("Clear", "Clear finished").
class LinkButton : public QAbstractButton {
public:
  LinkButton(const QString &label, QWidget *parent) : QAbstractButton(parent), fade_(this) {
    setText(label);
    setFont(Theme::font(12, QFont::Medium));
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::TabFocus);
    setFixedHeight(24);
  }
  QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(text()) + 16, 24}; }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }
  void keyPressEvent(QKeyEvent *e) override {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
      if (!e->isAutoRepeat()) click();
      e->accept();
      return;
    }
    QAbstractButton::keyPressEvent(e);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    if (!isEnabled()) p.setOpacity(0.45);
    const qreal hover = !isEnabled() ? 0.0 : std::max(fade_.value(), hasFocus() ? 1.0 : 0.0);
    if (hover > 0.0) {
      QColor c = rowHover();
      c.setAlphaF(c.alphaF() * hover);
      p.setPen(Qt::NoPen);
      p.setBrush(c);
      p.drawRoundedRect(QRectF(rect()), 7, 7);
    }
    p.setFont(font());
    p.setPen(Theme::mix(mutedSmall(), accentText(), hover));
    p.drawText(rect(), Qt::AlignCenter, text());
  }

private:
  HoverFade fade_;
};

// A list row surface (blacklist rule, watched tag): translucent fill with a hover lift.
class CardRow : public QWidget {
public:
  explicit CardRow(QWidget *parent) : QWidget(parent), fade_(this) {
    setMinimumHeight(38);
    setAttribute(Qt::WA_Hover, true);
  }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    const bool light = Theme::palette().light;
    const QColor idle = light ? rgba(55, 44, 57, .05) : rgba(255, 255, 255, .035);
    const QColor hot = light ? rgba(55, 44, 57, .085) : rgba(255, 255, 255, .065);
    p.setBrush(Theme::mix(idle, hot, fade_.value()));
    p.drawRoundedRect(QRectF(rect()), 10, 10);
  }

private:
  HoverFade fade_;
};

// A small result chip ("Saved", "Upvoted", "Favorited") with a tinted icon.
class ResultChip : public QWidget {
public:
  ResultChip(const QString &icon, const QString &label, const QColor &tint, QWidget *parent)
      : QWidget(parent), icon_(icon), label_(label), tint_(tint) {
    setFont(Theme::font(12, QFont::Medium));
    setFixedSize(sizeHint());
    setToolTip(label);
  }
  QSize sizeHint() const override { return {fontMetrics().horizontalAdvance(label_) + 12 + 13 + 5, 22}; }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(tint_, Theme::palette().light ? 0.13 : 0.17));
    p.drawRoundedRect(QRectF(rect()), 11, 11);
    Theme::drawIcon(p, icon_, QRectF(7, (height() - 13) / 2.0, 13, 13), tint_);
    p.setFont(font());
    p.setPen(Theme::palette().text);
    p.drawText(QRectF(7 + 13 + 5, 0, width(), height()), Qt::AlignVCenter | Qt::AlignLeft, label_);
  }

private:
  QString icon_;
  QString label_;
  QColor tint_;
};

// The download row's status glyph: a progress ring around the download icon while running, a check
// when complete, an exclamation when failed.
class DownloadGlyph : public QWidget {
public:
  DownloadGlyph(const DownloadJob &job, QWidget *parent) : QWidget(parent) {
    setFixedSize(34, 34);
    spin_.setDuration(1100);
    spin_.setStartValue(0.0);
    spin_.setEndValue(360.0);
    spin_.setLoopCount(-1);
    QObject::connect(&spin_, &QVariantAnimation::valueChanged, this, [this](const QVariant &v) {
      angle_ = v.toReal();
      update();
    });
    apply(job);
  }
  void apply(const DownloadJob &job) {
    status_ = job.status;
    fraction_ = job.totalBytes > 0 ? std::clamp(job.fraction, 0.0, 1.0) : -1.0;
    syncSpin();
    update();
  }

protected:
  void showEvent(QShowEvent *ev) override {
    QWidget::showEvent(ev);
    syncSpin();
  }
  void hideEvent(QHideEvent *ev) override {
    spin_.stop();
    QWidget::hideEvent(ev);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    const QRectF r = QRectF(rect()).adjusted(2, 2, -2, -2);
    QColor tint = accentText();
    QString icon = QStringLiteral("download");
    if (status_ == DownloadStatus::Complete) {
      tint = successColor();
      icon = QStringLiteral("check");
    } else if (status_ == DownloadStatus::Failed) {
      tint = errorColor();
      icon = QStringLiteral("info");
    } else if (status_ == DownloadStatus::Cancelled) {
      tint = mutedSmall();
      icon = QStringLiteral("minus");
    }
    p.setPen(Qt::NoPen);
    p.setBrush(withAlpha(tint, pal.light ? 0.12 : 0.16));
    p.drawEllipse(r);
    if (status_ == DownloadStatus::Running || status_ == DownloadStatus::Waiting) {
      p.setPen(QPen(withAlpha(tint, 0.25), 2.2));
      p.setBrush(Qt::NoBrush);
      p.drawEllipse(r.adjusted(1.1, 1.1, -1.1, -1.1));
      p.setPen(QPen(tint, 2.2, Qt::SolidLine, Qt::RoundCap));
      if (fraction_ >= 0 && status_ == DownloadStatus::Running) {
        p.drawArc(r.adjusted(1.1, 1.1, -1.1, -1.1), 90 * 16, -int(fraction_ * 360 * 16));
      } else {
        p.drawArc(r.adjusted(1.1, 1.1, -1.1, -1.1), int((90 - angle_) * 16), -80 * 16);
      }
    }
    Theme::drawIcon(p, icon, QRectF(r.center().x() - 8, r.center().y() - 8, 16, 16), tint);
  }

private:
  void syncSpin() {
    const bool indeterminate = status_ == DownloadStatus::Waiting || (status_ == DownloadStatus::Running && fraction_ < 0);
    if (isVisible() && indeterminate && Theme::motionMs(100) > 0) {
      if (spin_.state() != QAbstractAnimation::Running) spin_.start();
    } else {
      spin_.stop();
    }
  }
  DownloadStatus status_ = DownloadStatus::Waiting;
  qreal fraction_ = -1.0;
  qreal angle_ = 0.0;
  QVariantAnimation spin_;
};

// A keyboard shortcut row: title on the left, keycaps on the right.
class ShortcutRow : public QWidget {
public:
  ShortcutRow(const QString &title, const QString &keys, QWidget *parent) : QWidget(parent), title_(title), keys_(keys) {
    setFixedHeight(28);
  }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    const QFont kf = Theme::font(12, QFont::Medium);
    const QFontMetricsF kfm(kf);
    qreal right = width() - 6;
    const QStringList caps = keys_.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    p.setFont(kf);
    for (int i = caps.size() - 1; i >= 0; --i) {
      const qreal capW = std::max<qreal>(22, kfm.horizontalAdvance(caps[i]) + 12);
      const QRectF cap(right - capW, (height() - 22) / 2.0, capW, 22);
      p.setPen(Qt::NoPen);
      p.setBrush(pal.kbdBg);
      p.drawRoundedRect(cap, 6, 6);
      p.setPen(pal.kbdFg);
      p.drawText(cap, Qt::AlignCenter, caps[i]);
      right = cap.left() - 4;
    }
    p.setFont(Theme::font(13));
    p.setPen(pal.text);
    const qreal avail = std::max<qreal>(0.0, right - 16.0);
    p.drawText(QRectF(8, 0, avail, height()), Qt::AlignVCenter | Qt::AlignLeft,
               QFontMetrics(Theme::font(13)).elidedText(title_, Qt::ElideRight, int(avail)));
  }

private:
  QString title_;
  QString keys_;
};

QString inputStyle() {
  const auto &pal = Theme::palette();
  const QString bg = pal.light ? QStringLiteral("#f8f6f9") : QStringLiteral("#272528");
  const QString border = pal.light ? QStringLiteral("rgba(55,44,57,0.16)") : QStringLiteral("rgba(255,255,255,0.11)");
  return QStringLiteral("QLineEdit { background: %1; border: 1px solid %2; border-radius: 10px; color: %3; "
                        "padding: 0 11px; font-size: 14px; selection-background-color: %4; } "
                        "QLineEdit:focus { border-color: #8174ca; }")
      .arg(bg, border, pal.text.name(), pal.accent.name());
}

QLineEdit *makeInput(QWidget *parent, const QString &placeholder) {
  auto *edit = new QLineEdit(parent);
  edit->setPlaceholderText(placeholder);
  edit->setStyleSheet(inputStyle());
  edit->setFixedHeight(36);
  QPalette ep = edit->palette();
  ep.setColor(QPalette::PlaceholderText, Theme::palette().placeholder);
  edit->setPalette(ep);
  return edit;
}

// The "+" button beside an input: a 36px violet-tinted square.
IconButton *makeAddButton(QWidget *parent) {
  auto *btn = new IconButton(QStringLiteral("plus"), 36, 16, parent);
  btn->setActiveHighlight(true);
  btn->setToolTip(QStringLiteral("Add"));
  return btn;
}

IconButton *makeRemoveButton(QWidget *parent, const QString &tip) {
  auto *btn = new IconButton(QStringLiteral("close"), 26, 12, parent);
  btn->setSubtle(true);
  btn->setToolTip(tip);
  return btn;
}

QLabel *makeLabel(const QString &text, const QFont &font, const QColor &color, QWidget *parent) {
  auto *lbl = new QLabel(text, parent);
  lbl->setTextFormat(Qt::PlainText);
  lbl->setFont(font);
  lbl->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(color.name(QColor::HexArgb)));
  return lbl;
}

// An empty state: a soft icon, a line of text and an optional hint underneath.
QWidget *makeEmpty(const QString &icon, const QString &text, const QString &hint, QWidget *parent) {
  auto *box = new QWidget(parent);
  auto *v = new QVBoxLayout(box);
  v->setContentsMargins(12, 16, 12, 16);
  v->setSpacing(6);
  if (!icon.isEmpty()) {
    auto *ic = new QLabel(box);
    const qreal dpr = box->devicePixelRatioF() > 0 ? box->devicePixelRatioF() : 2.0;
    ic->setPixmap(Theme::icon(icon, 22, mutedSmall(), dpr));
    ic->setAlignment(Qt::AlignCenter);
    ic->setFixedHeight(26);
    v->addWidget(ic);
  }
  auto *lbl = makeLabel(text, Theme::font(13, QFont::Medium), Theme::palette().text, box);
  lbl->setAlignment(Qt::AlignCenter);
  lbl->setWordWrap(true);
  v->addWidget(lbl);
  if (!hint.isEmpty()) {
    auto *h = makeLabel(hint, Theme::font(12), mutedSmall(), box);
    h->setAlignment(Qt::AlignCenter);
    h->setWordWrap(true);
    v->addWidget(h);
  }
  return box;
}

// A panel header: bold title, optional muted subtitle, and a trailing widget (action or switch).
QWidget *makeHeader(const QString &title, const QString &subtitle, QWidget *trailing, QWidget *parent) {
  auto *row = new QWidget(parent);
  auto *h = new QHBoxLayout(row);
  h->setContentsMargins(6, 2, 2, 6);
  h->setSpacing(8);
  auto *col = new QVBoxLayout();
  col->setSpacing(1);
  col->addWidget(makeLabel(title, Theme::font(14, QFont::DemiBold), Theme::palette().text, row));
  if (!subtitle.isEmpty()) col->addWidget(makeLabel(subtitle, Theme::font(12), mutedSmall(), row));
  h->addLayout(col, 1);
  if (trailing) {
    trailing->setParent(row);
    h->addWidget(trailing, 0, Qt::AlignVCenter);
  }
  return row;
}

class Hairline : public QWidget {
public:
  explicit Hairline(QWidget *parent) : QWidget(parent) { setFixedHeight(9); }

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.fillRect(QRectF(8, height() / 2.0, width() - 16, 1), hairline());
  }
};

QWidget *makeSeparator(QWidget *parent) { return new Hairline(parent); }

// A scroll area that sizes itself to its content up to maxH, while still shrinking gracefully on short windows.
class ShrinkScrollArea : public QScrollArea {
public:
  explicit ShrinkScrollArea(int maxH, QWidget *parent) : QScrollArea(parent), maxH_(maxH) {
    setObjectName(QStringLiteral("panelScroll"));
    setFrameShape(QFrame::NoFrame);
    setWidgetResizable(true);
    setFocusPolicy(Qt::NoFocus);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setMaximumHeight(maxH_);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setStyleSheet(QStringLiteral(
        "QScrollArea { background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; } "
        "QScrollBar:vertical { background: transparent; width: 6px; margin: 0; } "
        "QScrollBar::handle:vertical { background: rgba(128,128,128,0.45); border-radius: 3px; min-height: 24px; } "
        "QScrollBar::add-line, QScrollBar::sub-line, QScrollBar::add-page, QScrollBar::sub-page { height: 0; background: none; }"));
  }
  void setContentHeight(int h) {
    contentH_ = std::max(0, h);
    updateGeometry();
  }
  QSize sizeHint() const override { return {QScrollArea::sizeHint().width(), std::min(maxH_, contentH_)}; }
  QSize minimumSizeHint() const override { return {0, std::min(80, contentH_)}; }

private:
  int maxH_;
  int contentH_ = 0;
};

// An eliding single-line text button (escapes nothing because drawText renders literally, never clips siblings).
class WatchTagButton : public QAbstractButton {
public:
  WatchTagButton(const QString &label, QWidget *parent) : QAbstractButton(parent), fade_(this) {
    setText(label);
    setFont(Theme::font(13));
    setFixedHeight(28);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    setMinimumWidth(0);
  }
  QSize sizeHint() const override { return {std::min(220, fontMetrics().horizontalAdvance(text()) + 12), 28}; }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }
  void keyPressEvent(QKeyEvent *e) override {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
      if (!e->isAutoRepeat()) click();
      e->accept();
      return;
    }
    QAbstractButton::keyPressEvent(e);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    if (hasFocus()) {
      p.setPen(Qt::NoPen);
      p.setBrush(rowFocus());
      p.drawRoundedRect(QRectF(rect()), 6, 6);
    }
    p.setFont(font());
    p.setPen(Theme::mix(pal.text, pal.tagHover, isEnabled() ? fade_.value() : 0.0));
    const int avail = std::max(0, width() - 8);
    p.drawText(QRectF(4, 0, avail, height()), Qt::AlignVCenter | Qt::AlignLeft,
               fontMetrics().elidedText(text(), Qt::ElideRight, avail));
  }

private:
  HoverFade fade_;
};

// Compact pill badge button for unseen watched-tag counts; activates cleanly on Enter/Space.
class UnseenBadgeButton : public QAbstractButton {
public:
  UnseenBadgeButton(const QString &label, QWidget *parent) : QAbstractButton(parent), fade_(this) {
    setText(label);
    setFont(Theme::font(11, QFont::DemiBold));
    setFixedHeight(22);
    setCursor(Qt::PointingHandCursor);
    setFocusPolicy(Qt::StrongFocus);
    setFixedWidth(fontMetrics().horizontalAdvance(label) + 16);
  }

protected:
  void enterEvent(QEnterEvent *) override { fade_.setTarget(true); }
  void leaveEvent(QEvent *) override { fade_.setTarget(false); }
  void keyPressEvent(QKeyEvent *e) override {
    if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
      if (!e->isAutoRepeat()) click();
      e->accept();
      return;
    }
    QAbstractButton::keyPressEvent(e);
  }
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    const QColor base = pal.light ? QColor(0x76, 0x68, 0xbf) : QColor(0x6d, 0x60, 0xc8);
    p.setPen(Qt::NoPen);
    p.setBrush(Theme::mix(base, base.lighter(116), isEnabled() ? fade_.value() : 0.0));
    p.drawRoundedRect(QRectF(rect()), 10, 10);
    if (hasFocus()) {
      p.setPen(QPen(pal.focusRing, 1.5));
      p.setBrush(Qt::NoBrush);
      p.drawRoundedRect(QRectF(rect()).adjusted(0.75, 0.75, -0.75, -0.75), 10, 10);
    }
    p.setFont(font());
    p.setPen(Qt::white);
    p.drawText(rect(), Qt::AlignCenter, text());
  }

private:
  HoverFade fade_;
};

ShrinkScrollArea *makeScrollBox(QWidget *parent, int maxH) {
  return new ShrinkScrollArea(maxH, parent);
}

// Sets the scroll area's body and sizes it like a CSS box with `max-height`: as tall as its content, capped at maxH.
void fillScrollBox(ShrinkScrollArea *sa, QWidget *body, int availW = 300) {
  sa->setWidget(body);
  if (auto *lay = body->layout()) lay->activate();
  const int content = body->hasHeightForWidth() ? body->heightForWidth(availW) : body->sizeHint().height();
  sa->setContentHeight(content);
}

QVBoxLayout *columnLayout(QWidget *w, int spacing, const QMargins &margins = {}) {
  auto *v = new QVBoxLayout(w);
  v->setContentsMargins(margins);
  v->setSpacing(spacing);
  return v;
}

const QMargins kPanelBody(4, 2, 4, 2);

QString ratingName(RatingFilter r) {
  switch (r) {
    case RatingFilter::Safe: return QStringLiteral("Safe");
    case RatingFilter::Questionable: return QStringLiteral("Questionable");
    case RatingFilter::Explicit: return QStringLiteral("Explicit");
    case RatingFilter::All: break;
  }
  return QStringLiteral("All ratings");
}

QString formatBytes(qint64 bytes) {
  if (bytes < 1024) return QStringLiteral("%1 B").arg(bytes);
  if (bytes < 1024 * 1024) return QStringLiteral("%1 KB").arg(bytes / 1024);
  return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

QString downloadProgressText(const DownloadJob &j) {
  if (j.status == DownloadStatus::Waiting) return QStringLiteral("Waiting…");
  if (j.totalBytes > 0) {
    return QStringLiteral("%1%  ·  %2 of %3")
        .arg(int(std::round(std::clamp(j.fraction, 0.0, 1.0) * 100.0)))
        .arg(formatBytes(j.receivedBytes), formatBytes(j.totalBytes));
  }
  return j.receivedBytes > 0 ? formatBytes(j.receivedBytes) : QStringLiteral("Starting…");
}

}  // namespace

QColor ratingColor(RatingFilter rating) {
  const bool light = Theme::palette().light;
  switch (rating) {
    case RatingFilter::Safe: return light ? QColor(0x2e, 0x9a, 0x62) : QColor(0x4c, 0xc3, 0x84);
    case RatingFilter::Questionable: return light ? QColor(0xc0, 0x86, 0x1c) : QColor(0xe8, 0xb3, 0x4a);
    case RatingFilter::Explicit: return light ? QColor(0xc8, 0x3e, 0x4d) : QColor(0xec, 0x67, 0x74);
    case RatingFilter::All: break;
  }
  return Theme::palette().iconTint;
}

QString ratingLetter(RatingFilter rating) {
  switch (rating) {
    case RatingFilter::Safe: return QStringLiteral("S");
    case RatingFilter::Questionable: return QStringLiteral("Q");
    case RatingFilter::Explicit: return QStringLiteral("E");
    case RatingFilter::All: break;
  }
  return {};
}

void paintRatingBadge(QPainter &p, const QRectF &rect, RatingFilter rating) {
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  const qreal side = std::min(rect.width(), rect.height());
  const QRectF r(rect.center().x() - side / 2.0, rect.center().y() - side / 2.0, side, side);
  const qreal radius = side * 0.3;
  if (rating == RatingFilter::All) {
    // Three stacked bars in the rating colours.
    QPainterPath clip;
    clip.addRoundedRect(r, radius, radius);
    p.setClipPath(clip);
    const RatingFilter parts[3] = {RatingFilter::Safe, RatingFilter::Questionable, RatingFilter::Explicit};
    for (int i = 0; i < 3; ++i) {
      p.fillRect(QRectF(r.left() + i * r.width() / 3.0, r.top(), r.width() / 3.0 + 0.5, r.height()), ratingColor(parts[i]));
    }
  } else {
    const QColor c = ratingColor(rating);
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawRoundedRect(r, radius, radius);
    QFont f = Theme::font(std::max(8, int(std::round(side * 0.62))), QFont::Bold);
    p.setFont(f);
    p.setPen(QColor(0xff, 0xff, 0xff));
    p.drawText(r.adjusted(0, -0.5, 0, -0.5), Qt::AlignCenter, ratingLetter(rating));
  }
  p.restore();
}

Popover *buildMenuPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 236, 460);
  pop->setContentPadding(6);
  auto *v = columnLayout(pop->contentWidget(), 2);

  auto addItem = [&](const QString &icon, const QString &label, const QString &panelId, std::function<void()> fn) {
    auto *row = new PanelRow(icon, label, pop->contentWidget());
    row->setActive(!panelId.isEmpty() && state.activePanel == panelId);
    // The window aligns a nested panel's top with the row that opened it.
    if (!panelId.isEmpty()) row->setObjectName(panelId);
    QObject::connect(row, &QAbstractButton::clicked, pop, [fn = std::move(fn)]() { fn(); });
    v->addWidget(row);
    return row;
  };

  addItem(QStringLiteral("history"), QStringLiteral("History"), QStringLiteral("history"),
          [cb]() { cb.openPanel(QStringLiteral("history")); });
  auto *rating = addItem({}, QStringLiteral("Rating"), QStringLiteral("filter"), [cb]() { cb.openPanel(QStringLiteral("filter")); });
  const RatingFilter current = state.settings.rating;
  rating->setLeftPainter([current](QPainter &p, const QRectF &r) { paintRatingBadge(p, r.adjusted(1, 1, -1, -1), current); });
  rating->setTrailing(current == RatingFilter::All ? QStringLiteral("All") : ratingName(current));
  addItem(QStringLiteral("refresh"), QStringLiteral("Refresh"), {}, [cb]() { cb.closeAll(); cb.refreshSearch(); })
      ->setTrailing(Platform::shortcutLabel(QStringLiteral("R")));
  v->addWidget(makeSeparator(pop->contentWidget()));

  int unseenTotal = 0;
  for (const auto &w : state.settings.watched) unseenTotal += w.unseen.size();
  auto *watched = addItem(QStringLiteral("tag"), QStringLiteral("Watched Tags"), QStringLiteral("watchlist"),
                          [cb]() { cb.openPanel(QStringLiteral("watchlist")); });
  if (unseenTotal > 0) watched->setTrailing(unseenTotal > 999 ? QStringLiteral("999+") : QString::number(unseenTotal), true);
  auto *bl = addItem(QStringLiteral("blacklist"), QStringLiteral("Blacklist"), QStringLiteral("blacklist"),
                     [cb]() { cb.openPanel(QStringLiteral("blacklist")); });
  bl->setTrailing(state.blacklistPaused ? QStringLiteral("Paused") : Platform::shortcutLabel(QStringLiteral("B")));
  v->addWidget(makeSeparator(pop->contentWidget()));

  addItem(QStringLiteral("user"), state.profile ? state.profile->name : QStringLiteral("Sign In"), QStringLiteral("account"),
          [cb]() { cb.openPanel(QStringLiteral("account")); });
  addItem(QStringLiteral("settings"), QStringLiteral("Settings"), QStringLiteral("settings"),
          [cb]() { cb.openPanel(QStringLiteral("settings")); });
  addItem(QStringLiteral("keyboard"), QStringLiteral("Keyboard Shortcuts"), QStringLiteral("shortcuts"),
          [cb]() { cb.openPanel(QStringLiteral("shortcuts")); })
      ->setTrailing(Platform::shortcutLabel(QStringLiteral("/")));
  return pop;
}

Popover *buildHistoryPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 340, 440);
  pop->setContentPadding(8);
  auto *v = columnLayout(pop->contentWidget(), 2);

  if (state.settings.history.isEmpty()) {
    v->addWidget(makeEmpty(QStringLiteral("history"), QStringLiteral("No recent searches"),
                           QStringLiteral("Searches you run show up here."), pop->contentWidget()));
    return pop;
  }

  auto *clear = new LinkButton(QStringLiteral("Clear"), nullptr);
  clear->setToolTip(QStringLiteral("Clear search history"));
  QObject::connect(clear, &QAbstractButton::clicked, pop, [cb]() { cb.clearHistory(); });
  v->addWidget(makeHeader(QStringLiteral("Recent searches"), {}, clear, pop->contentWidget()));

  auto *sa = makeScrollBox(pop->contentWidget(), 360);
  auto *body = new QWidget();
  auto *bv = columnLayout(body, 2);
  for (const QString &q : state.settings.history) {
    auto *row = new HistoryRow(q, [cb, q]() { cb.removeHistoryEntry(q); }, body);
    row->setToolTip(q);
    QObject::connect(row, &QAbstractButton::clicked, pop, [cb, q]() {
      cb.closeAll();
      cb.searchQuery(q);
    });
    bv->addWidget(row);
  }
  bv->addStretch(1);
  fillScrollBox(sa, body, std::max(120, std::min(340, host->width() - 10) - 16));
  v->addWidget(sa);
  return pop;
}

Popover *buildRatingPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 236, 260);
  pop->setContentPadding(6);
  auto *v = columnLayout(pop->contentWidget(), 2);

  static constexpr RatingFilter kOpts[4] = {RatingFilter::All, RatingFilter::Safe, RatingFilter::Questionable,
                                            RatingFilter::Explicit};
  for (RatingFilter opt : kOpts) {
    auto *row = new PanelRow({}, ratingName(opt), pop->contentWidget());
    row->setFixedHeight(34);
    row->setLeftPainter([opt](QPainter &p, const QRectF &r) { paintRatingBadge(p, r.adjusted(-1, -1, 1, 1), opt); });
    row->setChecked(state.settings.rating == opt);
    if (state.settings.rating == opt) row->setActive(true);
    QObject::connect(row, &QAbstractButton::clicked, pop, [cb, opt]() {
      cb.closeAll();
      cb.setRating(opt);
    });
    v->addWidget(row);
    if (opt == RatingFilter::All) v->addWidget(makeSeparator(pop->contentWidget()));
  }
  return pop;
}

Popover *buildSettingsPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 300, 420);
  pop->setContentPadding(10);
  auto *v = columnLayout(pop->contentWidget(), 6, QMargins(2, 0, 2, 2));
  const auto &pal = Theme::palette();

  for (const QString &issue : state.storageIssues) {
    auto *lbl = makeLabel(issue, Theme::font(12), errorColor(), pop->contentWidget());
    lbl->setWordWrap(true);
    lbl->setContentsMargins(2, 0, 2, 6);
    v->addWidget(lbl);
  }

  v->addWidget(makeLabel(QStringLiteral("Appearance"), Theme::font(12, QFont::DemiBold), mutedSmall(), pop->contentWidget()));
  auto *seg = new SegmentedControl({QStringLiteral("System"), QStringLiteral("Dark"), QStringLiteral("Light")},
                                   int(state.settings.theme), pop->contentWidget());
  seg->setAccessibleName(QStringLiteral("Theme"));
  QObject::connect(seg, &SegmentedControl::currentChanged, pop, [cb](int idx) { cb.setTheme(static_cast<ThemeMode>(idx)); });
  v->addWidget(seg);

  v->addSpacing(8);
  v->addWidget(makeLabel(QStringLiteral("Download folder"), Theme::font(12, QFont::DemiBold), mutedSmall(), pop->contentWidget()));
  auto *folderRow = new CardRow(pop->contentWidget());
  auto *fh = new QHBoxLayout(folderRow);
  fh->setContentsMargins(10, 5, 5, 5);
  fh->setSpacing(8);
  auto *folderIcon = new QLabel(folderRow);
  folderIcon->setPixmap(Theme::icon(QStringLiteral("folder"), 16, pal.iconTint, folderRow->devicePixelRatioF() > 0 ? folderRow->devicePixelRatioF() : 2.0));
  folderIcon->setFixedSize(16, 16);
  fh->addWidget(folderIcon);
  const bool hasFolder = !state.settings.downloadFolder.isEmpty();
  const QString folderName = hasFolder ? QDir(state.settings.downloadFolder).dirName() : QStringLiteral("Not set");
  auto *nameLbl = makeLabel(Theme::elided(Theme::font(13), folderName.isEmpty() ? state.settings.downloadFolder : folderName, 150),
                            Theme::font(13), hasFolder ? pal.text : mutedSmall(), folderRow);
  nameLbl->setToolTip(hasFolder ? state.settings.downloadFolder : QStringLiteral("Asked on the first download"));
  fh->addWidget(nameLbl, 1);
  auto *change = new PillButton(hasFolder ? QStringLiteral("Change") : QStringLiteral("Choose"), PillButton::Subtle, folderRow);
  change->setFixedHeight(28);
  change->setPillRadius(8);
  change->setFont(Theme::font(12, QFont::Medium));
  QObject::connect(change, &QAbstractButton::clicked, pop, [cb]() { cb.chooseDownloadFolder(); });
  fh->addWidget(change);
  v->addWidget(folderRow);

  v->addSpacing(8);
  v->addWidget(makeLabel(QStringLiteral("Updates"), Theme::font(12, QFont::DemiBold), mutedSmall(), pop->contentWidget()));
  auto *autoRow = new CardRow(pop->contentWidget());
  auto *ah = new QHBoxLayout(autoRow);
  ah->setContentsMargins(10, 6, 8, 6);
  ah->setSpacing(8);
  ah->addWidget(makeLabel(QStringLiteral("Automatic updates"), Theme::font(13), pal.text, autoRow), 1);
  auto *autoSw = new ToggleSwitch(state.autoUpdate, autoRow);
  autoSw->setAccessibleName(QStringLiteral("Automatic updates"));
  QObject::connect(autoSw, &QAbstractButton::toggled, pop, [cb](bool on) {
    if (cb.setAutoUpdate) cb.setAutoUpdate(on);
  });
  ah->addWidget(autoSw);
  v->addWidget(autoRow);

  auto *verRow = new CardRow(pop->contentWidget());
  auto *vh = new QHBoxLayout(verRow);
  vh->setContentsMargins(10, 5, 5, 5);
  vh->setSpacing(8);
  const bool hasUpdate = (state.updateState == QLatin1String("available") || state.updateState == QLatin1String("failed")) &&
                         !state.availableUpdateVersion.isEmpty();
  const bool busyUpdate = (state.updateState == QLatin1String("checking") || state.updateState == QLatin1String("downloading") ||
                           state.updateState == QLatin1String("staging") || state.updateState == QLatin1String("restarting"));
  const QString verText = hasUpdate
                              ? QStringLiteral("v%1 available").arg(state.availableUpdateVersion)
                              : QStringLiteral("Version v%1").arg(state.appVersion.isEmpty() ? QStringLiteral("1.0.0") : state.appVersion);
  vh->addWidget(makeLabel(verText, Theme::font(13), hasUpdate ? pal.accent : mutedSmall(), verRow), 1);
  const QString btnLabel = hasUpdate
                               ? QStringLiteral("Install")
                               : (state.updateState == QLatin1String("checking")
                                      ? QStringLiteral("Checking…")
                                      : (busyUpdate ? QStringLiteral("Updating…") : QStringLiteral("Check")));
  auto *updBtn = new PillButton(btnLabel, hasUpdate ? PillButton::Accent : PillButton::Subtle, verRow);
  updBtn->setFixedHeight(28);
  updBtn->setPillRadius(8);
  updBtn->setFont(Theme::font(12, QFont::Medium));
  updBtn->setEnabled(!busyUpdate);
  QObject::connect(updBtn, &QAbstractButton::clicked, pop, [cb, hasUpdate]() {
    if (hasUpdate) {
      if (cb.installUpdate) cb.installUpdate();
    } else if (cb.checkUpdates) {
      cb.checkUpdates();
    }
  });
  vh->addWidget(updBtn);
  v->addWidget(verRow);
  return pop;
}

Popover *buildAccountPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 300, 420);
  pop->setContentPadding(10);
  const auto &pal = Theme::palette();

  if (state.profile.has_value()) {
    auto *v = columnLayout(pop->contentWidget(), 8, kPanelBody);
    auto *who = new QWidget(pop->contentWidget());
    auto *wh = new QHBoxLayout(who);
    wh->setContentsMargins(2, 2, 2, 6);
    wh->setSpacing(10);
    struct Avatar : QWidget {
      QString letter;
      using QWidget::QWidget;
      void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::palette().light ? QColor(0x76, 0x68, 0xbf) : QColor(0x6d, 0x60, 0xc8));
        p.drawEllipse(QRectF(rect()));
        p.setPen(Qt::white);
        p.setFont(Theme::font(16, QFont::DemiBold));
        p.drawText(rect(), Qt::AlignCenter, letter);
      }
    };
    auto *avatar = new Avatar(who);
    avatar->letter = state.profile->name.left(1).toUpper();
    avatar->setFixedSize(38, 38);
    wh->addWidget(avatar);
    auto *col = new QVBoxLayout();
    col->setSpacing(1);
    auto *nameLbl = makeLabel(Theme::elided(Theme::font(15, QFont::DemiBold), state.profile->name, 210),
                              Theme::font(15, QFont::DemiBold), pal.text, who);
    nameLbl->setToolTip(state.profile->name);
    col->addWidget(nameLbl);
    col->addWidget(makeLabel(QStringLiteral("Signed in to e621"), Theme::font(12), mutedSmall(), who));
    wh->addLayout(col, 1);
    v->addWidget(who);
    if (state.accountRefreshPending) {
      auto *ref = new WideButton(QStringLiteral("Refresh results"), true, pop->contentWidget());
      ref->setIconName(QStringLiteral("refresh"));
      QObject::connect(ref, &QAbstractButton::clicked, pop, [cb]() { cb.refreshAccountResults(); });
      v->addWidget(ref);
    }
    auto *out = new WideButton(state.accountBusy ? QStringLiteral("Signing out…") : QStringLiteral("Sign Out"), false,
                               pop->contentWidget());
    out->setEnabled(!state.accountBusy);
    QObject::connect(out, &QAbstractButton::clicked, pop, [cb]() { cb.logout(); });
    v->addWidget(out);
    return pop;
  }

  auto *v = columnLayout(pop->contentWidget(), 12, kPanelBody);
  v->addWidget(makeHeader(QStringLiteral("Sign in to e621"), QStringLiteral("Upvote, favorite and sync your blacklist."), nullptr,
                          pop->contentWidget()));
  const QColor labelColor = pal.light ? QColor(0x66, 0x5f, 0x69) : QColor(0xbd, 0xb6, 0xbb);

  if (!state.accountIssue.isEmpty()) {
    auto *box = new QWidget(pop->contentWidget());
    auto *bv = columnLayout(box, 8);
    auto *issue = makeLabel(state.accountIssue, Theme::font(13), errorColor(), box);
    issue->setWordWrap(true);
    auto *retry = new WideButton(state.accountBusy ? QStringLiteral("Checking…") : QStringLiteral("Retry"), false, box);
    retry->setIconName(QStringLiteral("refresh"));
    retry->setEnabled(!state.accountBusy);
    QObject::connect(retry, &QAbstractButton::clicked, pop, [cb]() { cb.retryAccount(); });
    bv->addWidget(issue);
    bv->addWidget(retry);
    v->addWidget(box);
  }

  auto addField = [&](const QString &label, QLineEdit *edit) {
    auto *field = new QWidget(pop->contentWidget());
    auto *fv = columnLayout(field, 5);
    fv->addWidget(makeLabel(label, Theme::font(12, QFont::Medium), labelColor, field));
    edit->setParent(field);
    fv->addWidget(edit);
    v->addWidget(field);
  };
  auto *uEdit = makeInput(nullptr, {});
  uEdit->setAccessibleName(QStringLiteral("Username"));
  uEdit->setProperty("initialFocus", true);
  auto *kEdit = makeInput(nullptr, {});
  kEdit->setEchoMode(QLineEdit::Password);
  kEdit->setAccessibleName(QStringLiteral("API Key"));
  addField(QStringLiteral("Username"), uEdit);
  addField(QStringLiteral("API Key"), kEdit);

  auto *submit = new WideButton(state.accountBusy ? QStringLiteral("Signing in…") : QStringLiteral("Sign In"), true,
                                pop->contentWidget());
  submit->setEnabled(!state.accountBusy);
  auto doSubmit = [cb, uEdit, kEdit, submit]() {
    if (!submit->isEnabled()) return;
    const QString u = uEdit->text().trimmed();
    const QString k = kEdit->text().trimmed();
    if (u.isEmpty()) {
      uEdit->setFocus();
      return;
    }
    if (k.isEmpty()) {
      kEdit->setFocus();
      return;
    }
    submit->setEnabled(false);
    submit->setText(QStringLiteral("Signing in…"));
    cb.login(u, k);
  };
  QObject::connect(submit, &QAbstractButton::clicked, pop, doSubmit);
  QObject::connect(uEdit, &QLineEdit::returnPressed, pop, [kEdit]() { kEdit->setFocus(); });
  QObject::connect(kEdit, &QLineEdit::returnPressed, pop, doSubmit);
  v->addSpacing(2);
  v->addWidget(submit);
  return pop;
}

Popover *buildBlacklistPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 360, 600);
  pop->setContentPadding(10);
  auto *v = columnLayout(pop->contentWidget(), 0, kPanelBody);
  const auto &pal = Theme::palette();

  if (!state.profile.has_value()) {
    v->addWidget(makeEmpty(QStringLiteral("blacklist"), QStringLiteral("Your blacklist lives in your e621 account"),
                           QStringLiteral("Sign in to edit it and hide matching posts."), pop->contentWidget()));
    auto *btn = new WideButton(QStringLiteral("Sign In"), true, pop->contentWidget());
    QObject::connect(btn, &QAbstractButton::clicked, pop, [cb]() { cb.openPanel(QStringLiteral("account")); });
    v->addWidget(btn);
    return pop;
  }

  int off = 0;
  for (const auto &r : state.blacklist) off += r.enabled ? 0 : 1;
  QString subtitle = state.blacklist.isEmpty() ? QStringLiteral("No rules yet")
                     : state.blacklist.size() == 1 ? QStringLiteral("1 rule")
                                                   : QStringLiteral("%1 rules").arg(state.blacklist.size());
  if (off > 0) subtitle += QStringLiteral(" · %1 off").arg(off);
  auto *master = new ToggleSwitch(!state.blacklistPaused, nullptr);
  master->setAccessibleName(QStringLiteral("Blacklist enabled"));
  master->setToolTip(state.blacklistPaused ? QStringLiteral("Turn the blacklist back on") : QStringLiteral("Pause the whole blacklist"));
  QObject::connect(master, &QAbstractButton::toggled, pop, [cb](bool on) { cb.setBlacklistPaused(!on); });
  v->addWidget(makeHeader(QStringLiteral("Blacklist"), subtitle, master, pop->contentWidget()));

  if (state.blacklistPaused) {
    auto *note = makeLabel(QStringLiteral("Paused: every post is shown. Your rules are kept."), Theme::font(12), accentText(),
                           pop->contentWidget());
    note->setWordWrap(true);
    note->setContentsMargins(6, 0, 6, 8);
    v->addWidget(note);
  }

  auto *addRow = new QHBoxLayout();
  addRow->setSpacing(8);
  auto *edit = makeInput(pop->contentWidget(), QStringLiteral("Add a tag or rule, e.g. gore"));
  edit->setProperty("initialFocus", true);
  auto *addBtn = makeAddButton(pop->contentWidget());
  auto doAdd = [cb, edit]() {
    const QString rule = edit->text().trimmed();
    if (rule.isEmpty()) return;
    edit->clear();
    cb.addBlacklistRule(rule);
  };
  QObject::connect(addBtn, &QAbstractButton::clicked, pop, doAdd);
  QObject::connect(edit, &QLineEdit::returnPressed, pop, doAdd);
  addRow->addWidget(edit, 1);
  addRow->addWidget(addBtn);
  v->addLayout(addRow);

  v->addSpacing(10);
  auto *sa = makeScrollBox(pop->contentWidget(), std::max(160, int(host->height() * 0.5)));
  auto *body = new QWidget();
  auto *bv = columnLayout(body, 4);
  if (state.blacklist.isEmpty()) {
    bv->addWidget(makeEmpty({}, QStringLiteral("Nothing is blacklisted"), QStringLiteral("Rules use e621 tag syntax."), body));
  }
  for (int i = 0; i < state.blacklist.size(); ++i) {
    const auto &r = state.blacklist[i];
    auto *row = new CardRow(body);
    auto *hl = new QHBoxLayout(row);
    hl->setContentsMargins(10, 5, 5, 5);
    hl->setSpacing(10);
    auto *tog = new ToggleSwitch(r.enabled, row, QSize(30, 18));
    tog->setToolTip(r.enabled ? QStringLiteral("Turn this rule off") : QStringLiteral("Turn this rule on"));
    tog->setAccessibleName(r.text);
    QObject::connect(tog, &QAbstractButton::toggled, pop, [cb, i]() { cb.toggleBlacklistRule(i); });
    auto *lbl = makeLabel(r.text, Theme::font(13), (r.enabled && !state.blacklistPaused) ? pal.text : mutedSmall(), row);
    lbl->setWordWrap(true);
    lbl->setMinimumWidth(0);
    lbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (!r.enabled) {
      QFont f = lbl->font();
      f.setStrikeOut(true);
      lbl->setFont(f);
    }
    auto *rem = makeRemoveButton(row, QStringLiteral("Remove rule"));
    QObject::connect(rem, &QAbstractButton::clicked, pop, [cb, i]() { cb.removeBlacklistRule(i); });
    hl->addWidget(tog, 0, Qt::AlignVCenter);
    hl->addWidget(lbl, 1);
    hl->addWidget(rem, 0, Qt::AlignVCenter);
    bv->addWidget(row);
  }
  bv->addStretch(1);
  fillScrollBox(sa, body, std::max(120, std::min(360, host->width() - 10) - 28));
  v->addWidget(sa);

  if (!state.blacklistStatus.isEmpty()) {
    v->addSpacing(8);
    auto *st = makeLabel(state.blacklistStatus, Theme::font(12), mutedSmall(), pop->contentWidget());
    st->setContentsMargins(6, 0, 6, 0);
    v->addWidget(st);
  }
  if (!state.blacklistIssue.isEmpty()) {
    v->addSpacing(8);
    auto *issue = makeLabel(state.blacklistIssue, Theme::font(12), errorColor(), pop->contentWidget());
    issue->setWordWrap(true);
    issue->setContentsMargins(6, 0, 6, 6);
    v->addWidget(issue);
    auto *retry = new WideButton(QStringLiteral("Retry sync"), false, pop->contentWidget());
    retry->setIconName(QStringLiteral("refresh"));
    QObject::connect(retry, &QAbstractButton::clicked, pop, [cb]() { cb.retryBlacklistSync(); });
    v->addWidget(retry);
  }
  return pop;
}

Popover *buildWatchlistPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 340, 600);
  pop->setContentPadding(10);
  auto *v = columnLayout(pop->contentWidget(), 0, kPanelBody);

  auto *refresh = new IconButton(QStringLiteral("refresh"), 30, 16, nullptr);
  refresh->setToolTip(QStringLiteral("Check for new posts"));
  QObject::connect(refresh, &QAbstractButton::clicked, pop, [cb]() { cb.refreshWatched(); });
  int unseen = 0;
  for (const auto &w : state.settings.watched) unseen += w.unseen.size();
  const QString subtitle = state.settings.watched.isEmpty() ? QStringLiteral("Get notified about new posts")
                           : unseen > 0                     ? QStringLiteral("%1 new posts").arg(unseen)
                                                            : QStringLiteral("All caught up");
  v->addWidget(makeHeader(QStringLiteral("Watched Tags"), subtitle, refresh, pop->contentWidget()));

  auto *addRow = new QHBoxLayout();
  addRow->setSpacing(8);
  auto *edit = makeInput(pop->contentWidget(), QStringLiteral("Watch a tag"));
  edit->setProperty("initialFocus", true);
  auto *addBtn = makeAddButton(pop->contentWidget());
  auto doAdd = [cb, edit]() {
    const QString tag = edit->text().trimmed();
    if (tag.isEmpty()) return;
    edit->clear();
    cb.addWatchedTag(tag);
  };
  QObject::connect(addBtn, &QAbstractButton::clicked, pop, doAdd);
  QObject::connect(edit, &QLineEdit::returnPressed, pop, doAdd);
  addRow->addWidget(edit, 1);
  addRow->addWidget(addBtn);
  v->addLayout(addRow);

  v->addSpacing(10);
  auto *sa = makeScrollBox(pop->contentWidget(), std::max(160, int(host->height() * 0.5)));
  auto *body = new QWidget();
  auto *bv = columnLayout(body, 4);
  if (state.settings.watched.isEmpty()) {
    bv->addWidget(makeEmpty({}, QStringLiteral("No watched tags yet"), {}, body));
  }
  for (const auto &w : state.settings.watched) {
    auto *row = new CardRow(body);
    auto *hl = new QHBoxLayout(row);
    hl->setContentsMargins(6, 4, 5, 4);
    hl->setSpacing(6);

    auto *nameBtn = new WatchTagButton(w.name, row);
    nameBtn->setToolTip(QStringLiteral("Search %1").arg(w.name));
    QObject::connect(nameBtn, &QAbstractButton::clicked, pop, [cb, tag = w.name]() {
      cb.closeAll();
      cb.searchQuery(tag);
    });
    hl->addWidget(nameBtn, 1);

    if (!w.unseen.isEmpty()) {
      // Unseen count; clicking it marks the tag read.
      auto *cnt = new UnseenBadgeButton(
          w.unseen.size() > 999 ? QStringLiteral("999+ new") : QStringLiteral("%1 new").arg(w.unseen.size()), row);
      cnt->setToolTip(QStringLiteral("Mark all read"));
      QObject::connect(cnt, &QAbstractButton::clicked, pop, [cb, tag = w.name]() { cb.markWatchedRead(tag); });
      hl->addWidget(cnt, 0, Qt::AlignVCenter);
    }

    auto *rem = makeRemoveButton(row, QStringLiteral("Stop watching"));
    QObject::connect(rem, &QAbstractButton::clicked, pop, [cb, tag = w.name]() { cb.removeWatchedTag(tag); });
    hl->addWidget(rem, 0, Qt::AlignVCenter);
    bv->addWidget(row);
  }
  bv->addStretch(1);
  fillScrollBox(sa, body, std::max(120, std::min(340, host->width() - 10) - 28));
  v->addWidget(sa);
  return pop;
}

Popover *buildDownloadsPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb) {
  auto *pop = new Popover(host, 360, 520);
  pop->setContentPadding(10);
  auto *v = columnLayout(pop->contentWidget(), 0, kPanelBody);
  const auto &pal = Theme::palette();

  if (state.downloads.isEmpty()) {
    v->addWidget(makeEmpty(QStringLiteral("download"), QStringLiteral("No downloads yet"),
                           QStringLiteral("Press %1 in the viewer to save a post.")
                               .arg(Platform::shortcutLabel(QStringLiteral("D"))),
                           pop->contentWidget()));
    return pop;
  }

  int active = 0;
  int finished = 0;
  for (const auto &j : state.downloads) (j.isActive() ? active : finished) += 1;
  LinkButton *clear = nullptr;
  if (finished > 0) {
    clear = new LinkButton(QStringLiteral("Clear finished"), nullptr);
    QObject::connect(clear, &QAbstractButton::clicked, pop, [cb]() { cb.clearFinishedDownloads(); });
  }
  v->addWidget(makeHeader(QStringLiteral("Downloads"), active > 0 ? QStringLiteral("%1 in progress").arg(active) : QString(), clear,
                          pop->contentWidget()));

  const int saAvailW = std::max(120, std::min(360, host->width() - 10) - 28);
  auto *sa = makeScrollBox(pop->contentWidget(), std::min(440, std::max(200, int(host->height() * 0.6))));
  auto *body = new QWidget();
  auto *bv = columnLayout(body, 0);

  // Newest first.
  for (int i = state.downloads.size() - 1; i >= 0; --i) {
    const auto &j = state.downloads[i];
    const bool hasRetry = !j.isActive() && (j.status == DownloadStatus::Failed || j.status == DownloadStatus::Cancelled);
    auto *row = new QWidget(body);
    row->setObjectName(QStringLiteral("download:") + j.id);
    row->setProperty("resultCount", int(j.result.size()));
    auto *hl = new QHBoxLayout(row);
    hl->setContentsMargins(4, 8, 2, 8);
    hl->setSpacing(10);
    auto *glyph = new DownloadGlyph(j, row);
    glyph->setObjectName(QStringLiteral("glyph"));
    hl->addWidget(glyph, 0, Qt::AlignTop);

    auto *info = new QVBoxLayout();
    info->setSpacing(4);
    QString title = QStringLiteral("Post #%1").arg(j.postId);
    if (j.combined) title += QStringLiteral("  ·  Save +");
    info->addWidget(makeLabel(title, Theme::font(13, QFont::DemiBold), pal.text, row));

    QStringList messages;
    QVector<ResultChip *> chipWidgets;
    for (const QString &res : j.result) {
      if (res == QLatin1String("Downloaded") || res == QLatin1String("Saved")) {
        chipWidgets.push_back(new ResultChip(QStringLiteral("download"), QStringLiteral("Saved"), successColor(), row));
      } else if (res == QLatin1String("Already saved")) {
        chipWidgets.push_back(new ResultChip(QStringLiteral("check"), QStringLiteral("Already saved"), successColor(), row));
      } else if (res == QLatin1String("Upvoted")) {
        chipWidgets.push_back(new ResultChip(QStringLiteral("upvote"), QStringLiteral("Upvoted"), accentText(), row));
      } else if (res == QLatin1String("Favorited")) {
        chipWidgets.push_back(new ResultChip(QStringLiteral("favorite"), QStringLiteral("Favorited"),
                                             pal.light ? QColor(0xc8, 0x3e, 0x78) : QColor(0xf0, 0x7a, 0xa8), row));
      } else if (res != QLatin1String("Cancelled")) {
        messages << res;
      }
    }
    const int chipCount = chipWidgets.size();
    if (chipCount > 0) {
      // Wrap chips onto a second line when they would crowd the Retry/Cancel button.
      const int maxChipRowW = std::max(110, saAvailW - 6 - 44 - 6 - (hasRetry ? 84 : (j.isActive() ? 38 : 0)));
      QHBoxLayout *chipRow = nullptr;
      int rowW = 0;
      for (ResultChip *chip : chipWidgets) {
        const int cw = chip->sizeHint().width();
        if (!chipRow || (rowW > 0 && rowW + 5 + cw > maxChipRowW)) {
          if (chipRow) chipRow->addStretch(1);
          chipRow = new QHBoxLayout();
          chipRow->setSpacing(5);
          info->addLayout(chipRow);
          rowW = 0;
        }
        chipRow->addWidget(chip);
        rowW += (rowW > 0 ? 5 : 0) + cw;
      }
      if (chipRow) chipRow->addStretch(1);
    }

    if (j.isActive()) {
      auto *progress = makeLabel(downloadProgressText(j), Theme::font(12), mutedSmall(), row);
      progress->setObjectName(QStringLiteral("progress"));
      info->addWidget(progress);
    } else if (j.status == DownloadStatus::Cancelled) {
      info->addWidget(makeLabel(QStringLiteral("Cancelled"), Theme::font(12), mutedSmall(), row));
    } else if (j.status == DownloadStatus::Failed && messages.isEmpty() && chipCount == 0) {
      messages << QStringLiteral("Download failed");
    }
    for (const QString &m : messages) {
      auto *lbl = makeLabel(m, Theme::font(12), j.status == DownloadStatus::Failed ? errorColor() : mutedSmall(), row);
      lbl->setWordWrap(true);
      lbl->setMinimumWidth(0);
      lbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
      info->addWidget(lbl);
    }
    hl->addLayout(info, 1);

    if (j.isActive()) {
      auto *cancel = new IconButton(QStringLiteral("close"), 28, 13, row);
      cancel->setToolTip(QStringLiteral("Cancel"));
      QObject::connect(cancel, &QAbstractButton::clicked, pop, [cb, id = j.id]() { cb.cancelDownload(id); });
      hl->addWidget(cancel, 0, Qt::AlignVCenter);
    } else if (hasRetry) {
      auto *retry = new PillButton(QStringLiteral("Retry"), PillButton::Subtle, row);
      retry->setIconName(QStringLiteral("refresh"), 13);
      retry->setFont(Theme::font(12, QFont::Medium));
      retry->setFixedHeight(28);
      retry->setPillRadius(8);
      retry->setToolTip(j.combined ? QStringLiteral("Save, upvote and favorite again") : QStringLiteral("Download again"));
      QObject::connect(retry, &QAbstractButton::clicked, pop, [cb, id = j.id]() { cb.retryDownload(id); });
      hl->addWidget(retry, 0, Qt::AlignVCenter);
    }
    bv->addWidget(row);
    if (i > 0) bv->addWidget(makeSeparator(body));
  }
  bv->addStretch(1);
  fillScrollBox(sa, body, saAvailW);
  v->addWidget(sa);
  return pop;
}

bool updateDownloadRow(Popover *pop, const DownloadJob &job) {
  if (!pop) return false;
  QWidget *row = pop->findChild<QWidget *>(QStringLiteral("download:") + job.id);
  if (!row) return false;
  if (row->property("resultCount").toInt() != job.result.size()) return false;
  auto *progress = row->findChild<QLabel *>(QStringLiteral("progress"));
  auto *glyph = dynamic_cast<DownloadGlyph *>(row->findChild<QWidget *>(QStringLiteral("glyph")));
  if (!progress || !glyph || !job.isActive()) return false;
  progress->setText(downloadProgressText(job));
  glyph->apply(job);
  return true;
}

Popover *buildShortcutsPopover(QWidget *host) {
  auto *pop = new Popover(host, 320, 560);
  pop->setContentPadding(10);
  auto *v = columnLayout(pop->contentWidget(), 0);

  struct Row {
    QString label;
    QString keys;
  };
  struct Group {
    QString title;
    QVector<Row> rows;
  };
  auto mod = [](const char *k) { return Platform::shortcutSpacedLabel(QString::fromLatin1(k)); };
  const QVector<Group> groups = {
      {QStringLiteral("Browse"),
       {{QStringLiteral("Move through posts"), QStringLiteral("← ↑ → ↓")},
        {QStringLiteral("Open post"), QStringLiteral("Space")},
        {QStringLiteral("Search"), mod("L")},
        {QStringLiteral("Refresh"), mod("R")}}},
      {QStringLiteral("Panels"),
       {{QStringLiteral("Blacklist"), mod("B")},
        {QStringLiteral("Watched Tags"), mod("T")},
        {QStringLiteral("Keyboard Shortcuts"), mod("/")}}},
      {QStringLiteral("Post"),
       {{QStringLiteral("Download"), mod("D")},
        {QStringLiteral("Upvote"), mod("U")},
        {QStringLiteral("Favorite"), mod("F")},
        {QStringLiteral("Download, upvote, favorite"), mod("S")},
        {QStringLiteral("Tags panel"), QStringLiteral("B")},
        {QStringLiteral("Details panel"), QStringLiteral("I")},
        {QStringLiteral("Copy link"), QStringLiteral("C")},
        {QStringLiteral("Close viewer"), QStringLiteral("Esc")}}},
      {QStringLiteral("Video"),
       {{QStringLiteral("Play / pause"), QStringLiteral("Space")},
        {QStringLiteral("Seek ±5 s"), QStringLiteral("J / L")},
        {QStringLiteral("Mute"), QStringLiteral("M")},
        {QStringLiteral("Volume"), QStringLiteral("⇧ ↑ / ↓")}}},
  };
  auto *sa = makeScrollBox(pop->contentWidget(), 540);
  auto *body = new QWidget();
  auto *bv = columnLayout(body, 0);
  bool first = true;
  for (const auto &g : groups) {
    auto *title = makeLabel(g.title, Theme::font(12, QFont::DemiBold), mutedSmall(), body);
    title->setContentsMargins(8, first ? 0 : 10, 8, 4);
    bv->addWidget(title);
    first = false;
    for (const auto &r : g.rows) {
      bv->addWidget(new ShortcutRow(r.label, r.keys, body));
    }
  }
  fillScrollBox(sa, body, std::max(120, std::min(320, host->width() - 10) - 20));
  v->addWidget(sa);
  return pop;
}

}  // namespace libfurry
