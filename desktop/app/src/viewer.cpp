#include "viewer.h"
#include "platform.h"
#include "search_logic.h"
#include "theme.h"
#include "video_controls.h"
#include "widgets.h"

#include <QApplication>
#include <QBuffer>
#include <QDir>
#include <QImageReader>
#include <QDateTime>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#ifdef LIBFURRY_HAS_MULTIMEDIA
#include <QAudioOutput>
#include <QMediaPlayer>
#include <QVideoFrame>
#include <QVideoSink>
#endif

namespace libfurry {

// e621 caps uploads at 100 MB; the viewer never buffers more than that for one image, animation, or video.
static constexpr qint64 kMaxViewerMediaBytes = 100LL * 1024 * 1024;
static constexpr double kZoomEpsilon = 1.005;

static QString escapeMnemonic(QString s) {
  return s.replace(QLatin1Char('&'), QStringLiteral("&&"));
}

static QString plainTooltip(const QString &s) {
  return QStringLiteral("<span style='white-space:pre-wrap'>%1</span>").arg(s.toHtmlEscaped());
}

static QString formatFileSize(qint64 bytes) {
  if (bytes <= 0) return QStringLiteral("—");
  if (bytes >= 1024LL * 1024) return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
  if (bytes >= 1024) return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
  return QStringLiteral("%1 B").arg(bytes);
}

static QString formatDuration(double seconds) {
  if (seconds < 0.0) return {};
  if (seconds < 1.0) return QStringLiteral("%1 s").arg(seconds, 0, 'f', 1);
  return QStringLiteral("%1 s").arg(int(std::round(seconds)));
}

ViewerOverlay::ViewerOverlay(QWidget *parent) : QWidget(parent) {
  setFocusPolicy(Qt::StrongFocus);
  setMouseTracking(true);
  hide();

  // Floating glass topbar
  topBar_ = new GlassPill(23.0, this);
  topBar_->installEventFilter(this);
  auto *barLayout = new QHBoxLayout(topBar_);
  barLayout->setContentsMargins(10, 4, 10, 4);
  barLayout->setSpacing(2);

  closeBtn_ = new IconButton(QStringLiteral("close"), 37, 20, topBar_);
  closeBtn_->setToolTip(QStringLiteral("Close (Esc)"));
  connect(closeBtn_, &QAbstractButton::clicked, this, &ViewerOverlay::closeViewer);

  idLabel_ = new QLabel(topBar_);
  idLabel_->setFont(Theme::font(13));
  idLabel_->setMinimumWidth(80);

  blacklistWarnBtn_ = new QPushButton(topBar_);
  blacklistWarnBtn_->setFlat(true);
  blacklistWarnBtn_->setCursor(Qt::PointingHandCursor);
  blacklistWarnBtn_->setFocusPolicy(Qt::TabFocus);
  blacklistWarnBtn_->setFixedHeight(26);
  blacklistWarnBtn_->setFont(Theme::font(11, QFont::DemiBold));
  blacklistWarnBtn_->hide();
  connect(blacklistWarnBtn_, &QPushButton::clicked, this, &ViewerOverlay::toggleTagsPanel);

  zoomOutBtn_ = new IconButton(QStringLiteral("minus"), 35, 20, topBar_);
  zoomOutBtn_->setToolTip(QStringLiteral("Zoom out"));
  connect(zoomOutBtn_, &QAbstractButton::clicked, this, [this]() {
    setZoom(std::max(1.0, zoom_ - 0.25), mediaStageRect().center());
  });

  zoomLabel_ = new QLabel(QStringLiteral("100%"), topBar_);
  zoomLabel_->setFont(Theme::font(11));
  zoomLabel_->setAlignment(Qt::AlignCenter);
  zoomLabel_->setFixedWidth(38);

  zoomInBtn_ = new IconButton(QStringLiteral("plus"), 35, 20, topBar_);
  zoomInBtn_->setToolTip(QStringLiteral("Zoom in"));
  connect(zoomInBtn_, &QAbstractButton::clicked, this, [this]() {
    setZoom(std::min(6.0, zoom_ + 0.25), mediaStageRect().center());
  });

  tagsBtn_ = new IconButton(QStringLiteral("tag"), 35, 20, topBar_);
  tagsBtn_->setToolTip(QStringLiteral("Tags & Blacklist (B)"));
  connect(tagsBtn_, &QAbstractButton::clicked, this, &ViewerOverlay::toggleTagsPanel);

  detailsBtn_ = new IconButton(QStringLiteral("info"), 35, 20, topBar_);
  detailsBtn_->setToolTip(QStringLiteral("Details (I)"));
  connect(detailsBtn_, &QAbstractButton::clicked, this, &ViewerOverlay::toggleDetailsPanel);

  downloadBtn_ = new IconButton(QStringLiteral("download"), 35, 20, topBar_);
  downloadBtn_->setToolTip(QStringLiteral("Download (%1)").arg(Platform::shortcutLabel(QStringLiteral("D"))));
  connect(downloadBtn_, &QAbstractButton::clicked, this, [this]() { emit downloadRequested(post_.id, false); });

  acctRefreshBtn_ = new IconButton(QStringLiteral("refresh"), 35, 20, topBar_);
  acctRefreshBtn_->setToolTip(QStringLiteral("Refresh account state"));
  acctRefreshBtn_->setActiveHighlight(true);
  acctRefreshBtn_->hide();
  connect(acctRefreshBtn_, &QAbstractButton::clicked, this, &ViewerOverlay::accountRefreshRequested);

  upvoteBtn_ = new IconButton(QStringLiteral("upvote"), 35, 20, topBar_);
  upvoteBtn_->setToolTip(QStringLiteral("Upvote (%1)").arg(Platform::shortcutLabel(QStringLiteral("U"))));
  connect(upvoteBtn_, &QAbstractButton::clicked, this, [this]() { emit upvoteRequested(post_.id); });

  favBtn_ = new IconButton(QStringLiteral("favorite"), 35, 20, topBar_);
  favBtn_->setToolTip(QStringLiteral("Favorite (%1)").arg(Platform::shortcutLabel(QStringLiteral("F"))));
  connect(favBtn_, &QAbstractButton::clicked, this, [this]() { emit favoriteRequested(post_.id, !post_.isFavorited); });

  copyBtn_ = new IconButton(QStringLiteral("link"), 35, 20, topBar_);
  copyBtn_->setToolTip(QStringLiteral("Copy link (C)"));
  connect(copyBtn_, &QAbstractButton::clicked, this, [this]() { emit copyLinkRequested(post_.id); });

  browserBtn_ = new IconButton(QStringLiteral("browser"), 35, 20, topBar_);
  browserBtn_->setToolTip(QStringLiteral("Open in browser"));
  connect(browserBtn_, &QAbstractButton::clicked, this, [this]() { emit openBrowserRequested(post_.id); });

  savePlusBtn_ = new PillButton(QStringLiteral("Save +"), PillButton::Accent, topBar_);
  savePlusBtn_->setPillRadius(16.0);
  savePlusBtn_->setFixedHeight(32);
  savePlusBtn_->setFont(Theme::font(12));
  savePlusBtn_->setToolTip(QStringLiteral("Download, Upvote & Favorite (%1)").arg(Platform::shortcutLabel(QStringLiteral("S"))));
  connect(savePlusBtn_, &QAbstractButton::clicked, this, [this]() { emit downloadRequested(post_.id, true); });

  barLayout->addWidget(closeBtn_);
  barLayout->addSpacing(6);
  barLayout->addWidget(idLabel_);
  barLayout->addSpacing(4);
  barLayout->addWidget(blacklistWarnBtn_, 0, Qt::AlignVCenter);
  barLayout->addStretch(1);
  barLayout->addWidget(zoomOutBtn_);
  barLayout->addWidget(zoomLabel_);
  barLayout->addWidget(zoomInBtn_);
  // `.bar-separator`: 1x16 hairline with 5px margins between zoom and the post actions.
  barSep_ = new QWidget(topBar_);
  barSep_->setFixedSize(1, 16);
  barSep_->setAttribute(Qt::WA_StyledBackground, true);
  barLayout->addSpacing(5);
  barLayout->addWidget(barSep_, 0, Qt::AlignVCenter);
  barLayout->addSpacing(5);
  barLayout->addWidget(tagsBtn_);
  barLayout->addWidget(detailsBtn_);
  barLayout->addWidget(downloadBtn_);
  barLayout->addWidget(acctRefreshBtn_);
  barLayout->addWidget(upvoteBtn_);
  barLayout->addWidget(favBtn_);
  barLayout->addWidget(copyBtn_);
  barLayout->addWidget(browserBtn_);
  barLayout->addSpacing(6);
  barLayout->addWidget(savePlusBtn_);

  // Prev / Next floating circular arrows (vertically centered & boundary-disabled — fixes UX bug #17!)
  prevBtn_ = new IconButton(QStringLiteral("back"), 46, 20, this);
  prevBtn_->setGlassCircle(true);
  prevBtn_->setToolTip(QStringLiteral("Previous (←)"));
  connect(prevBtn_, &QAbstractButton::clicked, this, [this]() { emit moveRequested(-1); });

  nextBtn_ = new IconButton(QStringLiteral("next"), 46, 20, this);
  nextBtn_->setGlassCircle(true);
  nextBtn_->setToolTip(QStringLiteral("Next (→)"));
  connect(nextBtn_, &QAbstractButton::clicked, this, [this]() { emit moveRequested(1); });

  // Center play/pause button for GIF/APNG & Video
  decoder_.setMaxThreadCount(2);
  clickCloseTimer_.setSingleShot(true);
  clickCloseTimer_.setInterval(QApplication::doubleClickInterval());
  connect(&clickCloseTimer_, &QTimer::timeout, this, [this]() {
    if (open_ && zoom_ <= kZoomEpsilon) closeViewer();
  });

  mediaRetryBtn_ = new PillButton(QStringLiteral("Retry"), PillButton::Glass, this);
  mediaRetryBtn_->setIconName(QStringLiteral("refresh"), 15);
  mediaRetryBtn_->setPillRadius(17.0);
  mediaRetryBtn_->setToolTip(QStringLiteral("Load the image again"));
  mediaRetryBtn_->hide();
  connect(mediaRetryBtn_, &QAbstractButton::clicked, this, [this]() {
    setMediaError(false);
    stopMedia();
    startMediaLoad();
    setFocus();
  });

  centerPlayBtn_ = new IconButton(QStringLiteral("play"), 58, 24, this);
  centerPlayBtn_->setGlassCircle(true);
  centerPlayBtn_->hide();
  connect(centerPlayBtn_, &QAbstractButton::clicked, this, [this]() {
    if (post_.isVideo()) startVideoPlayback();
    else if (post_.isAnimation()) toggleAnimationPlay();
  });

#ifdef LIBFURRY_HAS_MULTIMEDIA
  videoBar_ = new VideoControlBar(this);
  videoBar_->installEventFilter(this);
  videoBar_->hide();
  connect(videoBar_, &VideoControlBar::playPauseClicked, this, &ViewerOverlay::startVideoPlayback);
  connect(videoBar_, &VideoControlBar::seekRequested, this, &ViewerOverlay::seekVideoTo);
  connect(videoBar_, &VideoControlBar::scrubStateChanged, this, [this](bool scrubbing) {
    if (scrubbing) {
      videoControlsIdleTimer_.stop();
      revealVideoControls();
    } else if (videoPlaying_) {
      videoControlsIdleTimer_.start();
    }
  });
  connect(videoBar_, &VideoControlBar::hoverPreviewChanged, this, [this](bool active, qint64 ms, QPoint globalPos) {
    scrubPreviewActive_ = active;
    scrubPreviewMs_ = ms;
    scrubPreviewPos_ = active ? mapFromGlobal(globalPos) : QPoint();
    update();
  });
  connect(videoBar_, &VideoControlBar::muteToggled, this, [this]() { setVideoMuted(!videoMuted_); });
  connect(videoBar_, &VideoControlBar::volumeChanged, this, &ViewerOverlay::setVideoVolume);
  connect(videoBar_, &VideoControlBar::loopToggled, this, [this]() { setVideoLooping(!videoLoop_); });
  connect(videoBar_, &VideoControlBar::playbackRateChanged, this, &ViewerOverlay::setVideoPlaybackRate);

  videoControlsIdleTimer_.setSingleShot(true);
  videoControlsIdleTimer_.setInterval(2500);
  connect(&videoControlsIdleTimer_, &QTimer::timeout, this, [this]() {
    if (!open_ || !post_.isVideo() || !videoPlaying_ || !videoBar_) return;
    if (videoBar_->isPointerInside() || videoBuffering_ || videoLoading_) return;
    videoControlsVisible_ = false;
    scrubPreviewActive_ = false;
    videoBar_->hide();
    update();
  });
#endif

  // Side panel (Tags / Details)
  sidePanel_ = new GlassPill(18.0, this);
  sidePanel_->installEventFilter(this);
  sidePanel_->hide();
  auto *sideV = new QVBoxLayout(sidePanel_);
  sideV->setContentsMargins(14, 12, 14, 12);
  sideV->setSpacing(10);

  auto *headRow = new QHBoxLayout();
  sideTitle_ = new QLabel(sidePanel_);
  sideTitle_->setFont(Theme::font(13, QFont::DemiBold));
  sideCloseBtn_ = new IconButton(QStringLiteral("close"), 28, 14, sidePanel_);
  sideCloseBtn_->setToolTip(QStringLiteral("Close panel"));
  connect(sideCloseBtn_, &QAbstractButton::clicked, this, [this]() {
    sideMode_ = SideMode::None;
    sidePanel_->hide();
    updateTopbarState();
    layoutControls();
    clampPan();
    update();
    setFocus();
  });
  headRow->addWidget(sideTitle_);
  headRow->addStretch(1);
  headRow->addWidget(sideCloseBtn_);
  sideV->addLayout(headRow);

  sideScroll_ = new QScrollArea(sidePanel_);
  sideScroll_->setFrameShape(QFrame::NoFrame);
  sideScroll_->setFocusPolicy(Qt::NoFocus);
  sideScroll_->installEventFilter(this);
  sideScroll_->setWidgetResizable(true);
  sideScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  sideScroll_->setStyleSheet(QStringLiteral("QScrollArea { background: transparent; } QScrollArea > QWidget > QWidget { background: transparent; }"));
  sideBody_ = new QWidget();
  sideScroll_->setWidget(sideBody_);
  sideV->addWidget(sideScroll_, 1);

  refreshTheme();
}

#ifdef LIBFURRY_HAS_MULTIMEDIA
bool ViewerOverlay::ensureVideoPlayer() {
  if (player_) return true;
  auto *p = new QMediaPlayer(this);
  if (!p->isAvailable()) {
    delete p;
    return false;
  }
  videoProxy_ = new VideoStreamProxy(&nam_, this);
  videoProxy_->setNetworkPolicy(policy_);
  videoSink_ = new QVideoSink(this);
  audio_ = new QAudioOutput(this);
  player_ = p;
  player_->setAudioOutput(audio_);
  player_->setVideoSink(videoSink_);
  player_->setLoops(videoLoop_ ? QMediaPlayer::Infinite : 1);
  audio_->setMuted(videoMuted_);
  audio_->setVolume(videoVolume_);

  connect(videoProxy_, &VideoStreamProxy::bufferedProgressChanged, this, [this](double) {
    syncVideoBarBuffered();
  });

  connect(videoSink_, &QVideoSink::videoFrameChanged, this, [this](const QVideoFrame &frame) {
    if (!open_ || !post_.isVideo() || !videoActive_ || !player_) return;
    if (player_->source() != activeVideoUrl_ || player_->playbackState() == QMediaPlayer::StoppedState) {
      return;
    }
    if (frame.isValid()) {
      videoFrame_ = frame;
      if (videoLoading_) {
        videoLoading_ = false;
        if (videoBar_) videoBar_->setBuffering(videoBuffering_);
      }
      update();
    }
  });

  connect(player_, &QMediaPlayer::positionChanged, this, [this](qint64 pos) {
    if (!open_ || !post_.isVideo() || !videoActive_ || !videoBar_) return;
    videoBar_->setPositionAndDuration(pos, player_->duration());
  });
  connect(player_, &QMediaPlayer::durationChanged, this, [this](qint64 dur) {
    if (!open_ || !post_.isVideo() || !videoActive_ || !videoBar_) return;
    videoBar_->setPositionAndDuration(player_->position(), dur);
  });
  connect(player_, &QMediaPlayer::bufferProgressChanged, this, [this](float) {
    syncVideoBarBuffered();
  });
  connect(player_, &QMediaPlayer::playbackStateChanged, this, [this](QMediaPlayer::PlaybackState st) {
    if (!open_ || !post_.isVideo() || !videoActive_) return;
    videoPlaying_ = (st == QMediaPlayer::PlayingState);
    if (videoBar_) videoBar_->setPlaying(videoPlaying_);
    if (videoPlaying_) {
      centerPlayBtn_->hide();
      if (videoBar_ && !videoBar_->isPointerInside()) videoControlsIdleTimer_.start();
    } else {
      videoControlsIdleTimer_.stop();
      revealVideoControls();
      if (!videoLoading_ && !mediaError_ && (!videoBar_ || !videoBar_->isScrubbing())) {
        centerPlayBtn_->setIconName(QStringLiteral("play"));
        centerPlayBtn_->setToolTip(QStringLiteral("Play video (Space)"));
        centerPlayBtn_->setEnabled(true);
        centerPlayBtn_->show();
        centerPlayBtn_->raise();
        layoutControls();
      }
    }
    update();
  });

  auto handleVideoFailure = [this]() {
    if (!open_ || !post_.isVideo() || !videoActive_ || !player_) return;
    if (!activeVideoUrl_.isEmpty() && player_->source() != activeVideoUrl_) return;
    ++videoSessionGen_;
    videoActive_ = false;
    activeVideoUrl_.clear();
    if (videoProxy_) videoProxy_->stopStream();
    player_->stop();
    player_->setSource(QUrl());
    videoFrame_ = {};
    videoPlaying_ = false;
    videoLoading_ = false;
    videoBuffering_ = false;
    videoControlsIdleTimer_.stop();
    scrubPreviewActive_ = false;
    if (videoBar_) {
      videoBar_->setPlaying(false);
      videoBar_->setBuffering(false);
      videoBar_->hide();
    }
    centerPlayBtn_->setEnabled(true);
    centerPlayBtn_->setIconName(QStringLiteral("play"));
    centerPlayBtn_->setToolTip(QStringLiteral("Play video (Space)"));
    centerPlayBtn_->show();
    centerPlayBtn_->raise();
    layoutControls();
    if (!sampleReply_ && pendingDecodes_ == 0 && sampleImg_.isNull() && previewImg_.isNull()) setMediaError(true);
    update();
  };

  connect(videoProxy_, &VideoStreamProxy::streamError, this, [this, handleVideoFailure](const QString &) {
    if (open_ && post_.isVideo() && videoActive_ && !videoFrame_.isValid()) handleVideoFailure();
  });
  connect(player_, &QMediaPlayer::errorOccurred, this, [handleVideoFailure](QMediaPlayer::Error err, const QString &) {
    if (err != QMediaPlayer::NoError) handleVideoFailure();
  });
  connect(player_, &QMediaPlayer::mediaStatusChanged, this, [this, handleVideoFailure](QMediaPlayer::MediaStatus st) {
    if (!open_ || !post_.isVideo() || !videoActive_) return;
    if (st == QMediaPlayer::InvalidMedia) {
      handleVideoFailure();
      return;
    }
    const bool buf = (st == QMediaPlayer::LoadingMedia || st == QMediaPlayer::BufferingMedia || st == QMediaPlayer::StalledMedia);
    videoBuffering_ = buf;
    if (st == QMediaPlayer::BufferedMedia || st == QMediaPlayer::LoadedMedia || st == QMediaPlayer::EndOfMedia) {
      videoLoading_ = false;
    }
    if (videoBar_) videoBar_->setBuffering(buf);
    if (st == QMediaPlayer::EndOfMedia && !videoLoop_) {
      videoPlaying_ = false;
      if (videoBar_) videoBar_->setPlaying(false);
      revealVideoControls();
    }
    update();
  });
  return true;
}
#endif

ViewerOverlay::~ViewerOverlay() {
  open_ = false;
#ifdef LIBFURRY_HAS_MULTIMEDIA
  videoControlsIdleTimer_.stop();
  if (player_) {
    disconnect(player_, nullptr, this, nullptr);
    player_->setVideoSink(nullptr);
    player_->setAudioOutput(nullptr);
  }
  if (videoSink_) disconnect(videoSink_, nullptr, this, nullptr);
  if (videoProxy_) {
    disconnect(videoProxy_, nullptr, this, nullptr);
    videoProxy_->stopStream();
  }
#endif
  stopMedia();
  decoder_.clear();
  decoder_.waitForDone();
}

void ViewerOverlay::refreshTheme() {
  const auto &pal = Theme::palette();
  idLabel_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(pal.muted.name()));
  zoomLabel_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(pal.muted.name()));
  barSep_->setStyleSheet(pal.light ? QStringLiteral("background: rgba(55,44,57,0.15);") : QStringLiteral("background: rgba(255,255,255,0.12);"));
  if (blacklistWarnBtn_) {
    blacklistWarnBtn_->setStyleSheet(
        QStringLiteral("QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 13px; padding: 0 9px; font-size: 11px; font-weight: 600; }"
                       "QPushButton:hover { border-color: %2; }")
            .arg(pal.blacklistBadgeBg.name(QColor::HexArgb), pal.blacklistBadgeFg.name(),
                 pal.blacklistWarnRing.name(QColor::HexArgb)));
  }
  sideTitle_->setStyleSheet(QStringLiteral("color: %1; background: transparent;").arg(pal.text.name()));
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (videoBar_) videoBar_->refreshTheme();
#endif
  if (sideMode_ != SideMode::None) rebuildSidePanel();
  update();
}

