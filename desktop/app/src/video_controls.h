#pragma once

#include "widgets.h"
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVector>
#include <QWidget>
#include <utility>

namespace libfurry {

// Timeline scrub bar with buffered segments, played accent fill, hover preview, and smooth drag seeking.
class VideoScrubber : public QWidget {
  Q_OBJECT
public:
  explicit VideoScrubber(QWidget *parent = nullptr);

  void setDurationMs(qint64 durationMs);
  void setPositionMs(qint64 positionMs);
  void setBufferedSegments(const QVector<std::pair<double, double>> &segments, double fallbackFraction);
  bool isScrubbing() const { return scrubbing_; }
  qint64 durationMs() const { return durationMs_; }
  qint64 positionMs() const { return scrubbing_ ? scrubPosMs_ : positionMs_; }

  QSize sizeHint() const override { return {260, 26}; }
  QSize minimumSizeHint() const override { return {90, 26}; }

signals:
  void seekRequested(qint64 positionMs);
  void scrubStateChanged(bool scrubbing);
  void hoverPreviewChanged(bool active, qint64 positionMs, QPoint globalPos);

protected:
  void paintEvent(QPaintEvent *) override;
  void enterEvent(QEnterEvent *ev) override;
  void leaveEvent(QEvent *ev) override;
  void mousePressEvent(QMouseEvent *ev) override;
  void mouseMoveEvent(QMouseEvent *ev) override;
  void mouseReleaseEvent(QMouseEvent *ev) override;

private:
  qint64 msFromX(qreal x) const;
  QRectF trackRect() const;
  void emitHoverPreview(const QPointF &pos);

  qint64 durationMs_ = 0;
  qint64 positionMs_ = 0;
  qint64 scrubPosMs_ = 0;
  bool hovered_ = false;
  bool scrubbing_ = false;
  qreal hoverFrac_ = 0.0;
  QVector<std::pair<double, double>> bufferedSegments_;
  double fallbackBuffer_ = 0.0;
  QTimer liveSeekTimer_;
  bool pendingLiveSeek_ = false;
};

// Compact horizontal volume bar with click, drag, and mouse-wheel control.
class VolumeSlider : public QWidget {
  Q_OBJECT
public:
  explicit VolumeSlider(QWidget *parent = nullptr);

  void setVolume(float volume);  // 0.0 .. 1.0
  void setMuted(bool muted);
  float volume() const { return volume_; }

  QSize sizeHint() const override { return {68, 24}; }

signals:
  void volumeChanged(float volume);

protected:
  void paintEvent(QPaintEvent *) override;
  void enterEvent(QEnterEvent *) override { hovered_ = true; update(); }
  void leaveEvent(QEvent *) override { hovered_ = false; update(); }
  void mousePressEvent(QMouseEvent *ev) override;
  void mouseMoveEvent(QMouseEvent *ev) override;
  void mouseReleaseEvent(QMouseEvent *ev) override;
  void wheelEvent(QWheelEvent *ev) override;

private:
  float volumeFromX(qreal x) const;
  float volume_ = 1.0f;
  bool muted_ = false;
  bool hovered_ = false;
  bool dragging_ = false;
};

// Floating frosted-glass video player bar matching libfurry's GlassPill chrome.
class VideoControlBar : public GlassPill {
  Q_OBJECT
public:
  explicit VideoControlBar(QWidget *parent = nullptr);

  void setPlaying(bool playing);
  void setBuffering(bool buffering);
  void setPositionAndDuration(qint64 posMs, qint64 durMs);
  void setBufferedSegments(const QVector<std::pair<double, double>> &segments, double fallbackFraction);
  void setVolume(float volume);
  void setMuted(bool muted);
  void setLooping(bool looping);
  void setPlaybackRate(qreal rate);
  void setCompactMode(bool compact);
  void refreshTheme();

  bool isScrubbing() const { return scrubber_ && scrubber_->isScrubbing(); }
  bool isPointerInside() const { return underMouse() || isScrubbing(); }

  static QString formatTimestamp(qint64 ms);

signals:
  void playPauseClicked();
  void seekRequested(qint64 positionMs);
  void scrubStateChanged(bool scrubbing);
  void hoverPreviewChanged(bool active, qint64 positionMs, QPoint globalPos);
  void muteToggled();
  void volumeChanged(float volume);
  void loopToggled();
  void playbackRateChanged(qreal rate);

protected:
  bool eventFilter(QObject *obj, QEvent *ev) override;

private:
  void cycleSpeed(bool reset);
  void updateTimeLabel(qint64 posMs, qint64 durMs);
  void updateVolumeGlyph();
  void updateLoopGlyph();

  IconButton *playBtn_ = nullptr;
  QLabel *timeLabel_ = nullptr;
  VideoScrubber *scrubber_ = nullptr;
  IconButton *muteBtn_ = nullptr;
  VolumeSlider *volumeSlider_ = nullptr;
  IconButton *loopBtn_ = nullptr;
  QPushButton *speedBtn_ = nullptr;

  bool playing_ = false;
  bool buffering_ = false;
  bool muted_ = false;
  float volume_ = 1.0f;
  bool looping_ = true;
  qreal rate_ = 1.0;
  qint64 durationMs_ = 0;
};

}  // namespace libfurry
