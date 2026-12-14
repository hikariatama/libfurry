#include "video_controls.h"

#include "theme.h"
#include <QHBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <iterator>

namespace libfurry {

namespace {
constexpr double kSpeedSteps[] = {0.5, 0.75, 1.0, 1.25, 1.5, 2.0};

QString formatSpeedText(qreal rate) {
  if (std::abs(rate - 1.0) < 0.01) return QStringLiteral("1×");
  if (std::abs(rate - 2.0) < 0.01) return QStringLiteral("2×");
  if (std::abs(rate - 0.5) < 0.01) return QStringLiteral("0.5×");
  if (std::abs(rate - 1.5) < 0.01) return QStringLiteral("1.5×");
  return QStringLiteral("%1×").arg(rate, 0, 'f', 2);
}

void paintSpeakerGlyph(QPainter &p, const QRectF &r, bool muted, float vol, const QColor &tint) {
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  const qreal u = r.width() / 16.0;
  const qreal ox = r.left();
  const qreal oy = r.top();

  // Speaker cone
  QPainterPath cone;
  cone.moveTo(ox + 2.2 * u, oy + 6.0 * u);
  cone.lineTo(ox + 5.0 * u, oy + 6.0 * u);
  cone.lineTo(ox + 8.4 * u, oy + 3.2 * u);
  cone.lineTo(ox + 8.4 * u, oy + 12.8 * u);
  cone.lineTo(ox + 5.0 * u, oy + 10.0 * u);
  cone.lineTo(ox + 2.2 * u, oy + 10.0 * u);
  cone.closeSubpath();
  p.setPen(Qt::NoPen);
  p.setBrush(tint);
  p.drawPath(cone);

  QPen pen(tint, std::max<qreal>(1.4, 1.45 * u), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
  p.setPen(pen);
  p.setBrush(Qt::NoBrush);

  if (muted || vol <= 0.001f) {
    p.drawLine(QPointF(ox + 10.8 * u, oy + 5.7 * u), QPointF(ox + 14.3 * u, oy + 10.3 * u));
    p.drawLine(QPointF(ox + 14.3 * u, oy + 5.7 * u), QPointF(ox + 10.8 * u, oy + 10.3 * u));
  } else {
    // Low wave
    p.drawArc(QRectF(ox + 8.4 * u, oy + 5.2 * u, 3.6 * u, 5.6 * u), -48 * 16, 96 * 16);
    if (vol >= 0.45f) {
      // High wave
      p.drawArc(QRectF(ox + 8.9 * u, oy + 3.2 * u, 5.8 * u, 9.6 * u), -50 * 16, 100 * 16);
    }
  }
  p.restore();
}

void paintLoopGlyph(QPainter &p, const QRectF &r, const QColor &tint) {
  p.save();
  p.setRenderHint(QPainter::Antialiasing, true);
  const qreal u = r.width() / 16.0;
  const qreal ox = r.left();
  const qreal oy = r.top();

  QPen pen(tint, std::max<qreal>(1.4, 1.45 * u), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
  p.setPen(pen);
  p.setBrush(Qt::NoBrush);

  // Top arrow path (left -> right)
  QPainterPath top;
  top.moveTo(ox + 2.5 * u, oy + 7.2 * u);
  top.lineTo(ox + 2.5 * u, oy + 5.6 * u);
  top.quadTo(ox + 2.5 * u, oy + 4.2 * u, ox + 4.0 * u, oy + 4.2 * u);
  top.lineTo(ox + 12.6 * u, oy + 4.2 * u);
  p.drawPath(top);
  p.drawLine(QPointF(ox + 10.8 * u, oy + 2.4 * u), QPointF(ox + 12.8 * u, oy + 4.2 * u));
  p.drawLine(QPointF(ox + 10.8 * u, oy + 6.0 * u), QPointF(ox + 12.8 * u, oy + 4.2 * u));

  // Bottom arrow path (right -> left)
  QPainterPath bot;
  bot.moveTo(ox + 13.5 * u, oy + 8.8 * u);
  bot.lineTo(ox + 13.5 * u, oy + 10.4 * u);
  bot.quadTo(ox + 13.5 * u, oy + 11.8 * u, ox + 12.0 * u, oy + 11.8 * u);
  bot.lineTo(ox + 3.4 * u, oy + 11.8 * u);
  p.drawPath(bot);
  p.drawLine(QPointF(ox + 5.2 * u, oy + 10.0 * u), QPointF(ox + 3.2 * u, oy + 11.8 * u));
  p.drawLine(QPointF(ox + 5.2 * u, oy + 13.6 * u), QPointF(ox + 3.2 * u, oy + 11.8 * u));

  p.restore();
}
}  // namespace

// --- VideoScrubber ---

VideoScrubber::VideoScrubber(QWidget *parent) : QWidget(parent) {
  setMouseTracking(true);
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::NoFocus);
  setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  setFixedHeight(26);

  liveSeekTimer_.setSingleShot(true);
  liveSeekTimer_.setInterval(80);
  connect(&liveSeekTimer_, &QTimer::timeout, this, [this]() {
    if (scrubbing_ && pendingLiveSeek_) {
      pendingLiveSeek_ = false;
      emit seekRequested(scrubPosMs_);
    }
  });
}

void VideoScrubber::setDurationMs(qint64 durationMs) {
  durationMs_ = std::max<qint64>(0, durationMs);
  if (positionMs_ > durationMs_) positionMs_ = durationMs_;
  update();
}

void VideoScrubber::setPositionMs(qint64 positionMs) {
  positionMs_ = std::clamp<qint64>(positionMs, 0, std::max<qint64>(0, durationMs_));
  if (!scrubbing_) update();
}

void VideoScrubber::setBufferedSegments(const QVector<std::pair<double, double>> &segments, double fallbackFraction) {
  bufferedSegments_ = segments;
  fallbackBuffer_ = std::clamp(fallbackFraction, 0.0, 1.0);
  update();
}

QRectF VideoScrubber::trackRect() const {
  const qreal padX = 7.0;
  const qreal trackH = (hovered_ || scrubbing_) ? 6.0 : 4.0;
  return QRectF(padX, (height() - trackH) * 0.5, std::max<qreal>(12.0, width() - 2.0 * padX), trackH);
}

qint64 VideoScrubber::msFromX(qreal x) const {
  if (durationMs_ <= 0) return 0;
  const QRectF tr = trackRect();
  const qreal frac = std::clamp((x - tr.left()) / std::max<qreal>(1.0, tr.width()), 0.0, 1.0);
  return qint64(std::llround(frac * double(durationMs_)));
}

void VideoScrubber::emitHoverPreview(const QPointF &pos) {
  if (durationMs_ <= 0) {
    emit hoverPreviewChanged(false, 0, {});
    return;
  }
  const QRectF tr = trackRect();
  hoverFrac_ = std::clamp((pos.x() - tr.left()) / std::max<qreal>(1.0, tr.width()), 0.0, 1.0);
  const qint64 previewMs = qint64(std::llround(hoverFrac_ * double(durationMs_)));
  const qreal clampedX = tr.left() + hoverFrac_ * tr.width();
  emit hoverPreviewChanged(true, previewMs, mapToGlobal(QPoint(int(std::round(clampedX)), 0)));
}

void VideoScrubber::enterEvent(QEnterEvent *ev) {
  hovered_ = true;
  emitHoverPreview(ev->position());
  update();
}

void VideoScrubber::leaveEvent(QEvent *) {
  hovered_ = false;
  if (!scrubbing_) emit hoverPreviewChanged(false, 0, {});
  update();
}

void VideoScrubber::mousePressEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton || durationMs_ <= 0) return;
  scrubbing_ = true;
  scrubPosMs_ = msFromX(ev->position().x());
  pendingLiveSeek_ = false;
  liveSeekTimer_.stop();
  emit scrubStateChanged(true);
  emit seekRequested(scrubPosMs_);
  emitHoverPreview(ev->position());
  update();
  ev->accept();
}