void ViewerOverlay::openPost(const Post &post, const QImage &previewThumb, bool canPrev, bool canNext,
                             bool signedIn, bool accountStale) {
  stopMedia();
  open_ = true;
  post_ = post;
  bypassedRules_ = bypassedBlacklist_.matchingRules(post_);
  detail_.reset();
  detailError_.clear();
  canPrev_ = canPrev;
  canNext_ = canNext;
  signedIn_ = signedIn;
  accountStale_ = accountStale;
  previewImg_ = previewThumb;
  sampleImg_ = {};
  originalImg_ = {};
  setMediaError(false);
  clickCloseTimer_.stop();
  zoom_ = 1.0;
  pan_ = {};
  dragging_ = false;
  dragMoved_ = false;
  pressedOnSelf_ = false;
  setCursor(Qt::ArrowCursor);

  updateTopbarState();
  show();
  raise();
  Theme::bumpBackdropGeneration();
  layoutControls();
  setFocus();
  startMediaLoad();
  if (sideMode_ != SideMode::None) rebuildSidePanel();
  update();
}

void ViewerOverlay::updatePostState(const Post &post, bool canPrev, bool canNext, bool signedIn, bool accountStale) {
  if (!open_ || post.id != post_.id) return;
  const bool signInChanged = (signedIn_ != signedIn);
  post_ = post;
  bypassedRules_ = bypassedBlacklist_.matchingRules(post_);
  canPrev_ = canPrev;
  canNext_ = canNext;
  signedIn_ = signedIn;
  accountStale_ = accountStale;
  updateTopbarState();
  if (signInChanged && sideMode_ != SideMode::None) rebuildSidePanel();
}

