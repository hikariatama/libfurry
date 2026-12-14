#pragma once

#include "blacklist.h"
#include "network.h"
#include "types.h"
#include "video_stream_proxy.h"
#include <QBuffer>
#include <QImage>
#include <QLabel>
#include <QMovie>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QThreadPool>
#include <QTimer>
#include <QWidget>
#include <atomic>
#include <memory>
#include <optional>

#ifdef LIBFURRY_HAS_MULTIMEDIA
#include <QVideoFrame>
class QAudioOutput;
class QMediaPlayer;
class QVideoSink;
#endif

namespace libfurry {

class GlassPill;
class IconButton;
class PillButton;
class VideoControlBar;

// Full-screen media viewer overlay with:
// - Preserved top 40px window drag strip (fixes UX bug #16)
// - Vertically centered, boundary-aware Prev/Next arrows (fixes UX bug #17)
// - Clamped zoom & pan + proper cursor + double-click zoom (fixes UX bug #18)
// - GIF/APNG play/pause toggle + loading state (fixes UX bug #19)
// - Native video playback with Space toggling play/pause instead of closing (fixes bug #3)
// - Slide-in Tags+Pools & Details side panel with copyable sources & blacklist toggles
class ViewerOverlay : public QWidget {
  Q_OBJECT
public:
  explicit ViewerOverlay(QWidget *parent);
  ~ViewerOverlay() override;

  void setNetworkPolicy(const NetworkPolicy &policy) {
    policy_ = policy;
#ifdef LIBFURRY_HAS_MULTIMEDIA
    if (videoProxy_) videoProxy_->setNetworkPolicy(policy);
#endif
  }
  void openPost(const Post &post, const QImage &previewThumb, bool canPrev, bool canNext, bool signedIn, bool accountStale);
  void updatePostState(const Post &post, bool canPrev, bool canNext, bool signedIn, bool accountStale);
  void setDetail(qint64 postId, const std::optional<PostDetail> &detail, const QString &error, const QVector<BlacklistRule> &rules);
  void setBlacklistRules(const QVector<BlacklistRule> &rules, bool paused = false);
  void closeViewer();

  bool isOpen() const { return open_; }
  qint64 currentPostId() const { return open_ ? post_.id : 0; }
  double currentZoom() const { return zoom_; }
  bool hasMediaError() const { return mediaError_; }
  int bypassedBlacklistRuleCount() const { return bypassedRules_.size(); }
  bool isVideoBarVisible() const;
  bool isVideoPlaying() const;
  bool isVideoMuted() const;
  bool isVideoLooping() const;
  double videoPlaybackRate() const;
  double videoBufferedFraction() const;
  QString sideModeName() const;
  int nextButtonX() const;
  void toggleTagsPanel();
  void toggleDetailsPanel();
  void refreshTheme();

signals:
  void closed();
  void moveRequested(int delta);
  void searchRequested(const QString &query);
  void upvoteRequested(qint64 postId);
  void favoriteRequested(qint64 postId, bool active);
  void downloadRequested(qint64 postId, bool combined);
  void copyLinkRequested(qint64 postId);
  void openBrowserRequested(qint64 postId);
  void copyTextRequested(const QString &text);
  void blacklistToggleRequested(const QString &tag);
  void detailRetryRequested(qint64 postId);
  void accountRefreshRequested();
  void signInRequested();

protected:
  void paintEvent(QPaintEvent *) override;
  void resizeEvent(QResizeEvent *) override;
  void keyPressEvent(QKeyEvent *ev) override;
  void wheelEvent(QWheelEvent *ev) override;
  void mousePressEvent(QMouseEvent *ev) override;
  void mouseMoveEvent(QMouseEvent *ev) override;
  void mouseReleaseEvent(QMouseEvent *ev) override;
  void mouseDoubleClickEvent(QMouseEvent *ev) override;
  bool focusNextPrevChild(bool next) override;
  bool eventFilter(QObject *obj, QEvent *ev) override;

private:
  enum class SideMode { None, Tags, Details };

  void layoutControls();
  void startMediaLoad();
  void fetchImageUrl(const QUrl &url, bool isOriginal, int hopCount = 0);
  void loadAnimation();
  void fetchAnimationUrl(const QUrl &url, int hopCount = 0);
  void toggleAnimationPlay();
  void startVideoPlayback();
#ifdef LIBFURRY_HAS_MULTIMEDIA
  bool ensureVideoPlayer();
  void seekVideoTo(qint64 positionMs);
  void seekVideoBy(qint64 deltaMs);
  void setVideoMuted(bool muted);
  void setVideoVolume(float volume);
  void setVideoLooping(bool looping);
  void setVideoPlaybackRate(qreal rate);
  void revealVideoControls();
  void updateVideoControlsVisibility();
  void syncVideoBarBuffered();
#endif
  void stopMedia();
  void rebuildSidePanel();
  void setZoom(double newScale, const QPointF &focalInWidget);
  void clampPan();
  QImage currentDisplayImage() const;
  QRectF mediaStageRect() const;
  QRectF fitImageRect(const QSizeF &imgSize) const;
  void updateTopbarState();