void VideoScrubber::mouseMoveEvent(QMouseEvent *ev) {
  if (scrubbing_) {
    scrubPosMs_ = msFromX(ev->position().x());
    pendingLiveSeek_ = true;
    if (!liveSeekTimer_.isActive()) liveSeekTimer_.start();
    emitHoverPreview(ev->position());
    update();
    ev->accept();
    return;
  }
  emitHoverPreview(ev->position());
  update();
}

void VideoScrubber::mouseReleaseEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton || !scrubbing_) return;
  scrubPosMs_ = msFromX(ev->position().x());
  positionMs_ = scrubPosMs_;
  scrubbing_ = false;
  pendingLiveSeek_ = false;
  liveSeekTimer_.stop();
  emit seekRequested(scrubPosMs_);
  emit scrubStateChanged(false);
  if (!rect().contains(ev->position().toPoint())) {
    hovered_ = false;
    emit hoverPreviewChanged(false, 0, {});
  } else {
    emitHoverPreview(ev->position());
  }
  update();
  ev->accept();
}

void VideoScrubber::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  const QRectF tr = trackRect();
  const qreal r = tr.height() * 0.5;

  // Base track
  const QColor trackBg = pal.light ? QColor(55, 44, 57, 36) : QColor(255, 255, 255, 34);
  p.setPen(Qt::NoPen);
  p.setBrush(trackBg);
  p.drawRoundedRect(tr, r, r);

  // Buffered ranges (exact proxy byte ranges if available, else player bufferProgress)
  const QColor bufColor = pal.light ? QColor(55, 44, 57, 70) : QColor(255, 255, 255, 76);
  p.setBrush(bufColor);
  if (!bufferedSegments_.isEmpty()) {
    QPainterPath clip;
    clip.addRoundedRect(tr, r, r);
    p.save();
    p.setClipPath(clip);
    for (const auto &seg : bufferedSegments_) {
      const qreal x0 = tr.left() + std::clamp(seg.first, 0.0, 1.0) * tr.width();
      const qreal x1 = tr.left() + std::clamp(seg.second, 0.0, 1.0) * tr.width();
      if (x1 > x0 + 0.5) {
        p.drawRect(QRectF(x0, tr.top(), x1 - x0, tr.height()));
      }
    }
    p.restore();
  } else if (fallbackBuffer_ > 0.005) {
    const qreal w = tr.width() * fallbackBuffer_;
    p.drawRoundedRect(QRectF(tr.left(), tr.top(), w, tr.height()), r, r);
  }

  // Hover indicator line
  if (hovered_ && !scrubbing_ && durationMs_ > 0) {
    const qreal hx = tr.left() + hoverFrac_ * tr.width();
    p.setBrush(pal.light ? QColor(55, 44, 57, 45) : QColor(255, 255, 255, 52));
    p.drawRoundedRect(QRectF(tr.left(), tr.top(), std::max<qreal>(0.0, hx - tr.left()), tr.height()), r, r);
  }

  // Played fill + thumb
  const qint64 activePos = scrubbing_ ? scrubPosMs_ : positionMs_;
  const qreal frac = durationMs_ > 0 ? std::clamp(double(activePos) / double(durationMs_), 0.0, 1.0) : 0.0;
  const qreal fillW = tr.width() * frac;
  if (fillW > 0.5) {
    p.setBrush(pal.accent);
    p.drawRoundedRect(QRectF(tr.left(), tr.top(), fillW, tr.height()), r, r);
  }

  if (durationMs_ > 0) {
    const qreal thumbR = scrubbing_ ? 6.0 : (hovered_ ? 5.2 : 3.8);
    const QPointF center(tr.left() + fillW, tr.center().y());
    p.setBrush(pal.light ? QColor(255, 255, 255) : QColor(246, 244, 255));
    p.setPen(QPen(pal.accent, 1.4));
    p.drawEllipse(center, thumbR, thumbR);
  }
}