void ViewerOverlay::setDetail(qint64 postId, const std::optional<PostDetail> &detail, const QString &error,
                              const QVector<BlacklistRule> &rules) {
  if (!open_ || postId != post_.id) return;
  detail_ = detail;
  detailError_ = error;
  blacklistRules_ = rules;
  bypassedBlacklist_ = CompiledBlacklist::compileInactive(blacklistRules_, blacklistPaused_);
  bypassedRules_ = bypassedBlacklist_.matchingRules(post_);
  updateTopbarState();
  if (detail_ && !post_.isVideo() && !post_.isAnimation() && originalImg_.isNull() && !originalReply_ && !originalDecoding_) {
    const QString origUrl = !detail_->fileUrl.isEmpty() ? detail_->fileUrl : post_.fileUrl;
    if (!origUrl.isEmpty() && origUrl != attemptedOrigUrl_) {
      attemptedOrigUrl_ = origUrl;
      setMediaError(false);
      fetchImageUrl(QUrl(origUrl), true);
    } else {
      checkMediaErrorIfIdle();
    }
  } else if (detail_ && (post_.isVideo() || post_.isAnimation())) {
    const QString fileUrlStr = !detail_->fileUrl.isEmpty() ? detail_->fileUrl : post_.fileUrl;
    bool playable = false;
    if (post_.isAnimation()) {
      playable = !animStaticFallback_ && !fileUrlStr.isEmpty() && policy_.isAllowedMediaUrl(QUrl(fileUrlStr));
    }
#ifdef LIBFURRY_HAS_MULTIMEDIA
    if (post_.isVideo()) {
      playable = !fileUrlStr.isEmpty() && policy_.isAllowedMediaUrl(QUrl(fileUrlStr));
    }
#endif
    if (sampleImg_.isNull() && !sampleReply_ && !detail_->sampleUrl.isEmpty()) {
      setMediaError(false);
      fetchImageUrl(QUrl(detail_->sampleUrl), false);
    } else if (mediaError_ && playable) {
      setMediaError(false);
    }
#ifdef LIBFURRY_HAS_MULTIMEDIA
    if (post_.isVideo() && playable && !videoActive_) {
      startVideoPlayback();
    }
#endif
  } else if (!detail_ && !error.isEmpty()) {
    checkMediaErrorIfIdle();
  }
  if (sideMode_ != SideMode::None) rebuildSidePanel();
}

void ViewerOverlay::setBlacklistRules(const QVector<BlacklistRule> &rules, bool paused) {
  blacklistRules_ = rules;
  blacklistPaused_ = paused;
  bypassedBlacklist_ = CompiledBlacklist::compileInactive(blacklistRules_, blacklistPaused_);
  if (open_) {
    bypassedRules_ = bypassedBlacklist_.matchingRules(post_);
    updateTopbarState();
    if (sideMode_ == SideMode::Tags) rebuildSidePanel();
  } else {
    bypassedRules_.clear();
  }
}

void ViewerOverlay::closeViewer() {
  if (!open_) return;
  open_ = false;
  clickCloseTimer_.stop();
  dragging_ = false;
  dragMoved_ = false;
  pressedOnSelf_ = false;
  setCursor(Qt::ArrowCursor);
  stopMedia();
  // Release up to ~256 MiB of decoded full-res images when the viewer closes.
  previewImg_ = {};
  sampleImg_ = {};
  originalImg_ = {};
  detail_.reset();
  detailError_.clear();
  setMediaError(false);
  hide();
  Theme::bumpBackdropGeneration();
  emit closed();
}

QString ViewerOverlay::sideModeName() const {
  if (sideMode_ == SideMode::Tags) return QStringLiteral("tags");
  if (sideMode_ == SideMode::Details) return QStringLiteral("details");
  return {};
}

int ViewerOverlay::nextButtonX() const {
  return nextBtn_ ? nextBtn_->x() : -1;
}

bool ViewerOverlay::isVideoBarVisible() const {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  return videoBar_ && videoBar_->isVisible();
#else
  return false;
#endif
}

bool ViewerOverlay::isVideoPlaying() const {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  return videoPlaying_;
#else
  return false;
#endif
}

bool ViewerOverlay::isVideoMuted() const {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  return videoMuted_;
#else
  return false;
#endif
}

bool ViewerOverlay::isVideoLooping() const {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  return videoLoop_;
#else
  return false;
#endif
}

double ViewerOverlay::videoPlaybackRate() const {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  return double(videoSpeed_);
#else
  return 1.0;
#endif
}

double ViewerOverlay::videoBufferedFraction() const {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  return videoProxy_ ? videoProxy_->bufferedFraction() : 0.0;
#else
  return 0.0;
#endif
}

void ViewerOverlay::toggleTagsPanel() {
  if (!open_) return;
  clickCloseTimer_.stop();
  sideMode_ = (sideMode_ == SideMode::Tags) ? SideMode::None : SideMode::Tags;
  sidePanel_->setVisible(sideMode_ != SideMode::None);
  if (sideMode_ != SideMode::None) rebuildSidePanel();
  updateTopbarState();
  layoutControls();
  clampPan();
  update();
  if (sideMode_ == SideMode::None) setFocus();
}

void ViewerOverlay::toggleDetailsPanel() {
  if (!open_) return;
  clickCloseTimer_.stop();
  sideMode_ = (sideMode_ == SideMode::Details) ? SideMode::None : SideMode::Details;
  sidePanel_->setVisible(sideMode_ != SideMode::None);
  if (sideMode_ != SideMode::None) rebuildSidePanel();
  updateTopbarState();
  layoutControls();
  clampPan();
  update();
  if (sideMode_ == SideMode::None) setFocus();
}

void ViewerOverlay::updateTopbarState() {
  idLabel_->setText(QStringLiteral("#%1").arg(post_.id));
  idLabel_->setVisible(width() > 900);

  if (blacklistWarnBtn_) {
    const bool showWarn = !bypassedRules_.isEmpty();
    blacklistWarnBtn_->setVisible(showWarn);
    if (showWarn) {
      const QString prefix = blacklistPaused_
                                 ? QStringLiteral("Blacklist paused — matched: ")
                                 : QStringLiteral("Disabled blacklist — matched: ");
      const QString first = Theme::elided(blacklistWarnBtn_->font(), bypassedRules_.first(), 96);
      const int extra = bypassedRules_.size() - 1;
      blacklistWarnBtn_->setText(extra > 0 ? QStringLiteral("%1 +%2").arg(first).arg(extra) : first);
      blacklistWarnBtn_->setIcon(QIcon(Theme::icon(QStringLiteral("eyeOff"), 12, Theme::palette().blacklistBadgeFg, devicePixelRatioF())));
      blacklistWarnBtn_->setIconSize(QSize(12, 12));
      blacklistWarnBtn_->setToolTip(plainTooltip(prefix + bypassedRules_.join(QStringLiteral(", "))));
    }
  }

  // Zoom applies to images only: videos keep the 100% label with both buttons disabled.
  const bool zoomEnabled = !post_.isVideo();
  zoomOutBtn_->setEnabled(zoomEnabled && zoom_ > kZoomEpsilon);
  zoomInBtn_->setEnabled(zoomEnabled && zoom_ < 5.99);
  zoomLabel_->setText(QStringLiteral("%1%").arg(int(std::round((zoomEnabled ? zoom_ : 1.0) * 100.0))));

  tagsBtn_->setActiveHighlight(sideMode_ == SideMode::Tags);
  detailsBtn_->setActiveHighlight(sideMode_ == SideMode::Details);

  acctRefreshBtn_->setVisible(accountStale_);
  // Signed out, the reaction buttons stay live and open the Sign In panel instead.
  const bool canReact = !accountStale_;
  upvoteBtn_->setEnabled(canReact);
  favBtn_->setEnabled(canReact);
  savePlusBtn_->setEnabled(canReact);
  upvoteBtn_->setActiveHighlight(post_.vote == 1);
  favBtn_->setActiveHighlight(post_.isFavorited);

  prevBtn_->setEnabled(canPrev_);
  nextBtn_->setEnabled(canNext_);
  update();
}

void ViewerOverlay::stopMedia() {
  loadEpoch_->fetch_add(1, std::memory_order_acq_rel);
  decoder_.clear();
  pendingDecodes_ = 0;
  originalDecoding_ = false;
  attemptedOrigUrl_.clear();
  // abort() runs the finished handler synchronously, which clears these members; detach first.
  QNetworkReply *sample = sampleReply_;
  QNetworkReply *original = originalReply_;
  sampleReply_ = nullptr;
  originalReply_ = nullptr;
  abortSilently(sample, this);
  abortSilently(original, this);
  if (movie_) {
    movie_->disconnect(this);
    movie_->stop();
    movie_->setDevice(nullptr);
    delete movie_;
    movie_ = nullptr;
  }
  if (animBuffer_) {
    animBuffer_->close();
    delete animBuffer_;
    animBuffer_ = nullptr;
  }
  animPlaying_ = false;
  animLoading_ = false;
  animStaticFallback_ = false;
  centerPlayBtn_->setEnabled(true);
  centerPlayBtn_->hide();
#ifdef LIBFURRY_HAS_MULTIMEDIA
  ++videoSessionGen_;
  videoControlsIdleTimer_.stop();
  videoActive_ = false;
  activeVideoUrl_.clear();
  if (player_) {
    player_->stop();
    player_->setSource(QUrl());
  }
  if (videoProxy_) {
    videoProxy_->stopStream();
  }
  videoFrame_ = {};
  videoLoading_ = false;
  videoBuffering_ = false;
  videoPlaying_ = false;
  videoControlsVisible_ = true;
  scrubPreviewActive_ = false;
  if (videoBar_) {
    videoBar_->setPlaying(false);
    videoBar_->setBuffering(false);
    videoBar_->setPositionAndDuration(0, 0);
    videoBar_->setBufferedSegments({}, 0.0);
    videoBar_->hide();
  }
#endif
}