  NetworkPolicy policy_;
  QNetworkAccessManager nam_;
  bool open_ = false;
  Post post_;
  std::optional<PostDetail> detail_;
  QString detailError_;
  QVector<BlacklistRule> blacklistRules_;
  bool blacklistPaused_ = false;
  CompiledBlacklist bypassedBlacklist_;
  QStringList bypassedRules_;
  bool canPrev_ = false;
  bool canNext_ = false;
  bool signedIn_ = false;
  bool accountStale_ = false;

  QImage previewImg_;
  QImage sampleImg_;
  QImage originalImg_;
  bool mediaError_ = false;
  PillButton *mediaRetryBtn_ = nullptr;
  // Originals are decoded off the GUI thread; the pool is drained before the viewer goes away.
  QThreadPool decoder_;
  QTimer clickCloseTimer_;
  void decodeImageAsync(QByteArray bytes, bool isOriginal, quint64 epoch);
  void setMediaError(bool error);
  void checkMediaErrorIfIdle();
  std::shared_ptr<std::atomic<quint64>> loadEpoch_ = std::make_shared<std::atomic<quint64>>(0);
  int pendingDecodes_ = 0;
  bool originalDecoding_ = false;
  QString attemptedOrigUrl_;
  QPointer<QNetworkReply> sampleReply_;
  QPointer<QNetworkReply> originalReply_;

  // Animation (GIF/APNG) — animBuffer_ owns its QByteArray internally
  QBuffer *animBuffer_ = nullptr;
  QMovie *movie_ = nullptr;
  bool animPlaying_ = false;
  bool animLoading_ = false;
  bool animStaticFallback_ = false;

  // Video (streamed via loopback VideoStreamProxy enforcing NetworkPolicy & rendered via QVideoSink)
#ifdef LIBFURRY_HAS_MULTIMEDIA
  VideoStreamProxy *videoProxy_ = nullptr;
  QMediaPlayer *player_ = nullptr;
  QAudioOutput *audio_ = nullptr;
  QVideoSink *videoSink_ = nullptr;
  QVideoFrame videoFrame_;
  QUrl activeVideoUrl_;
  quint64 videoSessionGen_ = 0;
  bool videoActive_ = false;
  bool videoLoading_ = false;
  bool videoBuffering_ = false;
  bool videoPlaying_ = false;
  bool videoMuted_ = false;
  float videoVolume_ = 1.0f;
  bool videoLoop_ = true;
  qreal videoSpeed_ = 1.0;
  bool videoControlsVisible_ = true;
  QTimer videoControlsIdleTimer_;
  VideoControlBar *videoBar_ = nullptr;
  bool scrubPreviewActive_ = false;
  qint64 scrubPreviewMs_ = 0;
  QPoint scrubPreviewPos_;
#endif
  qint64 lastSidePostId_ = 0;
  SideMode lastSideMode_ = SideMode::None;
  quint64 sideRebuildGen_ = 0;

  // Zoom & Pan
  double zoom_ = 1.0;
  QPointF pan_;
  bool dragging_ = false;
  bool dragMoved_ = false;
  bool pressedOnSelf_ = false;
  QPointF pressPos_;
  QPointF lastDragPos_;

  // Chrome widgets
  GlassPill *topBar_ = nullptr;
  IconButton *closeBtn_ = nullptr;
  QLabel *idLabel_ = nullptr;
  QPushButton *blacklistWarnBtn_ = nullptr;
  IconButton *zoomOutBtn_ = nullptr;
  QWidget *barSep_ = nullptr;
  QLabel *zoomLabel_ = nullptr;
  IconButton *zoomInBtn_ = nullptr;
  IconButton *tagsBtn_ = nullptr;
  IconButton *detailsBtn_ = nullptr;
  IconButton *downloadBtn_ = nullptr;
  IconButton *acctRefreshBtn_ = nullptr;
  IconButton *upvoteBtn_ = nullptr;
  IconButton *favBtn_ = nullptr;
  IconButton *copyBtn_ = nullptr;
  IconButton *browserBtn_ = nullptr;
  PillButton *savePlusBtn_ = nullptr;

  IconButton *prevBtn_ = nullptr;
  IconButton *nextBtn_ = nullptr;
  IconButton *centerPlayBtn_ = nullptr;

  // Side panel (Tags / Details)
  SideMode sideMode_ = SideMode::None;
  GlassPill *sidePanel_ = nullptr;
  QLabel *sideTitle_ = nullptr;
  IconButton *sideCloseBtn_ = nullptr;
  QScrollArea *sideScroll_ = nullptr;
  QWidget *sideBody_ = nullptr;
};

}  // namespace libfurry