// --- VolumeSlider ---

VolumeSlider::VolumeSlider(QWidget *parent) : QWidget(parent) {
  setMouseTracking(true);
  setCursor(Qt::PointingHandCursor);
  setFocusPolicy(Qt::NoFocus);
  setFixedSize(68, 24);
}

void VolumeSlider::setVolume(float volume) {
  const float clamped = std::clamp(volume, 0.0f, 1.0f);
  if (std::abs(clamped - volume_) > 0.002f) {
    volume_ = clamped;
    update();
  }
}

void VolumeSlider::setMuted(bool muted) {
  if (muted_ != muted) {
    muted_ = muted;
    update();
  }
}

float VolumeSlider::volumeFromX(qreal x) const {
  const qreal pad = 6.0;
  const qreal w = std::max<qreal>(1.0, width() - 2.0 * pad);
  return float(std::clamp((x - pad) / w, 0.0, 1.0));
}

void VolumeSlider::mousePressEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton) return;
  dragging_ = true;
  volume_ = volumeFromX(ev->position().x());
  muted_ = (volume_ <= 0.001f);
  emit volumeChanged(volume_);
  update();
  ev->accept();
}

void VolumeSlider::mouseMoveEvent(QMouseEvent *ev) {
  if (!dragging_) return;
  volume_ = volumeFromX(ev->position().x());
  muted_ = (volume_ <= 0.001f);
  emit volumeChanged(volume_);
  update();
  ev->accept();
}