void ViewerOverlay::startMediaLoad() {
  if (post_.isVideo()) {
    const QString poster = !post_.sampleUrl.isEmpty() ? post_.sampleUrl : post_.previewUrl;
    if (!poster.isEmpty()) fetchImageUrl(QUrl(poster), false);
#ifdef LIBFURRY_HAS_MULTIMEDIA
    const QString fileUrlStr = (detail_ && !detail_->fileUrl.isEmpty()) ? detail_->fileUrl : post_.fileUrl;
    if (!fileUrlStr.isEmpty() && policy_.isAllowedMediaUrl(QUrl(fileUrlStr))) {
      startVideoPlayback();
    } else {
      centerPlayBtn_->setIconName(QStringLiteral("play"));
      centerPlayBtn_->setToolTip(QStringLiteral("Play video (Space)"));
      centerPlayBtn_->setEnabled(true);
      centerPlayBtn_->show();
      centerPlayBtn_->raise();
    }
#else
    centerPlayBtn_->hide();
#endif
    checkMediaErrorIfIdle();
    return;
  }
  if (post_.isAnimation()) {
    const QString poster = !post_.previewWebp.isEmpty() ? post_.previewWebp : post_.previewUrl;
    if (!poster.isEmpty()) fetchImageUrl(QUrl(poster), false);
    centerPlayBtn_->setIconName(QStringLiteral("play"));
    centerPlayBtn_->setToolTip(QStringLiteral("Play animation (Space)"));
    centerPlayBtn_->setEnabled(true);
    centerPlayBtn_->show();
    centerPlayBtn_->raise();
    checkMediaErrorIfIdle();
    return;
  }
  const QString sampleUrl = !post_.sampleUrl.isEmpty() ? post_.sampleUrl : post_.previewUrl;
  const QString origUrl = !post_.fileUrl.isEmpty() ? post_.fileUrl : (detail_ ? detail_->fileUrl : QString());
  if (!sampleUrl.isEmpty() && sampleUrl != origUrl) fetchImageUrl(QUrl(sampleUrl), false);
  if (!origUrl.isEmpty()) {
    attemptedOrigUrl_ = origUrl;
    fetchImageUrl(QUrl(origUrl), true);
  }
  checkMediaErrorIfIdle();
}

void ViewerOverlay::fetchImageUrl(const QUrl &url, bool isOriginal, int hopCount) {
  if (!url.isValid() || !policy_.isAllowedMediaUrl(url)) {
    checkMediaErrorIfIdle();
    return;
  }
  const quint64 epoch = loadEpoch_->load(std::memory_order_acquire);

  QNetworkRequest req = makeSecureRequest(url, true);
  QNetworkReply *reply = nam_.get(req);
  if (isOriginal) originalReply_ = reply;
  else sampleReply_ = reply;

  // Bounded body: e621 caps uploads at 100 MB; anything larger is refused before it is buffered.
  auto body = std::make_shared<QByteArray>();
  auto overflow = std::make_shared<bool>(false);
  connect(reply, &QNetworkReply::metaDataChanged, this, [reply, overflow]() {
    const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
    if (cl.isValid() && cl.toLongLong() > kMaxViewerMediaBytes) {
      *overflow = true;
      reply->abort();
    }
  });
  connect(reply, &QNetworkReply::readyRead, this, [reply, body, overflow]() {
    if (*overflow) return;
    const QByteArray chunk = reply->readAll();
    if (body->size() + chunk.size() > kMaxViewerMediaBytes) {
      *overflow = true;
      reply->abort();
      return;
    }
    body->append(chunk);
  });

  connect(reply, &QNetworkReply::finished, this, [this, reply, url, isOriginal, hopCount, epoch, body, overflow]() {
    reply->deleteLater();
    if (isOriginal && originalReply_ == reply) originalReply_ = nullptr;
    if (!isOriginal && sampleReply_ == reply) sampleReply_ = nullptr;
    if (epoch != loadEpoch_->load(std::memory_order_acquire)) return;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (isRedirectStatus(status)) {
      const QUrl loc = parseRedirectLocation(reply->attribute(QNetworkRequest::RedirectionTargetAttribute),
                                             reply->rawHeader("Location"));
      QUrl resolved;
      if (validateRedirect(url, loc, "GET", true, hopCount, policy_, &resolved).isEmpty()) {
        fetchImageUrl(resolved, isOriginal, hopCount + 1);
        return;
      }
      checkMediaErrorIfIdle();
      update();
      return;
    }

    if (*overflow || reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
      checkMediaErrorIfIdle();
      update();
      return;
    }
    if (reply->bytesAvailable() > 0) {
      const QByteArray tail = reply->readAll();
      if (body->size() + tail.size() > kMaxViewerMediaBytes) {
        checkMediaErrorIfIdle();
        update();
        return;
      }
      body->append(tail);
    }
    decodeImageAsync(std::move(*body), isOriginal, epoch);
  });
}

void ViewerOverlay::checkMediaErrorIfIdle() {
  // Do not show "Media unavailable" / hide Play just because a video/animation poster failed when the media file itself can still play.
  const QString fileUrlStr = (detail_ && !detail_->fileUrl.isEmpty()) ? detail_->fileUrl : post_.fileUrl;
  bool canPlayType = post_.isAnimation() && !animStaticFallback_;
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (post_.isVideo()) canPlayType = true;
#endif
  const bool hasPlayableMedia = canPlayType && !fileUrlStr.isEmpty() && policy_.isAllowedMediaUrl(QUrl(fileUrlStr));
  if (hasPlayableMedia) return;
  if (!sampleReply_ && !originalReply_ && pendingDecodes_ == 0 &&
      originalImg_.isNull() && sampleImg_.isNull() && previewImg_.isNull()) {
    setMediaError(true);
  }
}

void ViewerOverlay::decodeImageAsync(QByteArray bytes, bool isOriginal, quint64 epoch) {
  ++pendingDecodes_;
  if (isOriginal) originalDecoding_ = true;
  QPointer<ViewerOverlay> guard(this);
  auto epochPtr = loadEpoch_;
  decoder_.start([guard, epochPtr, bytes = std::move(bytes), isOriginal, epoch]() mutable {
    Platform::lowerWorkerThreadPriority();
    if (epochPtr->load(std::memory_order_acquire) != epoch) return;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setAutoTransform(true);
    reader.setAllocationLimit(1024);
    // Huge originals are scaled to at most 8192px on the long side: still sharp at 6x zoom on 4K.
    const QSize src = reader.size();
    constexpr int kMaxSide = 8192;
    if (src.isValid() && std::max(src.width(), src.height()) > kMaxSide) {
      reader.setScaledSize(src.scaled(kMaxSide, kMaxSide, Qt::KeepAspectRatio));
    }
    if (epochPtr->load(std::memory_order_acquire) != epoch) return;
    QImage img = reader.read();
    if (epochPtr->load(std::memory_order_acquire) != epoch) return;
    // Pre-convert to native raster format off the GUI thread so panning/zooming never stalls.
    if (!img.isNull() && img.format() != QImage::Format_ARGB32_Premultiplied && img.format() != QImage::Format_RGB32) {
      img = img.convertToFormat(img.hasAlphaChannel() ? QImage::Format_ARGB32_Premultiplied : QImage::Format_RGB32);
    }
    if (!guard || epochPtr->load(std::memory_order_acquire) != epoch) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, img = std::move(img), isOriginal, epoch]() mutable {
          if (!guard || epoch != guard->loadEpoch_->load(std::memory_order_acquire)) return;
          guard->pendingDecodes_ = std::max(0, guard->pendingDecodes_ - 1);
          if (isOriginal) guard->originalDecoding_ = false;
          if (img.isNull()) {
            guard->checkMediaErrorIfIdle();
            guard->update();
            return;
          }
          if (isOriginal) guard->originalImg_ = std::move(img);
          else guard->sampleImg_ = std::move(img);
          guard->setMediaError(false);
          guard->update();
        },
        Qt::QueuedConnection);
  });
}

void ViewerOverlay::setMediaError(bool error) {
  mediaError_ = error;
  if (error && centerPlayBtn_) {
    centerPlayBtn_->hide();
  } else if (!error && open_ && centerPlayBtn_) {
    const QString fileUrlStr = (detail_ && !detail_->fileUrl.isEmpty()) ? detail_->fileUrl : post_.fileUrl;
    const bool urlOk = !fileUrlStr.isEmpty() && policy_.isAllowedMediaUrl(QUrl(fileUrlStr));
    bool shouldShowPlay = false;
    if (post_.isAnimation() && urlOk && !animPlaying_ && !animStaticFallback_ && !animLoading_) {
      centerPlayBtn_->setIconName(QStringLiteral("play"));
      centerPlayBtn_->setToolTip(QStringLiteral("Play animation (Space)"));
      shouldShowPlay = true;
    }
#ifdef LIBFURRY_HAS_MULTIMEDIA
    if (post_.isVideo() && urlOk && !videoPlaying_ && !videoLoading_) {
      centerPlayBtn_->setIconName(QStringLiteral("play"));
      centerPlayBtn_->setToolTip(QStringLiteral("Play video (Space)"));
      shouldShowPlay = true;
    }
#endif
    if (shouldShowPlay && !centerPlayBtn_->isVisible()) {
      centerPlayBtn_->setEnabled(true);
      centerPlayBtn_->show();
      centerPlayBtn_->raise();
      layoutControls();
    }
  }
  if (!mediaRetryBtn_) return;
  mediaRetryBtn_->setVisible(error && open_);
  if (error) {
    const QRectF stage = mediaStageRect();
    const QSize sz = mediaRetryBtn_->sizeHint();
    mediaRetryBtn_->setGeometry(int(stage.center().x() - sz.width() / 2.0), int(stage.center().y() + 22), sz.width(), 34);
    mediaRetryBtn_->raise();
  }
  update();
}

void ViewerOverlay::loadAnimation() {
  const QString urlStr = (detail_ && !detail_->fileUrl.isEmpty()) ? detail_->fileUrl : post_.fileUrl;
  const QUrl url(urlStr);
  if (!url.isValid() || !policy_.isAllowedMediaUrl(url)) {
    checkMediaErrorIfIdle();
    return;
  }

  setMediaError(false);
  animLoading_ = true;
  centerPlayBtn_->setEnabled(false);
  update();
  fetchAnimationUrl(url, 0);
}