void VolumeSlider::mouseReleaseEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton || !dragging_) return;
  dragging_ = false;
  update();
  ev->accept();
}

void VolumeSlider::wheelEvent(QWheelEvent *ev) {
  const int dy = ev->angleDelta().y();
  if (dy == 0) return;
  const float step = dy > 0 ? 0.08f : -0.08f;
  volume_ = std::clamp((muted_ ? 0.0f : volume_) + step, 0.0f, 1.0f);
  muted_ = (volume_ <= 0.001f);
  emit volumeChanged(volume_);
  update();
  ev->accept();
}

void VolumeSlider::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  const auto &pal = Theme::palette();
  const qreal pad = 6.0;
  const qreal h = (hovered_ || dragging_) ? 4.5 : 3.5;
  const QRectF tr(pad, (height() - h) * 0.5, width() - 2.0 * pad, h);
  const qreal r = h * 0.5;

  p.setPen(Qt::NoPen);
  p.setBrush(pal.light ? QColor(55, 44, 57, 36) : QColor(255, 255, 255, 36));
  p.drawRoundedRect(tr, r, r);

  const float shown = muted_ ? 0.0f : volume_;
  const qreal fillW = tr.width() * shown;
  if (fillW > 0.5) {
    p.setBrush(pal.accent);
    p.drawRoundedRect(QRectF(tr.left(), tr.top(), fillW, tr.height()), r, r);
  }

  const qreal thumbR = (hovered_ || dragging_) ? 4.5 : 3.5;
  p.setBrush(pal.light ? QColor(255, 255, 255) : QColor(246, 244, 255));
  p.setPen(QPen(pal.accent, 1.2));
  p.drawEllipse(QPointF(tr.left() + fillW, tr.center().y()), thumbR, thumbR);
}

// --- VideoControlBar ---

VideoControlBar::VideoControlBar(QWidget *parent) : GlassPill(22.0, parent) {
  setFixedHeight(44);
  setMouseTracking(true);

  auto *row = new QHBoxLayout(this);
  row->setContentsMargins(8, 4, 10, 4);
  row->setSpacing(6);

  playBtn_ = new IconButton(QStringLiteral("play"), 32, 16, this);
  playBtn_->setToolTip(QStringLiteral("Play (Space)"));
  connect(playBtn_, &QAbstractButton::clicked, this, &VideoControlBar::playPauseClicked);

  timeLabel_ = new QLabel(QStringLiteral("0:00 / —"), this);
  QFont tf = Theme::font(11, QFont::Medium);
  tf.setStyleHint(QFont::Monospace);
  timeLabel_->setFont(tf);
  timeLabel_->setAlignment(Qt::AlignCenter);
  timeLabel_->setMinimumWidth(82);

  scrubber_ = new VideoScrubber(this);
  connect(scrubber_, &VideoScrubber::seekRequested, this, &VideoControlBar::seekRequested);
  connect(scrubber_, &VideoScrubber::scrubStateChanged, this, &VideoControlBar::scrubStateChanged);
  connect(scrubber_, &VideoScrubber::hoverPreviewChanged, this, &VideoControlBar::hoverPreviewChanged);

  muteBtn_ = new IconButton(QString(), 30, 16, this);
  muteBtn_->setToolTip(QStringLiteral("Mute (M)"));
  connect(muteBtn_, &QAbstractButton::clicked, this, &VideoControlBar::muteToggled);

  volumeSlider_ = new VolumeSlider(this);
  volumeSlider_->setToolTip(QStringLiteral("Volume (scroll to adjust)"));
  connect(volumeSlider_, &VolumeSlider::volumeChanged, this, [this](float v) {
    volume_ = v;
    muted_ = (v <= 0.001f);
    updateVolumeGlyph();
    emit volumeChanged(v);
  });

  loopBtn_ = new IconButton(QString(), 30, 15, this);
  loopBtn_->setActiveHighlight(true);
  loopBtn_->setToolTip(QStringLiteral("Loop: On"));
  connect(loopBtn_, &QAbstractButton::clicked, this, &VideoControlBar::loopToggled);

  speedBtn_ = new QPushButton(QStringLiteral("1×"), this);
  speedBtn_->setFlat(true);
  speedBtn_->setCursor(Qt::PointingHandCursor);
  speedBtn_->setFocusPolicy(Qt::TabFocus);
  speedBtn_->setFixedSize(42, 26);
  speedBtn_->setFont(Theme::font(11, QFont::DemiBold));
  speedBtn_->setToolTip(QStringLiteral("Playback speed (click to cycle, right-click to reset)"));
  speedBtn_->installEventFilter(this);
  connect(speedBtn_, &QPushButton::clicked, this, [this]() { cycleSpeed(false); });

  row->addWidget(playBtn_);
  row->addWidget(timeLabel_);
  row->addWidget(scrubber_, 1);
  row->addWidget(muteBtn_);
  row->addWidget(volumeSlider_);
  row->addWidget(loopBtn_);
  row->addWidget(speedBtn_);

  updateVolumeGlyph();
  updateLoopGlyph();
  refreshTheme();
}

QString VideoControlBar::formatTimestamp(qint64 ms) {
  if (ms < 0) return QStringLiteral("—");
  const qint64 totalSec = ms / 1000;
  const qint64 hours = totalSec / 3600;
  const qint64 mins = (totalSec % 3600) / 60;
  const qint64 secs = totalSec % 60;
  if (hours > 0) {
    return QStringLiteral("%1:%2:%3")
        .arg(hours)
        .arg(mins, 2, 10, QLatin1Char('0'))
        .arg(secs, 2, 10, QLatin1Char('0'));
  }
  return QStringLiteral("%1:%2").arg(mins).arg(secs, 2, 10, QLatin1Char('0'));
}

void VideoControlBar::setPlaying(bool playing) {
  playing_ = playing;
  playBtn_->setIconName(playing ? QStringLiteral("pause") : QStringLiteral("play"));
  playBtn_->setToolTip(playing ? QStringLiteral("Pause (Space)") : QStringLiteral("Play (Space)"));
}

void VideoControlBar::setBuffering(bool buffering) {
  buffering_ = buffering;
  updateTimeLabel(scrubber_->positionMs(), durationMs_);
}

void VideoControlBar::setPositionAndDuration(qint64 posMs, qint64 durMs) {
  durationMs_ = std::max<qint64>(0, durMs);
  scrubber_->setDurationMs(durationMs_);
  scrubber_->setPositionMs(posMs);
  updateTimeLabel(scrubber_->positionMs(), durationMs_);
}