void ViewerOverlay::fetchAnimationUrl(const QUrl &url, int hopCount) {
  if (!url.isValid() || !policy_.isAllowedMediaUrl(url)) {
    animLoading_ = false;
    centerPlayBtn_->setEnabled(true);
    checkMediaErrorIfIdle();
    update();
    return;
  }
  const quint64 epoch = loadEpoch_->load(std::memory_order_acquire);
  QNetworkReply *reply = nam_.get(makeSecureRequest(url, true));
  originalReply_ = reply;
  auto body = std::make_shared<QByteArray>();
  auto overflow = std::make_shared<bool>(false);
  connect(reply, &QNetworkReply::metaDataChanged, this, [reply, overflow]() {
    const QVariant cl = reply->header(QNetworkRequest::ContentLengthHeader);
    if (cl.isValid() && cl.toLongLong() > kMaxViewerMediaBytes) {
      *overflow = true;
      reply->abort();
    }
  });
  connect(reply, &QNetworkReply::readyRead, this, [reply, body, overflow]() {
    if (*overflow) return;
    const QByteArray chunk = reply->readAll();
    if (body->size() + chunk.size() > kMaxViewerMediaBytes) {
      *overflow = true;
      reply->abort();
      return;
    }
    body->append(chunk);
  });
  connect(reply, &QNetworkReply::finished, this, [this, reply, url, hopCount, epoch, body, overflow]() {
    reply->deleteLater();
    if (originalReply_ == reply) originalReply_ = nullptr;
    if (epoch != loadEpoch_->load(std::memory_order_acquire)) return;

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (isRedirectStatus(status)) {
      const QUrl loc = parseRedirectLocation(reply->attribute(QNetworkRequest::RedirectionTargetAttribute),
                                             reply->rawHeader("Location"));
      QUrl resolved;
      if (validateRedirect(url, loc, "GET", true, hopCount, policy_, &resolved).isEmpty()) {
        fetchAnimationUrl(resolved, hopCount + 1);
        return;
      }
      animLoading_ = false;
      centerPlayBtn_->setEnabled(true);
      if (!sampleReply_ && pendingDecodes_ == 0 && originalImg_.isNull() && sampleImg_.isNull() && previewImg_.isNull()) {
        setMediaError(true);
      }
      update();
      return;
    }

    animLoading_ = false;
    centerPlayBtn_->setEnabled(true);
    if (*overflow || reply->error() != QNetworkReply::NoError || status < 200 || status >= 300) {
      if (!sampleReply_ && pendingDecodes_ == 0 && originalImg_.isNull() && sampleImg_.isNull() && previewImg_.isNull()) {
        setMediaError(true);
      }
      update();
      return;
    }
    if (reply->bytesAvailable() > 0) {
      const QByteArray tail = reply->readAll();
      if (body->size() + tail.size() > kMaxViewerMediaBytes) {
        if (!sampleReply_ && pendingDecodes_ == 0 && originalImg_.isNull() && sampleImg_.isNull() && previewImg_.isNull()) {
          setMediaError(true);
        }
        update();
        return;
      }
      body->append(tail);
    }
    QByteArray raw = std::move(*body);
    animBuffer_ = new QBuffer(this);
    animBuffer_->setData(raw);
    animBuffer_->open(QIODevice::ReadOnly);
    movie_ = new QMovie(animBuffer_, QByteArray(), this);
    if (!movie_->isValid() || !movie_->jumpToFrame(0) || movie_->currentImage().isNull()) {
      // APNG or unsupported container: fall back to static decode instead of an infinite spinner.
      delete movie_;
      movie_ = nullptr;
      animBuffer_->close();
      delete animBuffer_;
      animBuffer_ = nullptr;
      animStaticFallback_ = true;
      centerPlayBtn_->hide();
      decodeImageAsync(std::move(raw), true, epoch);
      update();
      return;
    }
    connect(movie_, &QMovie::frameChanged, this, [this]() { update(); });
    movie_->start();
    animPlaying_ = true;
    setMediaError(false);
    centerPlayBtn_->setIconName(QStringLiteral("pause"));
    centerPlayBtn_->setToolTip(QStringLiteral("Pause animation (Space)"));
    centerPlayBtn_->show();
    centerPlayBtn_->raise();
    layoutControls();
    update();
  });
}

void ViewerOverlay::toggleAnimationPlay() {
  clickCloseTimer_.stop();
  if (animLoading_ || animStaticFallback_) return;
  if (!movie_) {
    loadAnimation();
    return;
  }
  animPlaying_ = !animPlaying_;
  movie_->setPaused(!animPlaying_);
  centerPlayBtn_->setIconName(animPlaying_ ? QStringLiteral("pause") : QStringLiteral("play"));
  centerPlayBtn_->setToolTip(animPlaying_ ? QStringLiteral("Pause animation (Space)") : QStringLiteral("Play animation (Space)"));
  layoutControls();
  update();
}

void ViewerOverlay::startVideoPlayback() {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  clickCloseTimer_.stop();
  if (!ensureVideoPlayer()) {
    if (!sampleReply_ && pendingDecodes_ == 0 && sampleImg_.isNull() && previewImg_.isNull()) setMediaError(true);
    return;
  }
  if (videoActive_ && !activeVideoUrl_.isEmpty()) {
    if (player_->playbackState() == QMediaPlayer::PlayingState) {
      player_->pause();
      videoPlaying_ = false;
      videoControlsIdleTimer_.stop();
      if (videoBar_) videoBar_->setPlaying(false);
      revealVideoControls();
      centerPlayBtn_->setIconName(QStringLiteral("play"));
      centerPlayBtn_->setToolTip(QStringLiteral("Play video (Space)"));
      centerPlayBtn_->show();
      centerPlayBtn_->raise();
      layoutControls();
    } else {
      const quint64 gen = videoSessionGen_;
      if (!videoLoop_ && player_->mediaStatus() == QMediaPlayer::EndOfMedia) {
        player_->setPosition(0);
      }
      videoPlaying_ = true;
      if (videoBar_) videoBar_->setPlaying(true);
      centerPlayBtn_->hide();
      player_->play();
      if (videoSessionGen_ == gen && videoActive_) {
        revealVideoControls();
        setFocus();
      }
    }
    return;
  }

  const QString urlStr = (detail_ && !detail_->fileUrl.isEmpty()) ? detail_->fileUrl : post_.fileUrl;
  const QUrl url(urlStr);
  if (!url.isValid() || !policy_.isAllowedMediaUrl(url)) {
    if (!sampleReply_ && pendingDecodes_ == 0 && sampleImg_.isNull() && previewImg_.isNull()) setMediaError(true);
    return;
  }

  videoProxy_->setNetworkPolicy(policy_);
  const QUrl proxyUrl = videoProxy_->openStream(url, post_.fileExt);
  if (!proxyUrl.isValid()) {
    if (!sampleReply_ && pendingDecodes_ == 0 && sampleImg_.isNull() && previewImg_.isNull()) setMediaError(true);
    return;
  }

  const quint64 gen = ++videoSessionGen_;
  activeVideoUrl_ = proxyUrl;
  videoActive_ = true;
  videoLoading_ = true;
  videoBuffering_ = true;
  videoPlaying_ = true;
  videoControlsVisible_ = true;
  setMediaError(false);
  centerPlayBtn_->hide();

  audio_->setMuted(videoMuted_);
  audio_->setVolume(videoVolume_);
  player_->setLoops(videoLoop_ ? QMediaPlayer::Infinite : 1);
  player_->setPlaybackRate(videoSpeed_);

  if (videoBar_) {
    videoBar_->setPlaying(true);
    videoBar_->setBuffering(true);
    const qint64 hintDurMs = (detail_ && detail_->duration > 0.0) ? qint64(std::llround(detail_->duration * 1000.0)) : 0;
    videoBar_->setPositionAndDuration(0, hintDurMs);
    videoBar_->setBufferedSegments({}, 0.0);
    videoBar_->setVolume(videoVolume_);
    videoBar_->setMuted(videoMuted_);
    videoBar_->setLooping(videoLoop_);
    videoBar_->setPlaybackRate(videoSpeed_);
    videoBar_->show();
    videoBar_->raise();
    layoutControls();
  }

  player_->setSource(proxyUrl);
  if (videoSessionGen_ == gen && videoActive_) {
    player_->play();
    if (videoSessionGen_ == gen && videoActive_) {
      videoControlsIdleTimer_.start();
      setFocus();
    }
  }
  update();
#endif
}

#ifdef LIBFURRY_HAS_MULTIMEDIA
void ViewerOverlay::seekVideoTo(qint64 positionMs) {
  if (!open_ || !post_.isVideo() || !videoActive_ || !player_) return;
  const qint64 dur = player_->duration();
  const qint64 target = (dur > 0) ? std::clamp<qint64>(positionMs, 0, dur) : std::max<qint64>(0, positionMs);
  player_->setPosition(target);
  if (videoBar_) videoBar_->setPositionAndDuration(target, dur);
  revealVideoControls();
}

void ViewerOverlay::seekVideoBy(qint64 deltaMs) {
  if (!open_ || !post_.isVideo() || !videoActive_ || !player_) return;
  seekVideoTo(player_->position() + deltaMs);
}

void ViewerOverlay::setVideoMuted(bool muted) {
  videoMuted_ = muted;
  if (audio_) audio_->setMuted(videoMuted_);
  if (videoBar_) videoBar_->setMuted(videoMuted_);
  revealVideoControls();
}

void ViewerOverlay::setVideoVolume(float volume) {
  videoVolume_ = std::clamp(volume, 0.0f, 1.0f);
  videoMuted_ = (videoVolume_ <= 0.001f);
  if (audio_) {
    audio_->setVolume(videoVolume_);
    audio_->setMuted(videoMuted_);
  }
  if (videoBar_) {
    videoBar_->setVolume(videoVolume_);
    videoBar_->setMuted(videoMuted_);
  }
  revealVideoControls();
}

void ViewerOverlay::setVideoLooping(bool looping) {
  videoLoop_ = looping;
  if (player_) player_->setLoops(videoLoop_ ? QMediaPlayer::Infinite : 1);
  if (videoBar_) videoBar_->setLooping(videoLoop_);
  revealVideoControls();
}

void ViewerOverlay::setVideoPlaybackRate(qreal rate) {
  videoSpeed_ = std::clamp<qreal>(rate, 0.25, 4.0);
  if (player_) player_->setPlaybackRate(videoSpeed_);
  if (videoBar_) videoBar_->setPlaybackRate(videoSpeed_);
  revealVideoControls();
}

void ViewerOverlay::revealVideoControls() {
  if (!open_ || !post_.isVideo() || !videoBar_ || !videoActive_) return;
  videoControlsVisible_ = true;
  if (!videoBar_->isVisible()) {
    videoBar_->show();
    videoBar_->raise();
    layoutControls();
  }
  if (videoPlaying_ && !videoBar_->isPointerInside() && !videoBuffering_ && !videoLoading_) {
    videoControlsIdleTimer_.start();
  } else {
    videoControlsIdleTimer_.stop();
  }
}

void ViewerOverlay::updateVideoControlsVisibility() {
  if (!videoBar_) return;
  const bool shouldShow = open_ && post_.isVideo() && videoActive_ && videoControlsVisible_;
  videoBar_->setVisible(shouldShow);
  if (shouldShow) videoBar_->raise();
}

void ViewerOverlay::syncVideoBarBuffered() {
  if (!open_ || !post_.isVideo() || !videoActive_ || !videoBar_) return;
  const auto segs = videoProxy_ ? videoProxy_->bufferedSegments() : QVector<std::pair<double, double>>{};
  const double fallback = player_ ? double(player_->bufferProgress()) : 0.0;
  videoBar_->setBufferedSegments(segs, fallback);
}
#endif

void ViewerOverlay::rebuildSidePanel() {
  QWidget *fw = window() ? window()->focusWidget() : QApplication::focusWidget();
  const bool focusWasInsideSide = sideBody_ && fw && (fw == sideBody_ || sideBody_->isAncestorOf(fw));
  const bool sameContent = (lastSidePostId_ == post_.id && lastSideMode_ == sideMode_);
  const int prevScrollY = (sameContent && sideScroll_ && sideScroll_->verticalScrollBar())
                              ? sideScroll_->verticalScrollBar()->value()
                              : 0;
  lastSidePostId_ = post_.id;
  lastSideMode_ = sideMode_;

  auto *fresh = new QWidget();
  auto *v = new QVBoxLayout(fresh);
  v->setContentsMargins(2, 2, 6, 8);
  v->setSpacing(6);

  const auto &pal = Theme::palette();
  const QString mutedStyle = QStringLiteral("color: %1; background: transparent;").arg(pal.muted.name());
  const QString textStyle = QStringLiteral("color: %1; background: transparent;").arg(pal.text.name());

  auto configureSideBtn = [this](QPushButton *b) {
    b->setFocusPolicy(Qt::TabFocus);
    b->installEventFilter(this);
  };

  if (sideMode_ == SideMode::Tags) {
    sideTitle_->setText(QStringLiteral("Tags & Blacklist"));

    if (!bypassedRules_.isEmpty()) {
      auto *warnBox = new QLabel(fresh);
      warnBox->setWordWrap(true);
      warnBox->setTextFormat(Qt::PlainText);
      const QString hdr = blacklistPaused_ ? QStringLiteral("Blacklist paused — matched:")
                                           : QStringLiteral("Disabled blacklist — matched:");
      warnBox->setText(hdr + QLatin1Char('\n') + bypassedRules_.join(QStringLiteral(", ")));
      warnBox->setStyleSheet(
          QStringLiteral("background: %1; color: %2; border: 1px solid %3; border-radius: 10px; padding: 7px 9px; font-size: 11px;")
              .arg(pal.blacklistBadgeBg.name(QColor::HexArgb), pal.blacklistBadgeFg.name(),
                   pal.blacklistWarnRing.name(QColor::HexArgb)));
      v->addWidget(warnBox);
    }

    // Pools
    const QVector<qint64> pools = detail_ && !detail_->pools.isEmpty() ? detail_->pools : parsePoolIds(post_.pools);
    if (!pools.isEmpty()) {
      auto *hdr = new QLabel(QStringLiteral("Pools"), fresh);
      hdr->setFont(Theme::font(11, QFont::Medium));
      hdr->setStyleSheet(mutedStyle);
      v->addWidget(hdr);
      for (qint64 pid : pools) {
        auto *btn = new QPushButton(QStringLiteral("#%1").arg(pid), fresh);
        btn->setFlat(true);
        btn->setCursor(Qt::PointingHandCursor);
        configureSideBtn(btn);
        btn->setStyleSheet(QStringLiteral("QPushButton { text-align: left; border: 0; padding: 4px 6px; border-radius: 7px; color: %1; font-size: 12px; } QPushButton:hover, QPushButton:focus { background: %2; color: %3; }")
                               .arg(pal.tagText.name(), pal.hoverFill.name(QColor::HexArgb), pal.tagHover.name()));
        connect(btn, &QPushButton::clicked, this, [this, pid]() {
          emit searchRequested(QStringLiteral("pool:%1").arg(pid));
        });
        v->addWidget(btn);
      }
    }

    if (!detail_) {
      if (!detailError_.isEmpty()) {
        auto *retry = new PillButton(QStringLiteral("Could not load tags · Retry"), PillButton::Subtle, fresh);
        connect(retry, &QAbstractButton::clicked, this, [this]() { emit detailRetryRequested(post_.id); });
        v->addWidget(retry);
      } else {
        auto *loading = new QLabel(QStringLiteral("Loading tags…"), fresh);
        loading->setStyleSheet(mutedStyle);
        v->addWidget(loading);
      }
    } else {
      if (!signedIn_) {
        auto *hint = new QPushButton(QStringLiteral("Sign in to sync the blacklist"), fresh);
        hint->setFlat(true);
        hint->setCursor(Qt::PointingHandCursor);
        configureSideBtn(hint);
        hint->setStyleSheet(QStringLiteral("QPushButton { text-align: left; border: 0; padding: 4px; color: %1; font-size: 12px; }").arg(pal.accent.name()));
        connect(hint, &QPushButton::clicked, this, &ViewerOverlay::signInRequested);
        v->addWidget(hint);
      }

      QSet<QString> activeRules;
      QSet<QString> inactiveSingleRules;
      for (const auto &r : blacklistRules_) {
        const QString key = r.text.trimmed().toLower();
        if (r.enabled) {
          activeRules.insert(key);
          if (blacklistPaused_) inactiveSingleRules.insert(key);
        } else {
          inactiveSingleRules.insert(key);
        }
      }

      const QStringList order = {QStringLiteral("artist"), QStringLiteral("copyright"), QStringLiteral("character"),
                                 QStringLiteral("species"), QStringLiteral("general"), QStringLiteral("meta")};
      for (const QString &cat : order) {
        const QStringList list = detail_->tags.value(cat);
        if (list.isEmpty()) continue;
        QString title = cat;
        title[0] = title[0].toUpper();
        auto *hdr = new QLabel(title, fresh);
        hdr->setFont(Theme::font(11, QFont::Medium));
        hdr->setStyleSheet(mutedStyle);
        v->addWidget(hdr);

        for (const QString &tag : list) {
          auto *row = new QWidget(fresh);
          auto *hl = new QHBoxLayout(row);
          hl->setContentsMargins(0, 0, 0, 0);
          hl->setSpacing(4);
          auto *tagBtn = new QPushButton(escapeMnemonic(tag), row);
          tagBtn->setFlat(true);
          tagBtn->setCursor(Qt::PointingHandCursor);
          tagBtn->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
          tagBtn->setMinimumWidth(0);
          tagBtn->setToolTip(plainTooltip(tag));
          configureSideBtn(tagBtn);
          const bool matchedInactive = inactiveSingleRules.contains(tag.toLower());
          if (matchedInactive) {
            tagBtn->setStyleSheet(
                QStringLiteral("QPushButton { text-align: left; border: 1px solid %1; padding: 3px 5px; border-radius: 7px; background: %2; color: %3; font-size: 12px; } QPushButton:hover, QPushButton:focus { background: %4; color: %3; }")
                    .arg(pal.blacklistWarnRing.name(QColor::HexArgb), pal.blacklistWarnTint.name(QColor::HexArgb),
                         pal.blacklistBadgeFg.name(), pal.hoverFill.name(QColor::HexArgb)));
          } else {
            tagBtn->setStyleSheet(QStringLiteral("QPushButton { text-align: left; border: 0; padding: 4px 5px; border-radius: 7px; color: %1; font-size: 12px; } QPushButton:hover, QPushButton:focus { background: %2; color: %3; }")
                                      .arg(pal.tagText.name(), pal.hoverFill.name(QColor::HexArgb), pal.tagHover.name()));
          }
          connect(tagBtn, &QPushButton::clicked, this, [this, tag]() { emit searchRequested(tag); });
          hl->addWidget(tagBtn, 1);

          if (signedIn_) {
            const bool blocked = activeRules.contains(tag.toLower());
            auto *tog = new QPushButton(blocked ? QStringLiteral("−") : QStringLiteral("+"), row);
            tog->setFixedSize(24, 24);
            tog->setCursor(Qt::PointingHandCursor);
            tog->setToolTip(blocked ? QStringLiteral("Remove from blacklist") : QStringLiteral("Add to blacklist"));
            configureSideBtn(tog);
            tog->setStyleSheet(QStringLiteral("QPushButton { border: 0; border-radius: 7px; background: %1; color: %2; font-size: 13px; }")
                                   .arg((blocked ? pal.tagToggleActive : pal.tagToggle).name(QColor::HexArgb), pal.text.name()));
            connect(tog, &QPushButton::clicked, this, [this, tag]() { emit blacklistToggleRequested(tag); });
            hl->addWidget(tog);
          }
          v->addWidget(row);
        }
      }
    }
  } else if (sideMode_ == SideMode::Details) {
    sideTitle_->setText(QStringLiteral("Details"));
    auto addRow = [&](const QString &label, const QString &val) {
      auto *row = new QWidget(fresh);
      auto *hl = new QHBoxLayout(row);
      hl->setContentsMargins(4, 6, 4, 6);
      hl->setSpacing(8);
      auto *k = new QLabel(label, row);
      k->setTextFormat(Qt::PlainText);
      k->setStyleSheet(mutedStyle);
      auto *valLbl = new QLabel(val, row);
      valLbl->setTextFormat(Qt::PlainText);
      valLbl->setStyleSheet(textStyle);
      valLbl->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      valLbl->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
      valLbl->setWordWrap(true);
      hl->addWidget(k);
      hl->addWidget(valLbl, 1);
      row->setStyleSheet(QStringLiteral("border-bottom: 1px solid %1;").arg(pal.separator.name(QColor::HexArgb)));
      v->addWidget(row);
    };

    QString ratingName = post_.rating.toUpper();
    if (post_.rating == QLatin1String("s")) ratingName = QStringLiteral("Safe");
    else if (post_.rating == QLatin1String("q")) ratingName = QStringLiteral("Questionable");
    else if (post_.rating == QLatin1String("e")) ratingName = QStringLiteral("Explicit");
    addRow(QStringLiteral("Rating"), ratingName);
    // Fix UX bug #27: handle null/0 dimensions cleanly
    addRow(QStringLiteral("Size"), (post_.width > 0 && post_.height > 0)
                                       ? QStringLiteral("%1 × %2").arg(post_.width).arg(post_.height)
                                       : QStringLiteral("—"));
    addRow(QStringLiteral("Format"), post_.fileExt.isEmpty() ? QStringLiteral("—") : post_.fileExt.toUpper());
    addRow(QStringLiteral("File size"), formatFileSize(detail_ && detail_->fileSize > 0 ? detail_->fileSize : post_.size));
    if (detail_ && detail_->duration >= 0.0) addRow(QStringLiteral("Duration"), formatDuration(detail_->duration));
    addRow(QStringLiteral("Score"), QString::number(detail_ ? detail_->score : post_.score));
    addRow(QStringLiteral("Favorites"), QString::number(detail_ ? detail_->favCount : post_.favCount));
    if (detail_) {
      addRow(QStringLiteral("Comments"), QString::number(detail_->commentCount));
      if (!detail_->createdAt.isEmpty()) addRow(QStringLiteral("Uploaded"), detail_->createdAt.left(10));
      addRow(QStringLiteral("Uploader"), detail_->uploader.isEmpty() ? QStringLiteral("—") : detail_->uploader);
      if (!detail_->sources.isEmpty()) {
        auto *sh = new QLabel(QStringLiteral("Sources (click to copy)"), fresh);
        sh->setFont(Theme::font(11, QFont::Medium));
        sh->setStyleSheet(mutedStyle);
        v->addSpacing(8);
        v->addWidget(sh);
        const int srcMaxW = std::max(120, sidePanel_->width() - 48);
        for (const QString &src : detail_->sources) {
          auto *sb = new QPushButton(escapeMnemonic(Theme::elided(Theme::font(11), src, srcMaxW)), fresh);
          sb->setFlat(true);
          sb->setToolTip(plainTooltip(src));
          sb->setCursor(Qt::PointingHandCursor);
          sb->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
          sb->setMinimumWidth(0);
          configureSideBtn(sb);
          sb->setStyleSheet(QStringLiteral("QPushButton { text-align: left; border: 0; padding: 6px; border-radius: 7px; color: %1; font-size: 11px; } QPushButton:hover, QPushButton:focus { background: %2; }")
                                .arg(pal.text.name(), pal.hoverFill.name(QColor::HexArgb)));
          connect(sb, &QPushButton::clicked, this, [this, src]() { emit copyTextRequested(src); });
          v->addWidget(sb);
        }
      }
    } else if (!detailError_.isEmpty()) {
      auto *retry = new PillButton(QStringLiteral("Could not load details · Retry"), PillButton::Subtle, fresh);
      connect(retry, &QAbstractButton::clicked, this, [this]() { emit detailRetryRequested(post_.id); });
      v->addWidget(retry);
    }
  }

  v->addStretch(1);
  if (QWidget *old = sideScroll_->takeWidget()) {
    old->hide();
    old->deleteLater();
  }
  sideScroll_->setWidget(fresh);
  sideBody_ = fresh;
  if (prevScrollY > 0) {
    const quint64 rebuildGen = ++sideRebuildGen_;
    QPointer<ViewerOverlay> selfGuard(this);
    QPointer<QScrollArea> saGuard(sideScroll_);
    QTimer::singleShot(0, sideScroll_, [selfGuard, saGuard, rebuildGen, prevScrollY]() {
      if (selfGuard && selfGuard->sideRebuildGen_ == rebuildGen && saGuard && saGuard->verticalScrollBar()) {
        saGuard->verticalScrollBar()->setValue(prevScrollY);
      }
    });
  } else {
    ++sideRebuildGen_;
  }
  if (focusWasInsideSide) setFocus();
}