void VideoControlBar::setBufferedSegments(const QVector<std::pair<double, double>> &segments, double fallbackFraction) {
  scrubber_->setBufferedSegments(segments, fallbackFraction);
}

void VideoControlBar::setVolume(float volume) {
  volume_ = std::clamp(volume, 0.0f, 1.0f);
  volumeSlider_->setVolume(volume_);
  updateVolumeGlyph();
}

void VideoControlBar::setMuted(bool muted) {
  muted_ = muted;
  volumeSlider_->setMuted(muted);
  muteBtn_->setToolTip(muted ? QStringLiteral("Unmute (M)") : QStringLiteral("Mute (M)"));
  updateVolumeGlyph();
}

void VideoControlBar::setLooping(bool looping) {
  looping_ = looping;
  loopBtn_->setActiveHighlight(looping);
  loopBtn_->setToolTip(looping ? QStringLiteral("Loop: On") : QStringLiteral("Loop: Off"));
  updateLoopGlyph();
}

void VideoControlBar::setPlaybackRate(qreal rate) {
  rate_ = std::clamp<qreal>(rate, 0.25, 4.0);
  speedBtn_->setText(formatSpeedText(rate_));
}

void VideoControlBar::setCompactMode(bool compact) {
  volumeSlider_->setVisible(!compact);
}

void VideoControlBar::refreshTheme() {
  const auto &pal = Theme::palette();
  timeLabel_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(pal.text.name()));
  speedBtn_->setStyleSheet(
      QStringLiteral("QPushButton { color: %1; background: %2; border: 1px solid %3; border-radius: 13px; padding: 0 4px; }"
                     "QPushButton:hover { background: %4; }")
          .arg(pal.text.name(), pal.hoverFill.name(QColor::HexArgb), pal.glassBorder.name(QColor::HexArgb),
               pal.activeFill.name(QColor::HexArgb)));
  updateVolumeGlyph();
  updateLoopGlyph();
  update();
}

void VideoControlBar::updateTimeLabel(qint64 posMs, qint64 durMs) {
  const QString cur = formatTimestamp(std::max<qint64>(0, posMs));
  const QString tot = durMs > 0 ? formatTimestamp(durMs) : QStringLiteral("—");
  timeLabel_->setText(QStringLiteral("%1 / %2").arg(cur, tot));
}

void VideoControlBar::updateVolumeGlyph() {
  const bool muted = muted_;
  const float vol = volume_;
  muteBtn_->setGlyphPainter([muted, vol](QPainter &p, const QRectF &r) {
    paintSpeakerGlyph(p, r, muted, vol, Theme::palette().iconTint);
  });
}

void VideoControlBar::updateLoopGlyph() {
  loopBtn_->setGlyphPainter([](QPainter &p, const QRectF &r) {
    paintLoopGlyph(p, r, Theme::palette().iconTint);
  });
}

void VideoControlBar::cycleSpeed(bool reset) {
  qreal next = 1.0;
  if (!reset) {
    const int n = int(std::size(kSpeedSteps));
    int curIdx = 2;  // 1.0x
    for (int i = 0; i < n; ++i) {
      if (std::abs(rate_ - kSpeedSteps[i]) < 0.05) {
        curIdx = i;
        break;
      }
    }
    next = kSpeedSteps[(curIdx + 1) % n];
  }
  setPlaybackRate(next);
  emit playbackRateChanged(next);
}

bool VideoControlBar::eventFilter(QObject *obj, QEvent *ev) {
  if (obj == speedBtn_ && ev->type() == QEvent::MouseButtonPress) {
    auto *me = static_cast<QMouseEvent *>(ev);
    if (me->button() == Qt::RightButton) {
      cycleSpeed(true);
      me->accept();
      return true;
    }
  }
  return GlassPill::eventFilter(obj, ev);
}

}  // namespace libfurry