QImage ViewerOverlay::currentDisplayImage() const {
  if (movie_) {
    const QImage frame = movie_->currentImage();
    if (!frame.isNull()) return frame;
  }
  if (!originalImg_.isNull()) return originalImg_;
  if (!sampleImg_.isNull()) return sampleImg_;
  return previewImg_;
}

QRectF ViewerOverlay::mediaStageRect() const {
  const int sidePad = width() <= 680 ? 52 : 95;
  const int rightPad = sideMode_ != SideMode::None ? (sidePanel_->width() + 30) : sidePad;
  return QRectF(sidePad, 98, std::max(100, width() - sidePad - rightPad), std::max(100, height() - 126));
}

QRectF ViewerOverlay::fitImageRect(const QSizeF &imgSize) const {
  const QRectF stage = mediaStageRect();
  if (imgSize.isEmpty()) return stage;
  const QSizeF scaled = imgSize.scaled(stage.size(), Qt::KeepAspectRatio);
  return QRectF(stage.center().x() - scaled.width() * 0.5, stage.center().y() - scaled.height() * 0.5,
                scaled.width(), scaled.height());
}

void ViewerOverlay::setZoom(double newScale, const QPointF &focalInWidget) {
  if (post_.isVideo()) return;
  const double clamped = std::clamp(newScale, 1.0, 6.0);
  if (std::abs(clamped - zoom_) < 1e-4) return;
  const QPointF center = mediaStageRect().center();
  const QPointF rel = focalInWidget - center - pan_;
  const double ratio = clamped / zoom_;
  zoom_ = clamped;
  if (zoom_ <= kZoomEpsilon) {
    zoom_ = 1.0;
    pan_ = {};
  } else {
    pan_ = pan_ - rel * (ratio - 1.0);
    clampPan();
  }
  setCursor(zoom_ > kZoomEpsilon ? Qt::OpenHandCursor : Qt::ArrowCursor);
  updateTopbarState();
}

void ViewerOverlay::clampPan() {
  // Fix UX bug #18: clamp pan to keep zoomed image within the stage bounds!
  const QImage active = currentDisplayImage();
  if (active.isNull() || zoom_ <= kZoomEpsilon) {
    pan_ = {};
    return;
  }
  const QRectF fit = fitImageRect(active.size());
  const QRectF stage = mediaStageRect();
  const qreal maxX = std::max<qreal>(0.0, (fit.width() * zoom_ - stage.width()) * 0.5 + 48.0);
  const qreal maxY = std::max<qreal>(0.0, (fit.height() * zoom_ - stage.height()) * 0.5 + 48.0);
  pan_.setX(std::clamp(pan_.x(), -maxX, maxX));
  pan_.setY(std::clamp(pan_.y(), -maxY, maxY));
}

void ViewerOverlay::layoutControls() {
  const int barMargin = width() <= 900 ? 13 : 18;
  topBar_->setGeometry(barMargin, 42, std::max(260, width() - 2 * barMargin), 46);
  idLabel_->setVisible(width() > 900);

  const int sideW = std::min(300, std::max(220, int(width() * 0.34)));
  sidePanel_->setGeometry(width() - sideW - 18, 98, sideW, std::max(160, height() - 126));

  // Vertically centered Prev/Next arrows (fixes UX bug #17!)
  const int arrowX = width() <= 680 ? 8 : 20;
  const int arrowY = (height() - prevBtn_->height()) / 2;
  prevBtn_->move(arrowX, arrowY);
  const int rightEdge = sideMode_ != SideMode::None ? (width() - sideW - 30) : width();
  nextBtn_->move(std::max(arrowX + 60, rightEdge - arrowX - nextBtn_->width()), arrowY);

  const QRectF stage = mediaStageRect();
  if (mediaError_) setMediaError(true);  // keeps the Retry button centred under the message
  if (post_.isAnimation() && animPlaying_) {
    // Move pause button to bottom-center of stage while playing so it doesn't obscure the art!
    centerPlayBtn_->move(int(stage.center().x() - centerPlayBtn_->width() * 0.5),
                         int(stage.bottom() - centerPlayBtn_->height() - 12));
  } else {
    centerPlayBtn_->move(int(stage.center().x() - centerPlayBtn_->width() * 0.5),
                         int(stage.center().y() - centerPlayBtn_->height() * 0.5));
  }
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (videoBar_) {
    const int availW = std::max(260, int(stage.width()) - 40);
    const int barW = std::min(680, availW);
    const int barH = videoBar_->height();
    videoBar_->setCompactMode(barW < 450);
    videoBar_->setGeometry(int(stage.center().x() - barW * 0.5), int(stage.bottom() - barH - 10), barW, barH);
    if (videoBar_->isVisible()) videoBar_->raise();
  }
#endif
}

void ViewerOverlay::resizeEvent(QResizeEvent *ev) {
  QWidget::resizeEvent(ev);
  layoutControls();
  clampPan();
}

void ViewerOverlay::paintEvent(QPaintEvent *) {
  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing, true);
  p.setRenderHint(QPainter::SmoothPixmapTransform, true);
  const auto &pal = Theme::palette();
  p.fillRect(rect(), pal.viewerBackdrop);

  const QRectF stage = mediaStageRect();
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (post_.isVideo() && videoFrame_.isValid()) {
    p.save();
    p.setClipRect(stage);
    QVideoFrame::PaintOptions opts;
    opts.backgroundColor = Qt::transparent;
    opts.aspectRatioMode = Qt::KeepAspectRatio;
    videoFrame_.paint(&p, stage, opts);
    p.restore();
  } else
#endif
  {
    const QImage img = currentDisplayImage();
    if (!img.isNull()) {
      const QRectF fit = fitImageRect(img.size());
      p.save();
      p.setClipRect(stage);
      p.translate(stage.center() + pan_);
      p.scale(zoom_, zoom_);
      p.translate(-stage.center());
      p.drawImage(fit, img);
      p.restore();
    } else if (mediaError_) {
      p.setFont(Theme::font(14));
      p.setPen(pal.muted);
      p.drawText(stage, Qt::AlignCenter, QStringLiteral("Media unavailable"));
    } else if (sampleReply_ || (!post_.isMotion() && originalReply_) || pendingDecodes_ > 0) {
      p.setFont(Theme::font(13));
      p.setPen(pal.muted);
      p.drawText(stage, Qt::AlignCenter, QStringLiteral("Loading…"));
    }
  }

  if (animLoading_) {
    p.setFont(Theme::font(12, QFont::Medium));
    p.setPen(pal.text);
    p.drawText(QRectF(stage.center().x() - 90, stage.center().y() + 36, 180, 26), Qt::AlignCenter, QStringLiteral("Loading animation…"));
  }
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (post_.isVideo() && videoActive_ && (videoLoading_ || videoBuffering_)) {
    const QString msg = videoFrame_.isValid() ? QStringLiteral("Buffering…") : QStringLiteral("Streaming video…");
    const QFont bf = Theme::font(12, QFont::Medium);
    const QFontMetrics fm(bf);
    const qreal pw = fm.horizontalAdvance(msg) + 28.0;
    const qreal ph = 30.0;
    const QRectF pill(stage.center().x() - pw * 0.5, stage.center().y() - ph * 0.5, pw, ph);
    Theme::drawGlassSurface(p, pill, 15.0, false);
    p.setFont(bf);
    p.setPen(pal.text);
    p.drawText(pill, Qt::AlignCenter, msg);
  }
  if (scrubPreviewActive_ && videoBar_ && videoBar_->isVisible()) {
    const QString ts = VideoControlBar::formatTimestamp(scrubPreviewMs_);
    const QFont tf = Theme::font(11, QFont::DemiBold);
    const QFontMetrics fm(tf);
    const qreal pw = fm.horizontalAdvance(ts) + 18.0;
    const qreal ph = 24.0;
    const qreal x = std::clamp<qreal>(scrubPreviewPos_.x() - pw * 0.5, videoBar_->x(),
                                      videoBar_->x() + videoBar_->width() - pw);
    const qreal y = videoBar_->y() - ph - 8.0;
    const QRectF tip(x, y, pw, ph);
    Theme::drawGlassSurface(p, tip, 10.0, false);
    p.setFont(tf);
    p.setPen(pal.text);
    p.drawText(tip, Qt::AlignCenter, ts);
  }
#endif
}

void ViewerOverlay::keyPressEvent(QKeyEvent *ev) {
  clickCloseTimer_.stop();
  const Qt::KeyboardModifiers mods = ev->modifiers() & ~Qt::KeypadModifier;

#ifdef LIBFURRY_HAS_MULTIMEDIA
  // Video Shift-modified shortcuts: Shift+Left/Right seek +-5s, Shift+Up/Down adjust volume +-10%.
  if (post_.isVideo() && mods == Qt::ShiftModifier) {
    if (ev->key() == Qt::Key_Left) {
      seekVideoBy(-5000);
      ev->accept();
      return;
    }
    if (ev->key() == Qt::Key_Right) {
      seekVideoBy(5000);
      ev->accept();
      return;
    }
    if (ev->key() == Qt::Key_Up) {
      setVideoVolume((videoMuted_ ? 0.0f : videoVolume_) + 0.10f);
      ev->accept();
      return;
    }
    if (ev->key() == Qt::Key_Down) {
      setVideoVolume((videoMuted_ ? 0.0f : videoVolume_) - 0.10f);
      ev->accept();
      return;
    }
  }
#endif

  // Support +, -, 0 with Shift (real keyboards send Shift+= for +) and Cmd/Ctrl zoom shortcuts (including Cmd+Shift+=).
  if ((mods & ~(Qt::ShiftModifier | Qt::ControlModifier)) == Qt::NoModifier) {
    if (ev->key() == Qt::Key_Plus || ev->key() == Qt::Key_Equal) {
      setZoom(std::min(6.0, zoom_ + 0.25), mediaStageRect().center());
      ev->accept();
      return;
    }
    if (ev->key() == Qt::Key_Minus) {
      setZoom(std::max(1.0, zoom_ - 0.25), mediaStageRect().center());
      ev->accept();
      return;
    }
    if (ev->key() == Qt::Key_0) {
      setZoom(1.0, mediaStageRect().center());
      ev->accept();
      return;
    }
  }

  if (mods != Qt::NoModifier) {
    QWidget::keyPressEvent(ev);
    return;
  }
  switch (ev->key()) {
    case Qt::Key_Escape:
      // Let an open child popover handle Escape before closing the side panel or viewer.
      for (Popover *pop : findChildren<Popover *>()) {
        if (pop->isVisible()) {
          QWidget::keyPressEvent(ev);
          return;
        }
      }
      if (sideMode_ != SideMode::None) {
        sideMode_ = SideMode::None;
        sidePanel_->hide();
        updateTopbarState();
        layoutControls();
        clampPan();
        update();
        setFocus();
      } else {
        closeViewer();
      }
      ev->accept();
      return;
    case Qt::Key_Space:
      // Fix bug #3: Space toggles play/pause on videos & animations instead of closing the viewer!
      if (post_.isVideo()) {
        startVideoPlayback();
      } else if (post_.isAnimation() && !animStaticFallback_) {
        toggleAnimationPlay();
      } else {
        closeViewer();
      }
      ev->accept();
      return;
#ifdef LIBFURRY_HAS_MULTIMEDIA
    case Qt::Key_M:
      if (post_.isVideo()) {
        setVideoMuted(!videoMuted_);
        ev->accept();
        return;
      }
      break;
    case Qt::Key_J:
      if (post_.isVideo()) {
        seekVideoBy(-5000);
        ev->accept();
        return;
      }
      break;
    case Qt::Key_L:
      if (post_.isVideo()) {
        seekVideoBy(5000);
        ev->accept();
        return;
      }
      break;
    case Qt::Key_Comma:
      if (post_.isVideo()) {
        seekVideoBy(-100);
        ev->accept();
        return;
      }
      break;
    case Qt::Key_Period:
      if (post_.isVideo()) {
        seekVideoBy(100);
        ev->accept();
        return;
      }
      break;
#endif
    case Qt::Key_Left:
    case Qt::Key_Up:
      if (canPrev_) emit moveRequested(-1);
      ev->accept();
      return;
    case Qt::Key_Right:
    case Qt::Key_Down:
      if (canNext_) emit moveRequested(1);
      ev->accept();
      return;
    case Qt::Key_B:
      toggleTagsPanel();
      ev->accept();
      return;
    case Qt::Key_I:
      toggleDetailsPanel();
      ev->accept();
      return;
    case Qt::Key_C:
      emit copyLinkRequested(post_.id);
      ev->accept();
      return;
    default:
      break;
  }
  QWidget::keyPressEvent(ev);
}

void ViewerOverlay::wheelEvent(QWheelEvent *ev) {
  if (post_.isVideo() || !mediaStageRect().contains(ev->position())) {
    QWidget::wheelEvent(ev);
    return;
  }
  const int dy = ev->pixelDelta().y() != 0 ? ev->pixelDelta().y() : ev->angleDelta().y();
  if (dy != 0) {
    const double factor = std::exp(dy * 0.0025);
    setZoom(zoom_ * factor, ev->position());
    ev->accept();
  }
}

void ViewerOverlay::mousePressEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton) return;
  // Fix UX bug #16: top 40px strip drags the window even while Viewer is open!
  if (ev->position().y() < 40.0) {
    pressedOnSelf_ = false;
    Platform::startWindowDrag(window());
    return;
  }
  pressedOnSelf_ = true;
  pressPos_ = ev->position();
  lastDragPos_ = pressPos_;
  dragMoved_ = false;
  if (zoom_ > kZoomEpsilon && mediaStageRect().contains(pressPos_)) {
    dragging_ = true;
    setCursor(Qt::ClosedHandCursor);
  }
}

void ViewerOverlay::mouseMoveEvent(QMouseEvent *ev) {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (open_ && post_.isVideo()) revealVideoControls();
#endif
  if (!dragging_) return;
  const QPointF delta = ev->position() - lastDragPos_;
  lastDragPos_ = ev->position();
  if (std::abs(ev->position().x() - pressPos_.x()) + std::abs(ev->position().y() - pressPos_.y()) > 3.0) {
    dragMoved_ = true;
  }
  pan_ += delta;
  clampPan();
  update();
}

void ViewerOverlay::mouseReleaseEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton) return;
  const bool wasPressedOnSelf = pressedOnSelf_;
  const bool wasDragging = dragging_;
  pressedOnSelf_ = false;
  dragging_ = false;
  setCursor(zoom_ > kZoomEpsilon ? Qt::OpenHandCursor : Qt::ArrowCursor);
  if (!wasPressedOnSelf || ev->position().y() < 40.0) return;

  // Fix UX bug #18: clicking a zoomed-in image does NOT accidentally close the viewer!
  if (!wasDragging && !dragMoved_ && zoom_ <= kZoomEpsilon) {
    if (post_.isVideo() && mediaStageRect().contains(ev->position())) {
      startVideoPlayback();
      return;
    }
    // A click beside the image closes at once; a click on it waits for a possible double-click (zoom).
    const QImage shown = currentDisplayImage();
    const bool onImage = !post_.isVideo() && !shown.isNull() && fitImageRect(shown.size()).contains(ev->position());
    if (onImage) clickCloseTimer_.start();
    else closeViewer();
  }
}

void ViewerOverlay::mouseDoubleClickEvent(QMouseEvent *ev) {
  if (ev->button() != Qt::LeftButton) return;
  if (ev->position().y() < 40.0) {
    Platform::titleBarDoubleClick(window());
    return;
  }
  if (!post_.isVideo() && mediaStageRect().contains(ev->position())) {
    clickCloseTimer_.stop();
    setZoom(zoom_ > kZoomEpsilon ? 1.0 : 2.5, ev->position());
    ev->accept();
  }
}

bool ViewerOverlay::focusNextPrevChild(bool next) {
  if (!open_) return QWidget::focusNextPrevChild(next);
  QVector<QWidget *> items;
  for (QWidget *w : findChildren<QWidget *>()) {
    if (!w->isVisibleTo(this) || !w->isEnabled()) continue;
    if ((w->focusPolicy() & Qt::TabFocus) == 0 && (w->focusPolicy() & Qt::StrongFocus) != Qt::StrongFocus) continue;
    if (qobject_cast<QScrollArea *>(w)) continue;
    items.push_back(w);
  }
  if (items.isEmpty()) {
    setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
    return true;
  }
  QWidget *cur = window() ? window()->focusWidget() : QApplication::focusWidget();
  int idx = items.indexOf(cur);
  if (idx < 0) idx = next ? 0 : (items.size() - 1);
  else idx = (idx + (next ? 1 : -1) + items.size()) % items.size();
  QWidget *target = items[idx];
  target->setFocus(next ? Qt::TabFocusReason : Qt::BacktabFocusReason);
  if (sideScroll_ && sideScroll_->widget() && sideScroll_->widget()->isAncestorOf(target)) {
    sideScroll_->ensureWidgetVisible(target, 0, 8);
  }
  return true;
}

bool ViewerOverlay::eventFilter(QObject *obj, QEvent *ev) {
#ifdef LIBFURRY_HAS_MULTIMEDIA
  if (obj == videoBar_) {
    if (ev->type() == QEvent::Enter || ev->type() == QEvent::MouseMove) {
      videoControlsIdleTimer_.stop();
    } else if (ev->type() == QEvent::Leave) {
      if (videoPlaying_ && !videoBar_->isScrubbing() && !videoBuffering_ && !videoLoading_) {
        videoControlsIdleTimer_.start();
      }
    } else if (ev->type() == QEvent::MouseButtonPress || ev->type() == QEvent::MouseButtonRelease ||
               ev->type() == QEvent::MouseButtonDblClick) {
      if (ev->type() == QEvent::MouseButtonPress) clickCloseTimer_.stop();
      ev->accept();
      return true;
    }
  }
#endif
  if ((obj == topBar_ || obj == sidePanel_) &&
      (ev->type() == QEvent::MouseButtonPress || ev->type() == QEvent::MouseButtonRelease ||
       ev->type() == QEvent::MouseButtonDblClick)) {
    if (ev->type() == QEvent::MouseButtonPress) clickCloseTimer_.stop();
    ev->accept();
    return true;
  }
  if (ev->type() == QEvent::KeyPress) {
    auto *ke = static_cast<QKeyEvent *>(ev);
    if (obj == sideScroll_) {
      if ((ke->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
        if (ke->key() == Qt::Key_Left) {
          if (canPrev_) emit moveRequested(-1);
          ke->accept();
          return true;
        }
        if (ke->key() == Qt::Key_Right) {
          if (canNext_) emit moveRequested(1);
          ke->accept();
          return true;
        }
      }
    } else if (auto *btn = qobject_cast<QPushButton *>(obj)) {
      if (ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) {
        if (!ke->isAutoRepeat()) btn->click();
        ke->accept();
        return true;
      }
      if ((ke->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
        if (ke->key() == Qt::Key_Left) {
          if (canPrev_) emit moveRequested(-1);
          ke->accept();
          return true;
        }
        if (ke->key() == Qt::Key_Right) {
          if (canNext_) emit moveRequested(1);
          ke->accept();
          return true;
        }
      }
    }
  }
  return QWidget::eventFilter(obj, ev);
}

}  // namespace libfurry
