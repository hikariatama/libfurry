#include "window.h"
#include "platform.h"
#include "theme.h"
#include "update.h"

#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QRegularExpression>
#include <QPainter>
#include <QPainterPath>
#include <QLineEdit>
#include <QPointer>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QShortcut>
#include <QVBoxLayout>
#include <QWindow>
#include <algorithm>
#include <cmath>

namespace libfurry {

namespace {

// `.suggestions`: near-opaque rounded sheet (radius 18) with a 1px inner highlight on top.
class SuggestionSheet : public QWidget {
public:
  using QWidget::QWidget;

protected:
  void paintEvent(QPaintEvent *) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const bool light = Theme::palette().light;
    QPainterPath path;
    path.addRoundedRect(QRectF(rect()), 18, 18);
    p.fillPath(path, light ? QColor(250, 248, 251, 247) : QColor(29, 28, 31, 250));
    p.setPen(QPen(light ? QColor(55, 44, 57, 30) : QColor(255, 255, 255, 18), 1));
    p.setBrush(Qt::NoBrush);
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 17.5, 17.5);
  }
};

// `.suggestions button`: 7px 12px padding, 13px name on the left, muted count (`small`) on the right.
class SuggestionDelegate : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;
  QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return {100, 29}; }
  void paint(QPainter *p, const QStyleOptionViewItem &opt, const QModelIndex &index) const override {
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);
    const auto &pal = Theme::palette();
    const bool active = opt.state & (QStyle::State_Selected | QStyle::State_MouseOver);
    if (active) {
      p->setPen(Qt::NoPen);
      p->setBrush(pal.light ? QColor(42, 30, 44, 19) : QColor(255, 255, 255, 20));
      p->drawRoundedRect(QRectF(opt.rect), 11, 11);
    }
    const QRect inner = opt.rect.adjusted(12, 0, -12, 0);
    const QString count = index.data(Qt::UserRole).toString();
    const QFont small = Theme::fontPx(10.8);
    const int countW = QFontMetrics(small).horizontalAdvance(count);
    p->setFont(small);
    p->setPen(pal.light ? QColor(0x77, 0x70, 0x79) : QColor(0x8d, 0x87, 0x8b));
    p->drawText(QRect(inner.right() - countW, inner.top(), countW, inner.height()), Qt::AlignVCenter | Qt::AlignRight, count);
    const QFont nameFont = Theme::fontPx(13);
    p->setFont(nameFont);
    p->setPen(pal.text);
    const int nameW = std::max(0, inner.width() - countW - 12);
    p->drawText(QRect(inner.left(), inner.top(), nameW, inner.height()), Qt::AlignVCenter | Qt::AlignLeft,
                QFontMetrics(nameFont).elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, nameW));
    p->restore();
  }
};

// Transparent 40px strip under the floating topbar that moves the window, like the
// Electron build's `-webkit-app-region: drag` strip. Wheel events still scroll the gallery.
class DragStrip : public QWidget {
public:
  DragStrip(QWidget *window, QWidget *wheelTarget, QWidget *parent)
      : QWidget(parent), window_(window), wheelTarget_(wheelTarget) {
    setAttribute(Qt::WA_TranslucentBackground);
  }

protected:
  void mousePressEvent(QMouseEvent *ev) override {
    if (ev->button() == Qt::LeftButton) Platform::startWindowDrag(window_);
    ev->accept();
  }
  void mouseDoubleClickEvent(QMouseEvent *ev) override {
    if (ev->button() == Qt::LeftButton) Platform::titleBarDoubleClick(window_);
    ev->accept();
  }
  void wheelEvent(QWheelEvent *ev) override {
    if (wheelTarget_ && wheelTarget_->isVisible()) QCoreApplication::sendEvent(wheelTarget_, ev);
  }

private:
  QWidget *window_;
  QWidget *wheelTarget_;
};

// Transparent edge/corner handle for frameless window resizing on Windows and Linux.
class ResizeGrip : public QWidget {
public:
  ResizeGrip(QWidget *window, Qt::Edges edges, Qt::CursorShape cursor, QWidget *parent)
      : QWidget(parent), window_(window), edges_(edges) {
    setAttribute(Qt::WA_TranslucentBackground);
    setCursor(cursor);
    setFocusPolicy(Qt::NoFocus);
  }

protected:
  void mousePressEvent(QMouseEvent *ev) override {
    if (ev->button() == Qt::LeftButton && window_ && window_->windowHandle() &&
        !window_->isMaximized() && !window_->isFullScreen()) {
      window_->windowHandle()->startSystemResize(edges_);
      ev->accept();
      return;
    }
    QWidget::mousePressEvent(ev);
  }

private:
  QWidget *window_;
  Qt::Edges edges_;
};

void destroyPopover(QPointer<Popover> &slot) {
  if (Popover *p = slot.data()) {
    slot = nullptr;
    p->hide();
    p->deleteLater();
  }
}

}  // namespace

MainWindow::MainWindow(const QString &profileDir, const NetworkPolicy &netPolicy,
                       CredentialStore::Backend credBackend, QWidget *parent)
    : QMainWindow(parent),
      profileDir_(profileDir),
      credStore_(profileDir, credBackend),
      cache_(profileDir, [this]() { return protectedSnapshotKeys(); }),
      api_(&cache_, this),
      downloads_(&api_, [this]() -> QString {
        if (!profile_) return {};
        return QStringLiteral("%1:%2").arg(credentialGeneration_).arg(profile_->id);
      }, this),
      thumbs_(192LL * 1024 * 1024, this) {
  setWindowTitle(QStringLiteral("libfurry"));
  // Same initial and minimum window size as the Electron build.
  resize(1500, 940);
  setMinimumSize(580, 440);
  // Content runs under the transparent macOS title bar; the topbar pill leaves room for the traffic lights.
  setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);

  QDir().mkpath(profileDir_);
  cleanupOrphanProfileTemps(profileDir_);
  cache_.cleanupOrphanTemps();

  api_.setNetworkPolicy(netPolicy);
  thumbs_.setNetworkPolicy(netPolicy);
  thumbs_.setDiskCacheDir(QDir(profileDir_).filePath(QStringLiteral("thumb-cache")));
  persistencePool_.setMaxThreadCount(1);

  // Recover persisted state with corrupt-file preservation
  {
    auto res = loadSettings(profileDir_);
    settings_ = std::move(res.value);
    settingsWritable_ = res.writable;
    if (!res.issue.isEmpty()) storageIssues_.push_back(res.issue);
  }
  {
    auto res = loadUiPreferences(profileDir_);
    prefs_ = res.value;
    prefsWritable_ = res.writable;
    if (!res.issue.isEmpty()) storageIssues_.push_back(res.issue);
  }
  {
    auto res = loadDownloads(profileDir_);
    downloads_.setInitialJobs(std::move(res.value));
    downloadsWritable_ = res.writable;
    if (!res.issue.isEmpty()) storageIssues_.push_back(res.issue);
  }
  if (!settings_.downloadFolder.isEmpty()) {
    downloads_.cleanupOrphansAsync(settings_.downloadFolder);
  }

  std::optional<SearchSession> restoredSession;
  {
    auto res = loadSearchSession(profileDir_);
    restoredSession = std::move(res.value);
    sessionWritable_ = res.writable;
    if (!res.issue.isEmpty()) storageIssues_.push_back(res.issue);
  }

  setupUi();
  // The native window already exists here, and changing its style mask reports its old frame back.
  Platform::configureWindowChrome(this);
  resize(1500, 940);
  applyTheme();
  updateStorageBanner();
  updateDownloadPill();

  // Signed auto-updater (Room237 flow: Ed25519 manifest + detached helper with health check & rollback)
  updater_ = new Updater(profileDir_, netPolicy.apiBaseOverride.isValid(), this);
  updater_->setAutomatic(prefs_.autoUpdate);
  connect(updater_, &Updater::stateChanged, this, [this]() {
    if (activePanelName_ == QLatin1String("settings")) refreshOpenPanel();
  });
  connect(updater_, &Updater::message, this, [this](int, const QString &text) {
    toast_->showMessage(text, 4000);
  });
  connect(updater_, &Updater::available, this, [this](const QString &version) {
    updateBanner_->setProgress(-1.0);
    updateBanner_->showBanner(QStringLiteral("Update v%1 is available").arg(version), QStringLiteral("Install"),
                              [this]() { updater_->install(); }, true, true);
  });
  connect(updater_, &Updater::manualOnly, this, [this](const QString &reason, const QString &version) {
    updateBanner_->setProgress(-1.0);
    if (reason == QLatin1String("translocated")) {
      updateBanner_->showBanner(QStringLiteral("Move libfurry.app to Applications to auto-update"), {}, {}, false, true);
    } else {
      updateBanner_->showBanner(QStringLiteral("Update v%1 available").arg(version), QStringLiteral("Releases"),
                                []() {
                                  QDesktopServices::openUrl(
                                      QUrl(QStringLiteral("https://github.com/hikariatama/libfurry/releases/latest")));
                                },
                                true, true);
    }
  });
  connect(updater_, &Updater::downloading, this, [this]() {
    updateBanner_->showBanner(QStringLiteral("Downloading update… 0%"), QStringLiteral("Cancel"),
                              [this]() { updater_->cancel(); }, false, false);
    updateBanner_->setProgress(0.0);
  });
  connect(updater_, &Updater::progress, this, [this](double fraction) { updateBanner_->setProgress(fraction); });
  connect(updater_, &Updater::staging, this, [this]() {
    updateBanner_->showBanner(QStringLiteral("Installing update…"), {}, {}, false, false);
    updateBanner_->setProgress(1.0);
  });
  connect(updater_, &Updater::failed, this, [this](const QString &text) {
    updateBanner_->setProgress(-1.0);
    updateBanner_->showBanner(text, QStringLiteral("Retry"), [this]() { updater_->install(); }, true, true);
  });
  connect(updater_, &Updater::readyToRestart, this, [this]() {
    flushSettings(true);
    flushPreferences(true);
    flushSession(true);
    flushDownloads(true);
    QTimer::singleShot(0, qApp, &QCoreApplication::quit);
  });
  updater_->markHealthyIfUpdating();
  updater_->start();

  // Coalesced persistence timers
  connect(qApp, &QCoreApplication::aboutToQuit, this, [this]() {
    flushSettings(true);
    flushPreferences(true);
    flushSession(true);
    flushDownloads(true);
  });
  settingsSaveTimer_.setSingleShot(true);
  settingsSaveTimer_.setInterval(250);
  connect(&settingsSaveTimer_, &QTimer::timeout, this, [this]() { flushSettings(false); });

  sessionSaveTimer_.setSingleShot(true);
  sessionSaveTimer_.setInterval(500);
  connect(&sessionSaveTimer_, &QTimer::timeout, this, [this]() { flushSession(false); });

  downloadsSaveTimer_.setSingleShot(true);
  downloadsSaveTimer_.setInterval(1000);
  connect(&downloadsSaveTimer_, &QTimer::timeout, this, [this]() { flushDownloads(false); });

  cachePruneTimer_.setInterval(60 * 60 * 1000);
  connect(&cachePruneTimer_, &QTimer::timeout, this, [this]() {
    cache_.prune();
    thumbs_.pruneDiskCacheAsync();
  });
  cachePruneTimer_.start();
  QTimer::singleShot(15000, this, [this]() { thumbs_.pruneDiskCacheAsync(); });

  autocompleteTimer_.setSingleShot(true);
  autocompleteTimer_.setInterval(140);
  connect(&autocompleteTimer_, &QTimer::timeout, this, [this]() { requestAutocomplete(searchEdit_->text()); });

  blacklistSyncTimer_.setSingleShot(true);
  blacklistSyncTimer_.setInterval(450);
  connect(&blacklistSyncTimer_, &QTimer::timeout, this, &MainWindow::syncBlacklistToServer);

  detailDebounceTimer_.setSingleShot(true);
  detailDebounceTimer_.setInterval(120);
  connect(&detailDebounceTimer_, &QTimer::timeout, this, [this]() {
    if (pendingDetailPostId_ > 0) fetchPostDetail(pendingDetailPostId_, true);
  });

  accountRestoreTimer_.setSingleShot(true);
  accountRestoreTimer_.setInterval(3000);
  connect(&accountRestoreTimer_, &QTimer::timeout, this, &MainWindow::restoreAccountDeferred);

  connect(&downloads_, &DownloadManager::jobUpdated, this, [this](const DownloadJob &job) {
    updateDownloadPill();
    // Progress ticks update the open row in place; status changes rebuild the panel.
    if (activePanelName_ == QLatin1String("downloads") && !updateDownloadRow(activePopover_, job)) refreshOpenPanel();
    if (!job.isActive()) {
      downloadsDirty_ = true;
      flushDownloads(false);
    } else {
      scheduleDownloadsSave();
    }
  });

  connect(&downloads_, &DownloadManager::jobReactionApplied, this,
          [this](qint64 postId, qint64 rev, bool up, bool fav) {
            if (rev != accountRevision_) return;  // Ignore stale account revisions!
            applyLocalReaction(postId, up ? std::optional<int>(1) : std::nullopt,
                               fav ? std::optional<bool>(true) : std::nullopt);
          });

  // Restore saved session or launch initial order:hot search
  if (restoredSession.has_value() && !restoredSession->pages.isEmpty()) {
    committedSession_ = restoredSession;
    persistedSessionSnapshotKeys_.clear();
    for (const auto &sp : restoredSession->pages) {
      if (!sp.snapshotKey.isEmpty()) persistedSessionSnapshotKeys_.insert(sp.snapshotKey);
    }
    submittedQuery_ = restoredSession->query;
    draftQuery_ = restoredSession->draft;
    settings_.rating = restoredSession->rating;
    sessionAccountId_ = restoredSession->accountId;
    nextCursor_ = restoredSession->nextCursor;
    hasNextCursor_ = restoredSession->hasNextCursor;
    counts_ = restoredSession->counts;
    if (restoredSession->accountId.has_value()) {
      for (const auto &r : restoredSession->reactions) reactionOverrides_.insert(r.id, r);
    }

    pages_.clear();
    pages_.reserve(restoredSession->pages.size());
    for (const auto &sp : restoredSession->pages) {
      StoredPage page;
      page.cursor = sp.cursor;
      page.snapshotKey = sp.snapshotKey;
      page.items = sp.items;
      for (const auto &sl : sp.items) seenRawIds_.insert(sl.id);
      pages_.push_back(std::move(page));
    }
    searchEdit_->setText(draftQuery_ == QLatin1String("order:hot") ? QString() : draftQuery_);
    searchExpanded_ = !searchEdit_->text().isEmpty();
    gallery_->setLoading(false);
    rebuildFlatSlotsAndSyncGallery(false);
    if (restoredSession->anchor.valid) gallery_->restoreAnchor(restoredSession->anchor);
    updateTopbarChrome();
    restoreAccountDeferred();
  } else {
    accountRestoreTimer_.start();
    startSearch(QString(), false, false);
  }
}

MainWindow::~MainWindow() {
  Theme::setBackdropPainter({});
  persistencePool_.waitForDone();
  // Members are destroyed before the child widgets and in reverse order; no late download or API
  // signal may reach this window while that happens.
  disconnect(&downloads_, nullptr, this, nullptr);
  disconnect(&api_, nullptr, this, nullptr);
  disconnect(&thumbs_, nullptr, nullptr, nullptr);
}

void MainWindow::setupUi() {
  auto *central = new QWidget(this);
  central->setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
  setCentralWidget(central);
  // Overlays are positioned from the central widget's own size, after QMainWindow has laid it out.
  central->installEventFilter(this);

  // Full-viewport gallery
  gallery_ = new GalleryView(&thumbs_, central);
  gallery_->setGridStyle(settings_.gridStyle);
  gallery_->setRequestedColumns(settings_.columns);
  connect(gallery_, &GalleryView::postActivated, this, &MainWindow::openViewerForPost);
  connect(gallery_, &GalleryView::pageRetryRequested, this, &MainWindow::restoreEvictedPage);
  connect(gallery_, &GalleryView::visibleRangeChanged, this, &MainWindow::onGalleryVisibleRange);
  connect(gallery_, &GalleryView::nextRetryTriggered, this, [this]() {
    consecutiveEmptyPages_ = 0;
    loadNextPage();
  });
  connect(gallery_, &GalleryView::emptyActionTriggered, this, [this]() {
    if (!searchError_.isEmpty()) {
      startSearch(draftQuery_, true, false);
    } else if (!nextPageError_.isEmpty() && hasNextCursor_) {
      consecutiveEmptyPages_ = 0;
      loadNextPage();
    } else if (counts_.blacklisted > 0 && (counts_.reacted == 0 || !hasNextCursor_)) {
      togglePanel(QStringLiteral("blacklist"), QStringLiteral("toolbar"));
    } else if (hasNextCursor_) {
      consecutiveEmptyPages_ = 0;
      loadNextPage();
    } else {
      startSearch(draftQuery_, true, false);
    }
  });
  connect(gallery_, &GalleryView::effectiveColumnsChanged, this, [this](int eff) {
    colSlider_->setEffectiveMax(eff);
    colLabel_->setText(eff < settings_.columns ? QStringLiteral("%1/%2").arg(eff).arg(settings_.columns)
                                               : QString::number(settings_.columns));
  });

  // Topbar: Left Search Pill
  searchPill_ = new GlassPill(11.0, central);
  searchPillLayout_ = new QHBoxLayout(searchPill_);
  // `.search-pill`: 80px left padding clears macOS traffic lights; compact 9px on Windows/Linux.
  const int leftPad = Platform::isMacTrafficLightInsetNeeded() ? 80 : 9;
  searchPillLayout_->setContentsMargins(leftPad, 2, 4, 2);
  searchPillLayout_->setSpacing(0);
  auto *spLayout = searchPillLayout_;

  logoLabel_ = new QLabel(searchPill_);
  logoLabel_->setFixedSize(52, 16);
  logoLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);

  searchTriggerBtn_ = new IconButton(QStringLiteral("search"), 28, 16, searchPill_);
  searchTriggerBtn_->setToolTip(QStringLiteral("Search tags (%1 / /)").arg(Platform::shortcutLabel(QStringLiteral("L"))));
  connect(searchTriggerBtn_, &QAbstractButton::clicked, this, [this]() {
    if (searchEdit_->hasFocus()) {
      hideSuggestions();
      startSearch(searchEdit_->text(), false, true);
      searchEdit_->clearFocus();
      gallery_->setFocus();
    } else {
      searchExpanded_ = true;
      updateTopbarChrome();
      searchEdit_->setFocus();
      searchEdit_->selectAll();
    }
  });

  searchEdit_ = new QLineEdit(searchPill_);
  searchEdit_->setPlaceholderText(QStringLiteral("Search tags"));
  searchEdit_->setFrame(false);
  searchEdit_->setFixedHeight(26);
  searchEdit_->installEventFilter(this);
  connect(searchEdit_, &QLineEdit::textEdited, this, [this](const QString &txt) {
    draftQuery_ = txt;
    suggestionsList_->setCurrentRow(-1);
    updateTopbarChrome();
    const int pos = searchEdit_->cursorPosition();
    if (pos == 0 || txt.at(pos - 1).isSpace()) {
      hideSuggestions();
      return;
    }
    autocompleteTimer_.start();
  });
  connect(searchEdit_, &QLineEdit::returnPressed, this, [this]() {
    if (suggestionsBox_->isVisible() && suggestionsList_->currentRow() >= 0) {
      applySuggestion(suggestions_[suggestionsList_->currentRow()].name);
      return;
    }
    hideSuggestions();
    startSearch(searchEdit_->text(), false, true);
    searchEdit_->clearFocus();
    gallery_->setFocus();
  });

  clearSearchBtn_ = new IconButton(QStringLiteral("close"), 24, 12, searchPill_);
  clearSearchBtn_->setToolTip(QStringLiteral("Clear search"));
  clearSearchBtn_->setSubtle(true);
  connect(clearSearchBtn_, &QAbstractButton::clicked, this, [this]() {
    // Fix UX bug #22: clearing does NOT silently wipe the active search on blur unless user submits!
    searchEdit_->clear();
    draftQuery_.clear();
    hideSuggestions();
    updateTopbarChrome();
    searchEdit_->setFocus();
  });

  // `.bar-separator`: 1x16 line with 5px margins, collapsed entirely while the search is closed.
  auto *barSepWrap = new QWidget(searchPill_);
  auto *barSepLayout = new QHBoxLayout(barSepWrap);
  barSepLayout->setContentsMargins(5, 0, 5, 0);
  barSep_ = new QWidget(barSepWrap);
  barSep_->setFixedSize(1, 16);
  barSepLayout->addWidget(barSep_);

  blacklistBtn_ = new IconButton(QStringLiteral("blacklist"), 28, 16, searchPill_);
  blacklistBtn_->setToolTip(QStringLiteral("Blacklist (%1)").arg(Platform::shortcutLabel(QStringLiteral("B"))));
  connect(blacklistBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("blacklist"), QStringLiteral("toolbar")); });

  historyBtn_ = new IconButton(QStringLiteral("history"), 28, 16, searchPill_);
  historyBtn_->setToolTip(QStringLiteral("History"));
  connect(historyBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("history"), QStringLiteral("toolbar")); });

  ratingBtn_ = new IconButton(QStringLiteral("filter"), 28, 16, searchPill_);
  ratingBtn_->setToolTip(QStringLiteral("Rating filter"));
  connect(ratingBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("filter"), QStringLiteral("toolbar")); });

  refreshBtn_ = new IconButton(QStringLiteral("refresh"), 28, 16, searchPill_);
  refreshBtn_->setToolTip(QStringLiteral("Refresh (%1)").arg(Platform::shortcutLabel(QStringLiteral("R"))));
  connect(refreshBtn_, &QAbstractButton::clicked, this, [this]() { startSearch(draftQuery_, true, false); });

  menuBtn_ = new IconButton(QStringLiteral("more"), 28, 16, searchPill_);
  menuBtn_->setToolTip(QStringLiteral("Menu"));
  connect(menuBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("menu"), QStringLiteral("menu")); });

  spLayout->addWidget(logoLabel_);
  spLayout->addSpacing(4);
  spLayout->addWidget(searchTriggerBtn_);
  spLayout->addWidget(searchEdit_);
  spLayout->addWidget(clearSearchBtn_);
  spLayout->addWidget(barSepWrap);
  spLayout->addWidget(blacklistBtn_);
  spLayout->addWidget(historyBtn_);
  spLayout->addWidget(ratingBtn_);
  spLayout->addWidget(refreshBtn_);
  spLayout->addWidget(menuBtn_);

  // Topbar: Right Grid Pill
  gridPill_ = new GlassPill(11.0, central);
  auto *gpLayout = new QHBoxLayout(gridPill_);
  // `.grid-pill`: 2px 8px 2px 7px padding, 5px gap, at least 224px wide.
  gpLayout->setContentsMargins(7, 2, 8, 2);
  gpLayout->setSpacing(5);

  gridStyleBtn_ = new IconButton(settings_.gridStyle == GridStyle::Square ? QStringLiteral("gridSquare") : QStringLiteral("gridOriginal"),
                                 28, 16, gridPill_);
  gridStyleBtn_->setToolTip(QStringLiteral("Switch grid layout (Apple / Masonry / Square)"));
  connect(gridStyleBtn_, &QAbstractButton::clicked, this, [this]() {
    GridStyle next = GridStyle::Apple;
    if (settings_.gridStyle == GridStyle::Apple) next = GridStyle::Masonry;
    else if (settings_.gridStyle == GridStyle::Masonry) next = GridStyle::Square;
    settings_.gridStyle = next;
    gallery_->setGridStyle(next);
    gridStyleBtn_->setIconName(next == GridStyle::Square ? QStringLiteral("gridSquare") : QStringLiteral("gridOriginal"));
    const QString label = next == GridStyle::Apple ? QStringLiteral("Original aspect")
                                                   : (next == GridStyle::Masonry ? QStringLiteral("Masonry") : QStringLiteral("Square"));
    toast_->showMessage(QStringLiteral("Layout: ") + label, 1600);
    scheduleSettingsSave();
  });

  colSlider_ = new ColumnSlider(kMinColumns, kMaxColumns, gridPill_);
  colSlider_->setValue(settings_.columns);
  colSlider_->setFixedWidth(154);
  connect(colSlider_, &ColumnSlider::valueChanged, this, [this](int val) {
    settings_.columns = val;
    gallery_->setRequestedColumns(val);
    const int eff = gallery_->effectiveColumns();
    colSlider_->setEffectiveMax(eff);
    colLabel_->setText(eff < val ? QStringLiteral("%1/%2").arg(eff).arg(val) : QString::number(val));
    scheduleSettingsSave();
  });

  colLabel_ = new QLabel(QString::number(settings_.columns), gridPill_);
  colLabel_->setFont(Theme::font(12));
  colLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  colLabel_->setMinimumWidth(18);

  gpLayout->addWidget(gridStyleBtn_);
  gpLayout->addWidget(colSlider_);
  gpLayout->addWidget(colLabel_);

  // Autocomplete dropdown
  suggestionsBox_ = new SuggestionSheet(central);
  suggestionsBox_->setFocusPolicy(Qt::NoFocus);
  suggestionsBox_->hide();
  auto *sugLayout = new QVBoxLayout(suggestionsBox_);
  sugLayout->setContentsMargins(6, 6, 6, 6);
  suggestionsList_ = new QListWidget(suggestionsBox_);
  suggestionsList_->setFocusPolicy(Qt::NoFocus);
  suggestionsList_->setFrameShape(QFrame::NoFrame);
  suggestionsList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  suggestionsList_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  suggestionsList_->setItemDelegate(new SuggestionDelegate(suggestionsList_));
  suggestionsList_->setMouseTracking(true);
  suggestionsList_->setUniformItemSizes(true);
  connect(suggestionsList_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
    const int row = suggestionsList_->row(item);
    if (row >= 0 && row < suggestions_.size()) applySuggestion(suggestions_[row].name);
  });
  sugLayout->addWidget(suggestionsList_);

  // Footer Bar (hidden automatically while Viewer is open — fixes UX bug #15!)
  footerBar_ = new QWidget(central);
  footerBar_->setAttribute(Qt::WA_TranslucentBackground);
  auto *fLayout = new QHBoxLayout(footerBar_);
  fLayout->setContentsMargins(0, 0, 0, 0);
  fLayout->setSpacing(0);

  // `.shortcut-strip`: 439px wide (shrinks with the window), 0 6px padding, hints spread evenly.
  shortcutStrip_ = new GlassPill(11.0, footerBar_);
  shortcutStrip_->setFixedHeight(34);
  auto *ssLayout = new QHBoxLayout(shortcutStrip_);
  ssLayout->setContentsMargins(6, 0, 6, 0);
  ssLayout->setSpacing(3);
  auto addHint = [&](const QString &key, const QString &label) {
    auto *hint = new ShortcutHint(key, label, false, shortcutStrip_);
    if (!ssLayout->isEmpty()) ssLayout->addStretch(1);
    ssLayout->addWidget(hint);
    return hint;
  };
  addHint(Platform::shortcutLabel(QStringLiteral("S")), QStringLiteral("All"))
      ->setToolTip(QStringLiteral("Download + upvote + favorite"));
  addHint(Platform::shortcutLabel(QStringLiteral("U")), QStringLiteral("Upvote"));
  favoriteHint_ = addHint(Platform::shortcutLabel(QStringLiteral("F")), QStringLiteral("Favorite"));
  addHint(Platform::shortcutLabel(QStringLiteral("D")), QStringLiteral("Download"));
  keysBtn_ = new ShortcutHint(Platform::shortcutLabel(QStringLiteral("/")), QStringLiteral("Keys"), true, shortcutStrip_);
  keysBtn_->setToolTip(QStringLiteral("Keyboard shortcuts"));
  ssLayout->addStretch(1);
  ssLayout->addWidget(keysBtn_);
  connect(keysBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("shortcuts"), QStringLiteral("footer")); });

  // Storage Issue Banner — placed BESIDE shortcut strip (fixes UX bug #14 overlap!)
  storageIssueBtn_ = new PillButton(QStringLiteral("Local data"), PillButton::Danger, footerBar_);
  storageIssueBtn_->setIconName(QStringLiteral("info"), 15);
  storageIssueBtn_->setFixedHeight(34);
  storageIssueBtn_->hide();
  connect(storageIssueBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("settings"), QStringLiteral("footer")); });

  toTopBtn_ = new PillButton(QStringLiteral("To the top"), PillButton::Glass, footerBar_);
  toTopBtn_->setIconName(QStringLiteral("back"), 16, 90.0);
  toTopBtn_->setFont(Theme::font(12));
  toTopBtn_->setFixedHeight(34);
  toTopBtn_->setMinimumWidth(98);
  toTopBtn_->setToolTip(QStringLiteral("Scroll to top"));
  connect(toTopBtn_, &QAbstractButton::clicked, this, [this]() {
    closeAllPanels();
    if (viewer_->isOpen()) viewer_->closeViewer();
    gallery_->scrollToTop();
  });

  downloadStatusBtn_ = new PillButton(QStringLiteral("Downloads"), PillButton::Glass, footerBar_);
  downloadStatusBtn_->setIconName(QStringLiteral("download"), 16);
  downloadStatusBtn_->setFont(Theme::font(12));
  downloadStatusBtn_->setFixedHeight(34);
  downloadStatusBtn_->setMinimumWidth(98);
  connect(downloadStatusBtn_, &QAbstractButton::clicked, this, [this]() { togglePanel(QStringLiteral("downloads"), QStringLiteral("status")); });

  // `.gallery-footer`: strip on the left, 8px gap, then the status pills 5px apart on the right.
  fLayout->addWidget(shortcutStrip_);
  fLayout->addSpacing(8);
  fLayout->addWidget(storageIssueBtn_);
  fLayout->addStretch(1);
  fLayout->addWidget(toTopBtn_);
  fLayout->addSpacing(5);
  fLayout->addWidget(downloadStatusBtn_);

  // Viewer Overlay
  viewer_ = new ViewerOverlay(central);
  viewer_->setNetworkPolicy(api_.networkPolicy());
  connect(viewer_, &ViewerOverlay::closed, this, [this]() {
    detailDebounceTimer_.stop();
    pendingDetailPostId_ = 0;
    if (detailToken_) {
      detailToken_->cancel();
      detailToken_.reset();
      api_.abortActiveIfStale();
    }
    if ((activePopover_ && activePopover_->parentWidget() == viewer_) || (menuPopover_ && menuPopover_->parentWidget() == viewer_)) {
      closeAllPanels();
    }
    footerBar_->show();
    if (pendingBlacklistRebuild_) {
      pendingBlacklistRebuild_ = false;
      rebuildPagesForBlacklist();
    }
    gallery_->setFocus();
  });
  connect(viewer_, &ViewerOverlay::moveRequested, this, &MainWindow::moveViewer);
  connect(viewer_, &ViewerOverlay::searchRequested, this, [this](const QString &q) {
    viewer_->closeViewer();
    searchEdit_->setText(q);
    draftQuery_ = q;
    searchExpanded_ = true;
    updateTopbarChrome();
    startSearch(q, false, true);
  });
  connect(viewer_, &ViewerOverlay::upvoteRequested, this, &MainWindow::performUpvote);
  connect(viewer_, &ViewerOverlay::favoriteRequested, this, &MainWindow::performFavorite);
  connect(viewer_, &ViewerOverlay::downloadRequested, this, &MainWindow::performDownload);
  connect(viewer_, &ViewerOverlay::copyLinkRequested, this, [this](qint64 postId) {
    QApplication::clipboard()->setText(QStringLiteral("https://e621.net/posts/%1").arg(postId));
    toast_->showMessage(QStringLiteral("Link copied"));
  });
  connect(viewer_, &ViewerOverlay::openBrowserRequested, this, [](qint64 postId) {
    Platform::openExternalPostUrl(postId);
  });
  connect(viewer_, &ViewerOverlay::copyTextRequested, this, [this](const QString &text) {
    QApplication::clipboard()->setText(text);
    toast_->showMessage(QStringLiteral("Copied to clipboard"));
  });
  connect(viewer_, &ViewerOverlay::detailRetryRequested, this, [this](qint64 postId) { fetchPostDetail(postId, true); });
  connect(viewer_, &ViewerOverlay::signInRequested, this, [this]() {
    viewer_->closeViewer();
    togglePanel(QStringLiteral("account"), QStringLiteral("menu"));
  });
  connect(viewer_, &ViewerOverlay::accountRefreshRequested, this, [this]() {
    accountRefreshPending_ = false;
    startSearch(draftQuery_, true, false);
  });
  connect(viewer_, &ViewerOverlay::blacklistToggleRequested, this, [this](const QString &tag) {
    if (!profile_) return;
    QVector<BlacklistRule> next = blacklist_;
    int found = -1;
    for (int i = 0; i < next.size(); ++i) {
      if (next[i].text.compare(tag, Qt::CaseInsensitive) == 0) { found = i; break; }
    }
    if (found >= 0) next[found].enabled = !next[found].enabled;
    else next.push_back({tag, true});
    mutateBlacklist(next);
  });

  // Glass pills blur the gallery under them, like `backdrop-filter: blur(20px)` in the Electron build.
  Theme::setBackdropPainter([this](QPainter &p, const QRect &windowRect) {
    if (!gallery_ || !gallery_->isVisible() || (viewer_ && viewer_->isOpen())) return false;
    const QPoint origin = gallery_->viewport()->mapTo(this, QPoint(0, 0));
    p.translate(origin);
    gallery_->paintBackdrop(p, windowRect.translated(-origin));
    return true;
  });

  dragStrip_ = new DragStrip(this, gallery_->viewport(), central);
  // Above the gallery, below the topbar pills; the viewer (stacked above) handles its own top drag area.
  dragStrip_->stackUnder(searchPill_);

  // Non-macOS window controls (Windows right-side / Linux OS-preferred left or right), stacked above ViewerOverlay.
  const auto wcSpec = Platform::windowControlsSpec();
  if (wcSpec.side != Platform::WindowControlsSide::None && !wcSpec.buttons.isEmpty()) {
    windowControlsPill_ = new WindowControlsPill(wcSpec.buttons, central);
    connect(windowControlsPill_, &WindowControlsPill::minimizeRequested, this, &QWidget::showMinimized);
    connect(windowControlsPill_, &WindowControlsPill::maximizeRequested, this, [this]() {
      if (isMaximized()) showNormal();
      else showMaximized();
    });
    connect(windowControlsPill_, &WindowControlsPill::closeRequested, this, &QWidget::close);
    windowControlsPill_->raise();
  }
  if (wcSpec.frameless) {
    struct GripSpec { Qt::Edges edges; Qt::CursorShape cursor; };
    const GripSpec specs[] = {
        {Qt::LeftEdge, Qt::SizeHorCursor},
        {Qt::RightEdge, Qt::SizeHorCursor},
        {Qt::TopEdge, Qt::SizeVerCursor},
        {Qt::BottomEdge, Qt::SizeVerCursor},
        {Qt::TopEdge | Qt::LeftEdge, Qt::SizeFDiagCursor},
        {Qt::TopEdge | Qt::RightEdge, Qt::SizeBDiagCursor},
        {Qt::BottomEdge | Qt::LeftEdge, Qt::SizeBDiagCursor},
        {Qt::BottomEdge | Qt::RightEdge, Qt::SizeFDiagCursor},
    };
    resizeGrips_.reserve(8);
    for (const auto &gs : specs) {
      auto *grip = new ResizeGrip(this, gs.edges, gs.cursor, central);
      grip->raise();
      resizeGrips_.push_back(grip);
    }
  }

  // Toast Host & Update Banner
  toast_ = new ToastHost(central);
  updateBanner_ = new UpdateBanner(central);

  // Global Shortcuts (cross-platform Ctrl/Cmd!)
  auto bindKey = [&](const QKeySequence &seq, std::function<void()> fn) {
    auto *sc = new QShortcut(seq, this);
    sc->setContext(Qt::WindowShortcut);
    connect(sc, &QShortcut::activated, this, std::move(fn));
  };
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_L), [this]() {
    if (viewer_->isOpen()) viewer_->closeViewer();
    closeAllPanels();
    searchExpanded_ = true;
    updateTopbarChrome();
    searchEdit_->setFocus();
    searchEdit_->selectAll();
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_R), [this]() {
    if (qobject_cast<QLineEdit *>(focusWidget())) return;
    if (viewer_->isOpen()) viewer_->closeViewer();
    closeAllPanels();
    startSearch(draftQuery_, true, false);
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_B), [this]() {
    if (auto *le = qobject_cast<QLineEdit *>(focusWidget()); le && le != searchEdit_) return;
    togglePanel(QStringLiteral("blacklist"), QStringLiteral("toolbar"));
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_T), [this]() {
    if (auto *le = qobject_cast<QLineEdit *>(focusWidget()); le && le != searchEdit_) return;
    togglePanel(QStringLiteral("watchlist"), QStringLiteral("menu"));
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_Slash), [this]() {
    if (auto *le = qobject_cast<QLineEdit *>(focusWidget()); le && le != searchEdit_) return;
    togglePanel(QStringLiteral("shortcuts"), QStringLiteral("menu"));
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_D), [this]() {
    if (const qint64 pid = activeTargetPostId(); pid > 0) performDownload(pid, false);
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_S), [this]() {
    if (const qint64 pid = activeTargetPostId(); pid > 0) performDownload(pid, true);
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_U), [this]() {
    if (const qint64 pid = activeTargetPostId(); pid > 0) performUpvote(pid);
  });
  bindKey(QKeySequence(Qt::CTRL | Qt::Key_F), [this]() {
    if (const qint64 pid = activeTargetPostId(); pid > 0) {
      const Post *p = findLoadedPost(pid);
      performFavorite(pid, p ? !p->isFavorited : true);
    }
  });

  updateTopbarChrome();
  layoutOverlays();
  gallery_->setFocus();
}

void MainWindow::applyTheme() {
  Theme::setMode(settings_.theme);
  const auto &pal = Theme::palette();

  logoLabel_->setPixmap(Theme::logo(52, 16, pal.light, devicePixelRatioF()));
  searchEdit_->setStyleSheet(QStringLiteral(
                                 "QLineEdit { background: transparent; border: 0; margin-left: 3px; padding: 0 2px; color: %1; font-size: 12px; "
                                 "selection-background-color: %2; }")
                                 .arg(pal.text.name(), pal.accent.name()));
  QPalette ep = searchEdit_->palette();
  ep.setColor(QPalette::PlaceholderText, pal.placeholder);
  searchEdit_->setPalette(ep);

  barSep_->setStyleSheet(QStringLiteral("background: %1;").arg(pal.separator.name(QColor::HexArgb)));
  // `.grid-pill > span`: #bcb8bc (dark) / #777079 (light).
  colLabel_->setStyleSheet(QStringLiteral("color: %1; background: transparent;")
                               .arg(pal.light ? QStringLiteral("#777079") : QStringLiteral("#bcb8bc")));

  suggestionsList_->setStyleSheet(QStringLiteral("QListWidget { background: transparent; border: 0; outline: 0; }"));
  suggestionsBox_->update();

  for (QWidget *hint : shortcutStrip_->findChildren<ShortcutHint *>()) hint->update();
  gallery_->refreshTheme();
  viewer_->refreshTheme();
  update();
  if (!activePanelName_.isEmpty()) {
    const bool closing = (activePopover_ && activePopover_->isClosing()) ||
                         ((!activePopover_ || activePanelOrigin_ == QLatin1String("menu")) &&
                          menuPopover_ && menuPopover_->isClosing());
    if (!closing) {
      // Also rebuild menuPopover_ if a submenu is open so its colors update immediately.
      if (menuPopover_ && activePanelName_ != QLatin1String("menu")) {
        destroyPopover(menuPopover_);
      }
      refreshOpenPanel();
    }
  }
}

void MainWindow::updateTopbarChrome() {
  const bool hasQuery = !searchEdit_->text().isEmpty();
  const bool expanded = searchExpanded_ || hasQuery || searchEdit_->hasFocus();
  const bool narrow = width() <= 680;
  const bool veryNarrow = width() <= 520;
  const bool showSecondary = !narrow && (expanded || activePanelOrigin_ == QLatin1String("toolbar"));

  gridPill_->setVisible(!veryNarrow);
  colLabel_->setVisible(!narrow);
  colSlider_->setFixedWidth(width() <= 900 ? (narrow ? 64 : 88) : 154);
  gridPill_->setMinimumWidth(width() <= 900 ? 0 : 224);

  const bool full = (windowState() & Qt::WindowFullScreen) != 0;
  const auto wcSpec = Platform::windowControlsSpec();
  const bool showWc = windowControlsPill_ != nullptr && !full;
  const int wcW = showWc ? windowControlsPill_->sizeHint().width() : 0;
  const int wcReserve = showWc ? (wcW + 6) : 0;

  if (expanded) {
    // `--search-editor-width`: max(104, text + 40) at 12px, measured on the placeholder when empty.
    // The Electron editor also holds the 28px clear button, which sits beside the line edit here.
    const QFontMetrics fm(Theme::fontPx(12));
    const QString measured = hasQuery ? searchEdit_->text() : QStringLiteral("Search tags");
    const int editorW = std::max(104, int(std::ceil(fm.horizontalAdvance(measured))) + 40) - 28;
    const int gridReserve = veryNarrow ? 0 : (std::max(gridPill_->sizeHint().width(), gridPill_->minimumWidth()) + 15);
    const int maxPillW = std::max(180, width() - 10 - gridReserve - wcReserve);
    const int leftPad = searchPillLayout_ ? searchPillLayout_->contentsMargins().left()
                                          : ((!full && Platform::isMacTrafficLightInsetNeeded()) ? 80 : 9);
    // Exact fixed widths inside searchPill_: leftPad + logo(52) + gap(4) + trigger(28) + clear(24?) + sep(11)
    // + blacklist(28) + secondary(3*28?) + menu(28) + rightPad(4).
    const int fixedPillW = leftPad + 52 + 4 + 28 + (hasQuery ? 24 : 0) + 11 + 28 + (showSecondary ? 84 : 0) + 28 + 4;
    const int maxEditW = std::max(44, maxPillW - fixedPillW - 7);
    // +3 for the editor's `margin-left` (kept inside the line edit), +4 measured against Chromium's layout.
    searchEdit_->setFixedWidth(std::min(editorW, maxEditW) + 7);
    searchEdit_->show();
  } else {
    searchEdit_->hide();
  }
  Q_UNUSED(wcSpec);

  clearSearchBtn_->setVisible(expanded && hasQuery);
  barSep_->parentWidget()->setVisible(expanded);
  historyBtn_->setVisible(showSecondary);
  ratingBtn_->setVisible(showSecondary);
  refreshBtn_->setVisible(showSecondary);
  ratingBtn_->setActiveHighlight(false);
  if (settings_.rating == RatingFilter::All) {
    ratingBtn_->setGlyphPainter({});
    ratingBtn_->setToolTip(QStringLiteral("Rating: all"));
  } else {
    const RatingFilter r = settings_.rating;
    ratingBtn_->setGlyphPainter([r](QPainter &p, const QRectF &g) { paintRatingBadge(p, g.adjusted(0.5, 0.5, -0.5, -0.5), r); });
    ratingBtn_->setToolTip(QStringLiteral("Rating: %1").arg(r == RatingFilter::Safe ? QStringLiteral("Safe")
                                                            : r == RatingFilter::Questionable ? QStringLiteral("Questionable")
                                                                                              : QStringLiteral("Explicit")));
  }

  layoutOverlays();
}

void MainWindow::layoutOverlays() {
  const QWidget *c = centralWidget();
  if (!c) return;
  const int w = (c->width() > 100 || width() <= 100) ? c->width() : width();
  const int h = (c->height() > 100 || height() <= 100) ? c->height() : height();
  if (w <= 0 || h <= 0) return;

  gallery_->setGeometry(0, 0, w, h);
  viewer_->setGeometry(0, 0, w, h);
  if (dragStrip_) dragStrip_->setGeometry(0, 0, w, 40);

  const bool full = (windowState() & Qt::WindowFullScreen) != 0;
  const auto wcSpec = Platform::windowControlsSpec();
  const bool showWc = windowControlsPill_ != nullptr && !full;
  int wcW = 0;
  if (windowControlsPill_) {
    windowControlsPill_->setVisible(showWc);
    if (showWc) {
      windowControlsPill_->adjustSize();
      wcW = windowControlsPill_->sizeHint().width();
      const int wcX = (wcSpec.side == Platform::WindowControlsSide::Left) ? 5 : (w - wcW - 5);
      windowControlsPill_->setGeometry(wcX, 5, wcW, 34);
      windowControlsPill_->raise();
    }
  }
  const int leftStart = (showWc && wcSpec.side == Platform::WindowControlsSide::Left) ? (5 + wcW + 6) : 5;
  const int rightEdge = (showWc && wcSpec.side == Platform::WindowControlsSide::Right) ? (w - wcW - 5 - 6) : (w - 5);
  const int availTopW = std::max(180, rightEdge - leftStart);

  int gpW = 0;
  if (gridPill_->isVisible()) {
    gridPill_->adjustSize();
    gpW = std::max(gridPill_->sizeHint().width(), gridPill_->minimumWidth());
  }
  searchPill_->adjustSize();
  const int spW = std::min(searchPill_->sizeHint().width(), std::max(180, availTopW - (gridPill_->isVisible() ? gpW + 6 : 0)));
  searchPill_->setGeometry(leftStart, 5, spW, 34);

  if (gridPill_->isVisible()) {
    const int finalGpW = std::min(gpW, std::max(100, availTopW - spW - 6));
    gridPill_->setGeometry(rightEdge - finalGpW, 5, finalGpW, 34);
  }

  if (suggestionsBox_->isVisible()) {
    // `.suggestions`: 40px below the pill's top, min(380px, pill width) wide, at most 320px tall.
    const int sugW = std::min(380, searchPill_->width());
    const int sugH = std::min({320, h - 66, int(suggestions_.size()) * 29 + 12});
    suggestionsBox_->setGeometry(searchPill_->x(), searchPill_->y() + 40, sugW, sugH);
  }

  footerBar_->setGeometry(5, h - 39, std::max(100, w - 10), 34);
  // Electron media queries: the Favorite hint goes at <= 680px, every hint but "Keys" at <= 520px.
  const bool compactStrip = w <= 520;
  for (ShortcutHint *hint : shortcutStrip_->findChildren<ShortcutHint *>()) {
    if (hint->isCheckable() || hint->focusPolicy() != Qt::NoFocus) continue;
    hint->setVisible(!compactStrip && !(hint == favoriteHint_ && w <= 680));
  }
  int statusW = toTopBtn_->sizeHint().width() + 5 + std::max(98, downloadStatusBtn_->sizeHint().width()) + 8;
  if (storageIssueBtn_->isVisible()) statusW += storageIssueBtn_->sizeHint().width() + 8;
  const int minStripW = shortcutStrip_->minimumSizeHint().width();
#ifdef Q_OS_MACOS
  const int baseMaxStripW = 439;
#else
  const int baseMaxStripW = 545;
#endif
  const int maxStripW = std::max(minStripW, baseMaxStripW);
  const int stripW = compactStrip ? shortcutStrip_->sizeHint().width()
                                  : std::clamp(w - 10 - statusW, minStripW, maxStripW);
  shortcutStrip_->setFixedWidth(stripW);
  toast_->reposition();
  if (updateBanner_) updateBanner_->reposition();

  if (resizeGrips_.size() == 8) {
    const bool showGrips = !isMaximized() && !full;
    constexpr int kEdge = 5;
    constexpr int kCorner = 10;
    const QRect rects[8] = {
        QRect(0, kCorner, kEdge, std::max(0, h - 2 * kCorner)),
        QRect(w - kEdge, kCorner, kEdge, std::max(0, h - 2 * kCorner)),
        QRect(kCorner, 0, std::max(0, w - 2 * kCorner), kEdge),
        QRect(kCorner, h - kEdge, std::max(0, w - 2 * kCorner), kEdge),
        QRect(0, 0, kCorner, kCorner),
        QRect(w - kCorner, 0, kCorner, kCorner),
        QRect(0, h - kCorner, kCorner, kCorner),
        QRect(w - kCorner, h - kCorner, kCorner, kCorner),
    };
    for (int i = 0; i < 8; ++i) {
      resizeGrips_[i]->setVisible(showGrips);
      if (showGrips) {
        resizeGrips_[i]->setGeometry(rects[i]);
        resizeGrips_[i]->raise();
      }
    }
  }
  Platform::layoutWindowControls(this);
}

void MainWindow::updateDownloadPill() {
  const QString prevText = downloadStatusBtn_->text();
  int active = 0;
  double totalFrac = 0.0;
  qint64 totalBytes = 0;
  qint64 recBytes = 0;
  for (const auto &j : downloads_.jobs()) {
    if (j.isActive()) {
      ++active;
      totalFrac += j.fraction;
      totalBytes += j.totalBytes;
      recBytes += j.receivedBytes;
    }
  }
  if (active > 0) {
    if (totalBytes > 0) {
      downloadStatusBtn_->setText(QStringLiteral("%1 · %2%").arg(active).arg(int(std::round((totalFrac / active) * 100.0))));
    } else if (recBytes > 0) {
      downloadStatusBtn_->setText(QStringLiteral("%1 · %2 KiB").arg(active).arg(recBytes / 1024));
    } else {
      downloadStatusBtn_->setText(QStringLiteral("%1 · Waiting").arg(active));
    }
  } else if (!downloads_.jobs().isEmpty()) {
    const auto &last = downloads_.jobs().last();
    if (last.status == DownloadStatus::Complete) downloadStatusBtn_->setText(QStringLiteral("Downloaded"));
    else if (last.status == DownloadStatus::Failed) downloadStatusBtn_->setText(QStringLiteral("Download failed"));
    else if (last.status == DownloadStatus::Cancelled) downloadStatusBtn_->setText(QStringLiteral("Cancelled"));
    else downloadStatusBtn_->setText(QStringLiteral("Downloads"));
  } else {
    downloadStatusBtn_->setText(QStringLiteral("Downloads"));
  }
  if (downloadStatusBtn_->text() != prevText) layoutOverlays();
}

void MainWindow::updateStorageBanner() {
  storageIssueBtn_->setVisible(!storageIssues_.isEmpty());
}

// --- Search, Pagination & Resident Pages ---

QSet<QString> MainWindow::protectedSnapshotKeys() const {
  QSet<QString> keys = persistedSessionSnapshotKeys_;
  for (const auto &p : pages_) {
    if (!p.snapshotKey.isEmpty()) keys.insert(p.snapshotKey);
  }
  if (committedSession_) {
    for (const auto &p : committedSession_->pages) {
      if (!p.snapshotKey.isEmpty()) keys.insert(p.snapshotKey);
    }
  }
  return keys;
}

void MainWindow::startSearch(const QString &draftInput, bool refresh, bool pushHistory) {
  cancelWatchedRefresh();
  detailDebounceTimer_.stop();
  pendingDetailPostId_ = 0;
  if (detailToken_) {
    detailToken_->cancel();
    detailToken_.reset();
  }
  if (viewer_->isOpen()) viewer_->closeViewer();
  pendingBlacklistRebuild_ = false;
  const QString trimmedDraft = draftInput.trimmed();
  draftQuery_ = trimmedDraft;
  const QString effectiveQuery = composeSearchQuery(trimmedDraft, settings_.rating);
  submittedQuery_ = effectiveQuery;

  if (pushHistory && !trimmedDraft.isEmpty()) {
    settings_.history.removeAll(trimmedDraft);
    settings_.history.prepend(trimmedDraft);
    while (settings_.history.size() > 50) settings_.history.removeLast();
    scheduleSettingsSave();
  }

  const quint64 gen = ++searchGeneration_;
  const std::optional<qint64> reqAccountId = profile_ ? std::optional<qint64>(profile_->id) : std::nullopt;
  sessionAccountId_ = reqAccountId;
  loadingSearch_ = true;
  loadingNext_ = false;
  searchError_.clear();
  nextPageError_.clear();
  consecutiveEmptyPages_ = 0;
  lastVisiblePageFirst_ = 0;
  lastVisiblePageLast_ = 0;
  restoringPages_.clear();
  seenRawIds_.clear();
  pages_.clear();
  flatSlots_.clear();
  slotIndexById_.clear();
  counts_ = {};
  hasNextCursor_ = false;
  nextCursor_.clear();
  reactionOverrides_.clear();
  accountRefreshPending_ = false;
  thumbs_.clear();

  gallery_->setLoading(true);
  gallery_->setEmptyState({}, {});
  gallery_->setNextPageError({});
  gallery_->setSlots({}, submittedQuery_);

  api_.search(effectiveQuery, QString(), refresh, false,
              [this, gen, effectiveQuery, reqAccountId](std::optional<SearchPage> page, const QString &err) {
                if (gen != searchGeneration_) return;
                if (!accountRestoreStarted_ && !accountBusy_ && !profile_.has_value()) restoreAccountDeferred();
                loadingSearch_ = false;
                gallery_->setLoading(false);

                if (!page || !err.isEmpty()) {
                  searchError_ = err.isEmpty() ? QStringLiteral("Could not load posts") : err;
                  updateEmptyState();
                  return;
                }

                sessionAccountId_ = reqAccountId;
                if (profile_.has_value() && (!reqAccountId.has_value() || *reqAccountId != profile_->id)) {
                  accountRefreshPending_ = true;
                }

    auto filtered = filterSearchPosts(page->posts, compiledBlacklist_, effectiveQuery, &seenRawIds_);
    counts_.raw += filtered.rawCount;
    counts_.available += filtered.availableCount;
    counts_.blacklisted += filtered.blacklistedCount;
    counts_.reacted += filtered.reactedHiddenCount;

    StoredPage sp;
    sp.cursor = QString();
    sp.snapshotKey = page->snapshotKey;
    sp.items.reserve(filtered.visible.size());
    QVector<std::optional<Post>> loadedPosts;
    loadedPosts.reserve(filtered.visible.size());
    for (const Post &post : filtered.visible) {
      sp.items.push_back({post.id, post.ratio(), post.vote == 1 || post.isFavorited});
      loadedPosts.push_back(post);
    }
    sp.posts = std::move(loadedPosts);
    pages_.push_back(std::move(sp));

    const auto next = cursorAfter(effectiveQuery, QString(), page->posts);
    hasNextCursor_ = next.has_value();
    nextCursor_ = next.value_or(QString());

    rebuildFlatSlotsAndSyncGallery(false);
    gallery_->scrollToTop();
    committedSession_ = buildCurrentSession();
    scheduleSessionSave();

    // Auto-advance up to 4 empty filtered pages if results were filtered out
    if (flatSlots_.isEmpty() && hasNextCursor_ && consecutiveEmptyPages_ < 4) {
      ++consecutiveEmptyPages_;
      loadNextPage();
    } else {
      updateEmptyState();
    }
  });
}

void MainWindow::loadNextPage() {
  if (loadingSearch_ || loadingNext_ || !hasNextCursor_ || nextCursor_.isEmpty()) return;
  loadingNext_ = true;
  nextPageError_.clear();
  gallery_->setNextPageError({});

  const quint64 gen = searchGeneration_;
  const QString query = submittedQuery_;
  const QString cur = nextCursor_;

  api_.search(query, cur, false, false, [this, gen, query, cur](std::optional<SearchPage> page, const QString &err) {
    if (gen != searchGeneration_) return;
    loadingNext_ = false;
    if (!page || !err.isEmpty()) {
      nextPageError_ = err.isEmpty() ? QStringLiteral("Could not load next page") : err;
      gallery_->setNextPageError(nextPageError_);
      updateEmptyState();
      return;
    }

    auto filtered = filterSearchPosts(page->posts, compiledBlacklist_, query, &seenRawIds_);
    counts_.raw += filtered.rawCount;
    counts_.available += filtered.availableCount;
    counts_.blacklisted += filtered.blacklistedCount;
    counts_.reacted += filtered.reactedHiddenCount;

    if (filtered.visible.isEmpty()) ++consecutiveEmptyPages_;
    else consecutiveEmptyPages_ = 0;

    StoredPage sp;
    sp.cursor = cur;
    sp.snapshotKey = page->snapshotKey;
    QVector<std::optional<Post>> loadedPosts;
    for (const Post &post : filtered.visible) {
      sp.items.push_back({post.id, post.ratio(), post.vote == 1 || post.isFavorited});
      loadedPosts.push_back(post);
    }
    sp.posts = std::move(loadedPosts);
    pages_.push_back(std::move(sp));

    const auto next = cursorAfter(query, cur, page->posts);
    hasNextCursor_ = next.has_value();
    nextCursor_ = next.value_or(QString());

    pruneResidentPages(pages_, lastVisiblePageFirst_, lastVisiblePageLast_, 24, 3);
    rebuildFlatSlotsAndSyncGallery(false);
    if (viewer_->isOpen()) {
      const qint64 curId = viewer_->currentPostId();
      if (const Post *p = findLoadedPost(curId)) {
        const int idx = findSlotIndex(curId);
        viewer_->updatePostState(*p, idx > 0, idx + 1 < flatSlots_.size() || hasNextCursor_,
                                 profile_.has_value(), accountRefreshPending_);
      }
    }
    scheduleSessionSave();

    if (flatSlots_.isEmpty() && hasNextCursor_ && consecutiveEmptyPages_ < 4) {
      loadNextPage();
    } else {
      updateEmptyState();
    }
  });
}

void MainWindow::restoreEvictedPage(int pageIndex) {
  if (pageIndex < 0 || pageIndex >= pages_.size()) return;
  if (pages_[pageIndex].posts.has_value() || restoringPages_.contains(pageIndex)) return;
  restoringPages_.insert(pageIndex);
  pages_[pageIndex].restoreFailed = false;

  const quint64 gen = searchGeneration_;
  const QString snapKey = pages_[pageIndex].snapshotKey;
  const QString cur = pages_[pageIndex].cursor;
  const QString query = submittedQuery_;
  const QString acctHint = profile_ ? profile_->name : QString();

  api_.restorePage(snapKey, query, cur, acctHint, [this, gen, pageIndex, snapKey](std::optional<SearchPage> page, const QString &err) {
    if (gen != searchGeneration_ || pageIndex >= pages_.size() || pages_[pageIndex].snapshotKey != snapKey) return;
    restoringPages_.remove(pageIndex);

    if (!page || !err.isEmpty()) {
      pages_[pageIndex].restoreFailed = true;
      rebuildFlatSlotsAndSyncGallery(false);
      return;
    }

    QHash<qint64, Post> byId;
    byId.reserve(page->posts.size());
    for (Post p : page->posts) {
      if (auto it = reactionOverrides_.constFind(p.id); it != reactionOverrides_.constEnd()) {
        if (it->vote.has_value()) p.vote = *it->vote;
        if (it->isFavorited.has_value()) p.isFavorited = *it->isFavorited;
      }
      byId.insert(p.id, std::move(p));
    }

    QVector<std::optional<Post>> hydrated;
    hydrated.reserve(pages_[pageIndex].items.size());
    for (const auto &meta : pages_[pageIndex].items) {
      auto it = byId.constFind(meta.id);
      if (it != byId.constEnd()) hydrated.push_back(*it);
      else hydrated.push_back(std::nullopt);
    }
    pages_[pageIndex].posts.reset();
    pruneResidentPages(pages_, lastVisiblePageFirst_, lastVisiblePageLast_, 23, 3);
    pages_[pageIndex].posts = std::move(hydrated);
    pages_[pageIndex].restoreFailed = false;
    rebuildFlatSlotsAndSyncGallery(false);
  });
}

void MainWindow::rebuildFlatSlotsAndSyncGallery(bool preserveAnchor) {
  const ScrollAnchor anchor = preserveAnchor ? gallery_->captureAnchor() : ScrollAnchor{};
  flatSlots_.clear();
  slotIndexById_.clear();
  int total = 0;
  for (const auto &p : pages_) total += p.items.size();
  flatSlots_.reserve(total);
  slotIndexById_.reserve(total);

  for (int pi = 0; pi < pages_.size(); ++pi) {
    const StoredPage &page = pages_[pi];
    for (int si = 0; si < page.items.size(); ++si) {
      Slot s;
      s.id = page.items[si].id;
      s.ratio = page.items[si].ratio;
      s.reacted = page.items[si].reacted;
      s.pageIndex = pi;
      s.failed = page.restoreFailed;
      if (page.posts.has_value() && si < page.posts->size()) {
        s.post = (*page.posts)[si];
        s.unavailable = !s.post.has_value();
        if (s.post.has_value() && !bypassedBlacklist_.isEmpty()) {
          s.bypassedBlacklistRules = bypassedBlacklist_.matchingRules(*s.post);
        }
      }
      slotIndexById_.insert(s.id, flatSlots_.size());
      flatSlots_.push_back(std::move(s));
    }
  }
  gallery_->setSlots(flatSlots_, submittedQuery_);
  if (preserveAnchor && anchor.valid) gallery_->restoreAnchor(anchor);
  updateEmptyState();
}

void MainWindow::onGalleryVisibleRange(int firstIdx, int lastIdx, int effectiveCols) {
  if (flatSlots_.isEmpty()) return;
  const int f = std::clamp(firstIdx, 0, int(flatSlots_.size()) - 1);
  const int l = std::clamp(lastIdx, f, int(flatSlots_.size()) - 1);
  lastVisiblePageFirst_ = flatSlots_[f].pageIndex;
  lastVisiblePageLast_ = flatSlots_[l].pageIndex;

  // Hydrate visible pages + 1 neighbor page on each side
  const int lo = std::max(0, lastVisiblePageFirst_ - 1);
  const int hi = std::min(int(pages_.size()) - 1, lastVisiblePageLast_ + 1);
  for (int pi = lo; pi <= hi; ++pi) {
    if (!pages_[pi].posts.has_value() && !pages_[pi].restoreFailed) {
      restoreEvictedPage(pi);
    }
  }
  const int evicted = pruneResidentPages(pages_, lastVisiblePageFirst_, lastVisiblePageLast_, 24, 3);
  if (evicted > 0) {
    for (Slot &sl : flatSlots_) {
      if (sl.pageIndex >= 0 && sl.pageIndex < pages_.size() && !pages_[sl.pageIndex].posts.has_value()) {
        sl.post.reset();
        sl.unavailable = false;
      }
    }
    gallery_->updateSlotPosts(flatSlots_);
  }

  if (hasNextCursor_ && shouldLoadNextPage(l, flatSlots_.size(), effectiveCols, 24)) {
    if (consecutiveEmptyPages_ < 4) {
      loadNextPage();
    } else if (!flatSlots_.isEmpty() && nextPageError_.isEmpty()) {
      nextPageError_ = QStringLiteral("No matching posts on recent pages");
      gallery_->setNextPageError(nextPageError_);
    }
  }
  scheduleSessionSave();
}

void MainWindow::updateEmptyState() {
  if (!flatSlots_.isEmpty() || loadingSearch_) {
    gallery_->setEmptyState({}, {});
    return;
  }
  if (!searchError_.isEmpty()) {
    gallery_->setEmptyState(QStringLiteral("Could not load posts: ") + searchError_, QStringLiteral("Retry"));
  } else if (!nextPageError_.isEmpty()) {
    gallery_->setEmptyState(QStringLiteral("Could not load next page: ") + nextPageError_,
                            hasNextCursor_ ? QStringLiteral("Retry") : QString());
  } else if (counts_.blacklisted > 0 && counts_.reacted == 0) {
    gallery_->setEmptyState(QStringLiteral("Posts hidden by blacklist"), QStringLiteral("Blacklist"));
  } else if (counts_.reacted > 0 && counts_.blacklisted == 0) {
    gallery_->setEmptyState(QStringLiteral("Posts already upvoted or favorited"),
                            hasNextCursor_ ? QStringLiteral("Search further") : QString());
  } else if (counts_.blacklisted + counts_.reacted > 0) {
    gallery_->setEmptyState(QStringLiteral("All posts filtered out"),
                            hasNextCursor_ ? QStringLiteral("Search further") : QStringLiteral("Blacklist"));
  } else {
    gallery_->setEmptyState(QStringLiteral("No posts found"), QString());
  }
}

// --- Autocomplete ---

void MainWindow::requestAutocomplete(const QString &fullText) {
  if (focusWidget() != searchEdit_) {
    hideSuggestions();
    return;
  }
  const quint64 gen = ++autocompleteGen_;
  const int pos = searchEdit_->cursorPosition();
  const QString left = fullText.left(pos);
  const int spaceIdx = left.lastIndexOf(QLatin1Char(' '));
  QString token = (spaceIdx >= 0 ? left.mid(spaceIdx + 1) : left).trimmed();
  while (token.startsWith(QLatin1Char('-')) || token.startsWith(QLatin1Char('~'))) token.remove(0, 1);
  if (token.size() < 2 || token.contains(QLatin1Char(':'))) {
    hideSuggestions();
    return;
  }
  api_.autocomplete(token, [this, gen](QVector<TagSuggestion> items, const QString &err) {
    if (gen != autocompleteGen_) return;
    if (!err.isEmpty() || items.isEmpty() || focusWidget() != searchEdit_) {
      hideSuggestions();
      return;
    }
    showSuggestions(items);
  });
}

void MainWindow::showSuggestions(const QVector<TagSuggestion> &items) {
  suggestions_ = items;
  suggestionsList_->clear();
  for (const auto &t : items) {
    auto *item = new QListWidgetItem(t.name, suggestionsList_);
    item->setData(Qt::UserRole, QString::number(t.postCount));
  }
  suggestionsBox_->show();
  suggestionsBox_->raise();
  layoutOverlays();
}

void MainWindow::hideSuggestions() {
  autocompleteTimer_.stop();
  ++autocompleteGen_;
  api_.cancelAutocomplete();
  suggestions_.clear();
  suggestionsList_->clear();
  suggestionsBox_->hide();
}

void MainWindow::applySuggestion(const QString &tagName) {
  const QString full = searchEdit_->text();
  const int pos = std::clamp(searchEdit_->cursorPosition(), 0, int(full.size()));
  const int start = pos > 0 ? (full.lastIndexOf(QLatin1Char(' '), pos - 1) + 1) : 0;
  int end = full.indexOf(QLatin1Char(' '), pos);
  if (end < 0) end = full.size();
  end = std::max(end, start);
  QString prefix;
  for (int i = start; i < end && (full[i] == QLatin1Char('-') || full[i] == QLatin1Char('~')); ++i) {
    prefix.append(full[i]);
  }
  const QString replaced = full.left(start) + prefix + tagName + QLatin1Char(' ') + full.mid(end).trimmed();
  searchEdit_->setText(replaced);
  searchEdit_->setCursorPosition(start + prefix.size() + tagName.size() + 1);
  draftQuery_ = replaced;
  hideSuggestions();
  updateTopbarChrome();
  searchEdit_->setFocus();
}

// --- Viewer & Post Actions ---

const Post *MainWindow::findLoadedPost(qint64 postId) const {
  const int idx = findSlotIndex(postId);
  if (idx >= 0 && idx < flatSlots_.size() && flatSlots_[idx].post.has_value()) {
    return &(*flatSlots_[idx].post);
  }
  return nullptr;
}

int MainWindow::findSlotIndex(qint64 postId) const {
  auto it = slotIndexById_.constFind(postId);
  return it != slotIndexById_.constEnd() ? *it : -1;
}

qint64 MainWindow::activeTargetPostId() const {
  if (!activePanelName_.isEmpty()) return 0;
  QWidget *fw = focusWidget();
  if (fw == searchEdit_ || qobject_cast<QLineEdit *>(fw) != nullptr) return 0;
  if (viewer_->isOpen()) return viewer_->currentPostId();
  return gallery_->focusedPostId();
}

void MainWindow::openViewerForPost(qint64 postId) {
  const int idx = findSlotIndex(postId);
  if (idx < 0 || idx >= flatSlots_.size() || !flatSlots_[idx].post.has_value()) return;
  const Post &post = *flatSlots_[idx].post;
  closeAllPanels();
  footerBar_->hide();  // Fix UX bug #15: footer never overlaps viewer media!

  const QImage *thumb = thumbs_.get(postId);
  viewer_->openPost(post, thumb ? *thumb : QImage(), idx > 0, idx + 1 < flatSlots_.size() || hasNextCursor_,
                    profile_.has_value(), accountRefreshPending_);
  fetchPostDetail(postId, false);

  // Mark watched tags seen
  if (markWatchedPostSeen(settings_.watched, post)) {
    scheduleSettingsSave();
  }
  if (idx + 10 >= flatSlots_.size() && hasNextCursor_) {
    loadNextPage();
  }
}

void MainWindow::moveViewer(int delta) {
  if (!viewer_->isOpen()) return;
  const int curIdx = findSlotIndex(viewer_->currentPostId());
  if (curIdx < 0) {
    // Fix bug #7: graceful recovery if current post vanished after account refresh
    if (!flatSlots_.isEmpty() && flatSlots_[0].post.has_value()) openViewerForPost(flatSlots_[0].id);
    else viewer_->closeViewer();
    return;
  }
  int target = curIdx + delta;
  while (target >= 0 && target < flatSlots_.size()) {
    if (flatSlots_[target].post.has_value()) {
      gallery_->scrollToPost(flatSlots_[target].id, false);
      openViewerForPost(flatSlots_[target].id);
      return;
    }
    if (!flatSlots_[target].unavailable && !flatSlots_[target].failed) {
      const int pageIdx = flatSlots_[target].pageIndex;
      restoreEvictedPage(pageIdx);
      if (target < flatSlots_.size() && flatSlots_[target].post.has_value()) {
        gallery_->scrollToPost(flatSlots_[target].id, false);
        openViewerForPost(flatSlots_[target].id);
        return;
      }
      if (restoringPages_.contains(pageIdx)) return;
    }
    target += (delta > 0 ? 1 : -1);
  }
  if (delta > 0 && hasNextCursor_) loadNextPage();
}

void MainWindow::fetchPostDetail(qint64 postId, bool immediate) {
  if (auto it = detailCache_.constFind(postId); it != detailCache_.constEnd()) {
    detailDebounceTimer_.stop();
    pendingDetailPostId_ = 0;
    if (detailToken_) {
      detailToken_->cancel();
      detailToken_.reset();
      api_.abortActiveIfStale();
    }
    viewer_->setDetail(postId, *it, {}, blacklist_);
    return;
  }
  if (!immediate) {
    if (detailToken_) {
      detailToken_->cancel();
      detailToken_.reset();
      api_.abortActiveIfStale();
    }
    pendingDetailPostId_ = postId;
    detailDebounceTimer_.start();
    return;
  }
  if (detailToken_) {
    detailToken_->cancel();
    detailToken_.reset();
    api_.abortActiveIfStale();
  }
  CancelTokenPtr tok = makeCancelToken();
  detailToken_ = tok;
  api_.detail(
      postId,
      [this, postId, tok](std::optional<PostDetail> d, const QString &err) {
        if (tok != detailToken_ || tok->isCancelled()) return;
        detailToken_.reset();
        if (d) {
          detailCache_.insert(postId, *d);
          detailOrder_.removeAll(postId);
          detailOrder_.push_back(postId);
          while (detailOrder_.size() > 80) {
            detailCache_.remove(detailOrder_.takeFirst());
          }
        }
        if (viewer_->isOpen() && viewer_->currentPostId() == postId) {
          viewer_->setDetail(postId, d, err, blacklist_);
        }
      },
      true, std::nullopt, std::nullopt, tok);
}

void MainWindow::applyLocalReaction(qint64 postId, std::optional<int> vote, std::optional<bool> fav) {
  ReactionOverride ov = reactionOverrides_.value(postId, {postId, std::nullopt, std::nullopt});
  if (vote.has_value()) ov.vote = vote;
  if (fav.has_value()) ov.isFavorited = fav;
  reactionOverrides_.insert(postId, ov);
  detailCache_.remove(postId);

  for (StoredPage &page : pages_) {
    for (int i = 0; i < page.items.size(); ++i) {
      if (page.items[i].id != postId) continue;
      if (page.posts.has_value() && i < page.posts->size() && (*page.posts)[i].has_value()) {
        Post &p = *(*page.posts)[i];
        if (vote.has_value()) p.vote = *vote;
        if (fav.has_value()) p.isFavorited = *fav;
        page.items[i].reacted = (p.vote == 1 || p.isFavorited);
      } else {
        page.items[i].reacted = (ov.vote.value_or(0) == 1 || ov.isFavorited.value_or(false));
      }
    }
  }
  const int slotIdx = findSlotIndex(postId);
  if (slotIdx >= 0 && slotIdx < flatSlots_.size()) {
    Slot &sl = flatSlots_[slotIdx];
    if (sl.post.has_value()) {
      if (vote.has_value()) sl.post->vote = *vote;
      if (fav.has_value()) sl.post->isFavorited = *fav;
      sl.reacted = (sl.post->vote == 1 || sl.post->isFavorited);
      sl.bypassedBlacklistRules = !bypassedBlacklist_.isEmpty() ? bypassedBlacklist_.matchingRules(*sl.post) : QStringList{};
    } else {
      sl.reacted = (ov.vote.value_or(0) == 1 || ov.isFavorited.value_or(false));
      sl.bypassedBlacklistRules.clear();
    }
    gallery_->updateSingleSlot(slotIdx, sl);
  } else {
    rebuildFlatSlotsAndSyncGallery(false);
  }
  if (viewer_->isOpen() && viewer_->currentPostId() == postId) {
    if (const Post *p = findLoadedPost(postId)) {
      const int idx = findSlotIndex(postId);
      viewer_->updatePostState(*p, idx > 0, idx + 1 < flatSlots_.size() || hasNextCursor_,
                               profile_.has_value(), accountRefreshPending_);
    }
  }
  scheduleSessionSave();
}

void MainWindow::openAccountPanel() {
  if (activePanelName_ != QLatin1String("account")) togglePanel(QStringLiteral("account"), QStringLiteral("menu"));
}

void MainWindow::performUpvote(qint64 postId) {
  if (!profile_ || accountBusy_ || accountRefreshPending_) {
    if (!profile_) openAccountPanel();
    else toast_->showMessage(QStringLiteral("Refresh results before reacting"));
    return;
  }
  const qint64 rev = accountRevision_;
  api_.upvote(postId, [this, postId, rev](const QString &err) {
    if (rev != accountRevision_) return;
    if (!err.isEmpty()) {
      toast_->showMessage(QStringLiteral("Upvote failed: ") + err);
      return;
    }
    applyLocalReaction(postId, 1, std::nullopt);
    toast_->showMessage(QStringLiteral("Upvoted #%1").arg(postId));
  });
}

void MainWindow::performFavorite(qint64 postId, bool active) {
  if (!profile_ || accountBusy_ || accountRefreshPending_) {
    if (!profile_) openAccountPanel();
    else toast_->showMessage(QStringLiteral("Refresh results before reacting"));
    return;
  }
  const qint64 rev = accountRevision_;
  api_.favorite(postId, active, [this, postId, active, rev](const QString &err) {
    if (rev != accountRevision_) return;
    if (!err.isEmpty()) {
      toast_->showMessage(QStringLiteral("Favorite failed: ") + err);
      return;
    }
    applyLocalReaction(postId, std::nullopt, active);
    toast_->showMessage(active ? QStringLiteral("Favorited #%1").arg(postId) : QStringLiteral("Unfavorited #%1").arg(postId));
  });
}

bool MainWindow::performDownload(qint64 postId, bool combined) {
  if (combined && (!profile_ || accountBusy_ || accountRefreshPending_)) {
    if (!profile_) openAccountPanel();
    else toast_->showMessage(QStringLiteral("Refresh results before Save +"));
    return false;
  }
  if (settings_.downloadFolder.isEmpty()) {
    const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose download folder"));
    if (chosen.isEmpty()) return false;
    settings_.downloadFolder = chosen;
    downloads_.cleanupOrphansAsync(chosen);
    scheduleSettingsSave();
  }
  QString err;
  const QString id = downloads_.enqueue(postId, settings_.downloadFolder, combined, accountRevision_, &err);
  if (id.isEmpty()) {
    toast_->showMessage(err);
    return false;
  } else {
    toast_->showMessage(combined ? QStringLiteral("Saving & reacting to #%1…").arg(postId)
                                 : QStringLiteral("Downloading #%1…").arg(postId), 2000);
  }
  return true;
}

// --- Popovers ---

PanelState MainWindow::currentPanelState() const {
  return {settings_,
          profile_,
          accountIssue_,
          accountBusy_,
          accountRefreshPending_,
          blacklist_,
          prefs_.blacklistPaused,
          blacklistStatus_,
          blacklistIssue_,
          downloads_.jobs(),
          storageIssues_,
          activePanelName_,
          prefs_.autoUpdate,
          update::currentVersion(),
          updater_ ? updater_->state() : QStringLiteral("idle"),
          updater_ ? updater_->availableVersion() : QString()};
}

PanelCallbacks MainWindow::makePanelCallbacks() {
  PanelCallbacks cb;
  cb.openPanel = [this](const QString &name) { togglePanel(name, activePanelOrigin_.isEmpty() ? QStringLiteral("menu") : activePanelOrigin_); };
  cb.closeAll = [this]() { closeAllPanels(); };
  cb.searchQuery = [this](const QString &q) {
    searchEdit_->setText(q);
    draftQuery_ = q;
    searchExpanded_ = !q.isEmpty();
    updateTopbarChrome();
    startSearch(q, false, true);
  };
  cb.refreshSearch = [this]() { startSearch(draftQuery_, true, false); };
  cb.setRating = [this](RatingFilter r) {
    // Fix UX bug #21: changing rating does NOT mutate the search draft box!
    if (settings_.rating == r) return;
    settings_.rating = r;
    updateTopbarChrome();
    scheduleSettingsSave();
    startSearch(draftQuery_, false, false);
  };
  cb.setTheme = [this](ThemeMode mode) {
    settings_.theme = mode;
    applyTheme();
    scheduleSettingsSave();
  };
  cb.chooseDownloadFolder = [this]() {
    const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("Choose download folder"), settings_.downloadFolder);
    if (chosen.isEmpty()) return;
    settings_.downloadFolder = chosen;
    downloads_.invalidateFolderCache(chosen);
    downloads_.cleanupOrphansAsync(chosen);
    scheduleSettingsSave();
    refreshOpenPanel();
  };
  cb.login = [this](const QString &u, const QString &k) { performLogin(u, k); };
  cb.retryAccount = [this]() { accountRestoreStarted_ = false; restoreAccountDeferred(); };
  cb.logout = [this]() { performLogout(); };
  cb.refreshAccountResults = [this]() {
    accountRefreshPending_ = false;
    closeAllPanels();
    startSearch(draftQuery_, true, false);
  };
  cb.addBlacklistRule = [this](const QString &rule) {
    static const QRegularExpression kLineSplit(QStringLiteral("\\r?\\n"));
    const QStringList lines = rule.split(kLineSplit, Qt::SkipEmptyParts);
    QVector<BlacklistRule> next = blacklist_;
    bool changed = false;
    for (const QString &rawLine : lines) {
      const QString trimmed = rawLine.trimmed();
      if (trimmed.isEmpty()) continue;
      bool found = false;
      for (int i = 0; i < next.size(); ++i) {
        if (next[i].text.compare(trimmed, Qt::CaseInsensitive) == 0) {
          found = true;
          if (!next[i].enabled) {
            next[i].enabled = true;
            changed = true;
          }
          break;
        }
      }
      if (!found) {
        next.push_back({trimmed, true});
        changed = true;
      }
    }
    if (changed) mutateBlacklist(next);
  };
  cb.toggleBlacklistRule = [this](int idx) {
    if (idx < 0 || idx >= blacklist_.size()) return;
    QVector<BlacklistRule> next = blacklist_;
    next[idx].enabled = !next[idx].enabled;
    mutateBlacklist(next);
  };
  cb.removeBlacklistRule = [this](int idx) {
    if (idx < 0 || idx >= blacklist_.size()) return;
    QVector<BlacklistRule> next = blacklist_;
    next.removeAt(idx);
    mutateBlacklist(next);
  };
  cb.retryBlacklistSync = [this]() {
    if (!profile_) return;
    blacklistStatus_ = QStringLiteral("Syncing…");
    blacklistIssue_.clear();
    ++blacklistSyncVersion_;
    if (activePanelName_ == QLatin1String("blacklist")) refreshOpenPanel();
    syncBlacklistToServer();
  };
  cb.addWatchedTag = [this](const QString &tag) {
    const QString norm = tag.trimmed().toLower();
    if (norm.isEmpty()) return;
    for (const auto &w : settings_.watched) {
      if (w.name == norm) return;
    }
    settings_.watched.push_back({norm, {}, {}, 0});
    scheduleSettingsSave();
    refreshOpenPanel();
  };
  cb.removeWatchedTag = [this](const QString &tag) {
    settings_.watched.erase(std::remove_if(settings_.watched.begin(), settings_.watched.end(),
                                           [&](const WatchedTag &w) { return w.name == tag; }),
                            settings_.watched.end());
    scheduleSettingsSave();
    refreshOpenPanel();
  };
  cb.markWatchedRead = [this](const QString &tag) {
    for (auto &w : settings_.watched) {
      if (w.name == tag) markWatchedTagAllRead(w);
    }
    scheduleSettingsSave();
    refreshOpenPanel();
  };
  cb.refreshWatched = [this]() { refreshWatchedTags(); };
  cb.cancelDownload = [this](const QString &id) { downloads_.cancel(id); };
  cb.retryDownload = [this](const QString &id) {
    for (const DownloadJob &j : downloads_.jobs()) {
      if (j.id != id || j.isActive()) continue;
      const qint64 postId = j.postId;
      const bool combined = j.combined;
      const QString oldId = id;
      if (!performDownload(postId, combined)) return;
      downloads_.removeFinished(oldId);
      downloadsDirty_ = true;
      flushDownloads(false);
      updateDownloadPill();
      refreshOpenPanel();
      return;
    }
  };
  cb.clearFinishedDownloads = [this]() {
    if (downloads_.clearFinished() > 0) {
      downloadsDirty_ = true;
      flushDownloads(false);
      updateDownloadPill();
    }
    refreshOpenPanel();
  };
  cb.setBlacklistPaused = [this](bool paused) { setBlacklistPaused(paused); };
  cb.removeHistoryEntry = [this](const QString &q) {
    settings_.history.removeAll(q);
    scheduleSettingsSave();
    refreshOpenPanel();
  };
  cb.clearHistory = [this]() {
    settings_.history.clear();
    scheduleSettingsSave();
    refreshOpenPanel();
  };
  cb.setAutoUpdate = [this](bool enabled) { setAutoUpdateEnabled(enabled); };
  cb.checkUpdates = [this]() {
    if (updater_) updater_->checkNow(true);
  };
  cb.installUpdate = [this]() {
    closeAllPanels();
    if (updater_) updater_->install();
  };
  return cb;
}

void MainWindow::closeAllPanels() {
  cancelWatchedRefresh();
  // Focus inside a closing panel returns to the viewer or the grid, so Esc and arrows keep working.
  QWidget *focus = focusWidget();
  const bool focusInPanel = !focus || (activePopover_ && activePopover_->isAncestorOf(focus)) ||
                            (menuPopover_ && menuPopover_->isAncestorOf(focus));
  destroyPopover(activePopover_);
  destroyPopover(menuPopover_);
  activePanelName_.clear();
  activePanelOrigin_.clear();
  if (!searchEdit_->hasFocus()) searchExpanded_ = !searchEdit_->text().isEmpty();
  if (viewer_->isVisible()) {
    // A fading panel may already have handed focus to the hidden grid behind the viewer.
    if (focusInPanel || (focus != viewer_ && !viewer_->isAncestorOf(focus))) viewer_->setFocus();
  } else if (focusInPanel) {
    gallery_->setFocus();
  }
  updateTopbarChrome();
}

void MainWindow::togglePanel(const QString &name, const QString &origin) {
  hideSuggestions();
  if (activePanelName_ == name && !rebuildingPanel_) {
    const bool closing = (activePopover_ && activePopover_->isClosing()) ||
                         (name == QLatin1String("menu") && menuPopover_ && menuPopover_->isClosing());
    if (!closing) {
      closeAllPanels();
      return;
    }
  }
  const QString prevName = activePanelName_;
  QWidget *central = centralWidget();
  QWidget *host = viewer_->isVisible() ? static_cast<QWidget *>(viewer_) : central;

  // Stepping back from a menu submenu to the already-open menu keeps the menu steady without flicker.
  if (name == QLatin1String("menu") && origin == QLatin1String("menu") && !rebuildingPanel_ &&
      menuPopover_ && !menuPopover_->isClosing() && menuPopover_->parentWidget() == host) {
    destroyPopover(activePopover_);
    if (prevName == QLatin1String("watchlist")) cancelWatchedRefresh();
    activePanelName_ = name;
    activePanelOrigin_ = origin;
    for (QAbstractButton *row : menuPopover_->findChildren<QAbstractButton *>()) {
      if (row->objectName().isEmpty()) continue;
      row->setProperty("menuActive", false);
      row->update();
    }
    if (QWidget *prevRow = menuPopover_->findChild<QWidget *>(prevName)) prevRow->setFocus(Qt::PopupFocusReason);
    else menuPopover_->focusInitialWidget();
    return;
  }

  const bool keepMenu = (origin == QLatin1String("menu") && name != QLatin1String("menu") && menuPopover_ &&
                         !menuPopover_->isClosing() && menuPopover_->parentWidget() == host);
  if (!keepMenu) {
    destroyPopover(menuPopover_);
  }
  destroyPopover(activePopover_);
  if (activePanelName_ == QLatin1String("watchlist") && name != QLatin1String("watchlist")) {
    cancelWatchedRefresh();
  }

  activePanelName_ = name;
  activePanelOrigin_ = origin;
  if (menuPopover_) {
    // The menu row of the open nested panel stays highlighted, like `.menu-row.active`.
    for (QAbstractButton *row : menuPopover_->findChildren<QAbstractButton *>()) {
      if (row->objectName().isEmpty()) continue;
      row->setProperty("menuActive", row->objectName() == name);
      row->update();
    }
  }
  const PanelState st = currentPanelState();
  const PanelCallbacks cb = makePanelCallbacks();

  // Electron placement: panels opened from the topbar hang 6px below the search pill; the menu starts
  // 4px right of its trigger; a nested panel sits 5px beside the menu, level with the row that opened it.
  const auto toolbarAnchor = [&](QWidget *trigger, int dx) {
    const QPoint at = trigger->mapTo(central, QPoint(0, 0));
    return QRect(at.x() + dx, searchPill_->y(), trigger->width(), searchPill_->height());
  };
  const auto openMenu = [&]() {
    Popover *menu = buildMenuPopover(host, st, cb);
    menuPopover_ = menu;
    menu->setTriggerWidget(menuBtn_);
    if (rebuildingPanel_) menu->setEntranceAnimated(false);
    connect(menu, &Popover::dismissed, this, [this, menu]() {
      if (menuPopover_ == menu) closeAllPanels();
    });
    connect(menu, &Popover::escapeRequested, this, [this, menu]() {
      if (menuPopover_ != menu) return;
      if (activePopover_ && activePanelOrigin_ == QLatin1String("menu") && activePanelName_ != QLatin1String("menu")) {
        togglePanel(QStringLiteral("menu"), QStringLiteral("menu"));
      } else {
        closeAllPanels();
      }
    });
    menu->showAnchored(toolbarAnchor(menuBtn_, 4), false, Qt::AlignLeft);
  };

  if (name == QLatin1String("menu")) {
    openMenu();
    return;
  }
  if (origin == QLatin1String("menu") && !menuPopover_) openMenu();

  Popover *pop = nullptr;
  if (name == QLatin1String("history")) pop = buildHistoryPopover(host, st, cb);
  else if (name == QLatin1String("filter")) pop = buildRatingPopover(host, st, cb);
  else if (name == QLatin1String("settings")) pop = buildSettingsPopover(host, st, cb);
  else if (name == QLatin1String("account")) pop = buildAccountPopover(host, st, cb);
  else if (name == QLatin1String("blacklist")) pop = buildBlacklistPopover(host, st, cb);
  else if (name == QLatin1String("watchlist")) pop = buildWatchlistPopover(host, st, cb);
  else if (name == QLatin1String("downloads")) pop = buildDownloadsPopover(host, st, cb);
  else if (name == QLatin1String("shortcuts")) pop = buildShortcutsPopover(host);
  if (!pop) return;
  if (rebuildingPanel_) pop->setEntranceAnimated(false);

  activePopover_ = pop;
  connect(pop, &Popover::dismissed, this, [this, pop]() {
    if (activePopover_ == pop) closeAllPanels();
  });
  connect(pop, &Popover::escapeRequested, this, [this, pop]() {
    if (activePopover_ != pop) return;
    if (activePanelOrigin_ == QLatin1String("menu") && activePanelName_ != QLatin1String("menu") && menuPopover_) {
      togglePanel(QStringLiteral("menu"), QStringLiteral("menu"));
    } else {
      closeAllPanels();
    }
  });

  if (menuPopover_ && origin == QLatin1String("menu")) {
    pop->setTriggerWidget(menuBtn_);
    const QRect menuTarget = menuPopover_->targetGeometry();
    int top = menuTarget.y();
    if (QWidget *row = menuPopover_->findChild<QWidget *>(name)) {
      top = row->mapTo(host, QPoint(0, 0)).y() + (menuTarget.y() - menuPopover_->y());
    }
    pop->showBeside(menuTarget, top);
  } else if (origin == QLatin1String("status")) {
    pop->setTriggerWidget(downloadStatusBtn_);
    const QRect anchor(downloadStatusBtn_->mapTo(central, QPoint(0, 0)), downloadStatusBtn_->size());
    pop->showAnchored(anchor, true, Qt::AlignRight, 5);
  } else if (origin == QLatin1String("footer")) {
    pop->setTriggerWidget(name == QLatin1String("settings") ? static_cast<QWidget *>(storageIssueBtn_)
                                                            : static_cast<QWidget *>(keysBtn_));
    // Opened from the footer "Keys" hint: rise above the strip instead of jumping to the top-left menu.
    const QRect anchor(shortcutStrip_->mapTo(central, QPoint(0, 0)), shortcutStrip_->size());
    pop->showAnchored(anchor, true, Qt::AlignLeft, 5);
  } else {
    QWidget *btn = blacklistBtn_;
    if (name == QLatin1String("history")) btn = historyBtn_;
    else if (name == QLatin1String("filter")) btn = ratingBtn_;
    pop->setTriggerWidget(btn);
    pop->showAnchored(toolbarAnchor(btn, 0), false, Qt::AlignLeft);
  }

  if (name == QLatin1String("watchlist") && !settings_.watched.isEmpty() && !rebuildingPanel_) {
    refreshWatchedTags();
  }
}

void MainWindow::refreshOpenPanel() {
  if (activePanelName_.isEmpty()) return;
  const bool closing = (activePopover_ && activePopover_->isClosing()) ||
                       ((!activePopover_ || activePanelOrigin_ == QLatin1String("menu")) &&
                        menuPopover_ && menuPopover_->isClosing());
  if (closing) return;
  const QString name = activePanelName_;
  const QString origin = activePanelOrigin_;
  // A rebuilt panel keeps its scroll position, typed text, cursor/selection, and focused control index.
  int scroll = -1;
  struct EditState {
    QString text;
    int cursorPos = 0;
    int selStart = -1;
    int selLen = 0;
  };
  QVector<EditState> editStates;
  int focusedEdit = -1;
  int focusedBtn = -1;
  auto visibleFocusableBtns = [](QWidget *root) {
    QVector<QAbstractButton *> out;
    for (QAbstractButton *b : root->findChildren<QAbstractButton *>()) {
      if (b->isVisibleTo(root) && b->focusPolicy() != Qt::NoFocus) out.push_back(b);
    }
    return out;
  };
  QWidget *curFocus = focusWidget();
  if (QWidget *old = activePopover_ ? static_cast<QWidget *>(activePopover_) : static_cast<QWidget *>(menuPopover_)) {
    if (auto *sa = old->findChild<QScrollArea *>(QStringLiteral("panelScroll"))) scroll = sa->verticalScrollBar()->value();
    const auto edits = old->findChildren<QLineEdit *>();
    for (int i = 0; i < edits.size(); ++i) {
      editStates.push_back({edits[i]->text(), edits[i]->cursorPosition(), edits[i]->selectionStart(),
                            int(edits[i]->selectedText().size())});
      if (edits[i] == curFocus) focusedEdit = i;
    }
    if (focusedEdit < 0) {
      const auto btns = visibleFocusableBtns(old);
      for (int i = 0; i < btns.size(); ++i) {
        if (btns[i] == curFocus) { focusedBtn = i; break; }
      }
    }
  }
  if (menuPopover_ && name != QLatin1String("menu") &&
      (name == QLatin1String("account") || name == QLatin1String("watchlist"))) {
    destroyPopover(menuPopover_);
  }
  activePanelName_.clear();  // Allow togglePanel to recreate cleanly
  rebuildingPanel_ = true;
  togglePanel(name, origin);
  rebuildingPanel_ = false;
  QWidget *fresh = activePopover_ ? static_cast<QWidget *>(activePopover_) : static_cast<QWidget *>(menuPopover_);
  if (!fresh) return;
  const auto edits = fresh->findChildren<QLineEdit *>();
  if (edits.size() == editStates.size()) {
    for (int i = 0; i < edits.size(); ++i) {
      // Inputs a panel has just reset on purpose (e.g. after adding a rule) arrive empty from the callback.
      if (!editStates[i].text.isEmpty() && edits[i]->text().isEmpty()) {
        edits[i]->setText(editStates[i].text);
        if (editStates[i].selStart >= 0 && editStates[i].selLen > 0) {
          edits[i]->setSelection(editStates[i].selStart, editStates[i].selLen);
        } else {
          edits[i]->setCursorPosition(editStates[i].cursorPos);
        }
      }
    }
    if (focusedEdit >= 0) {
      QPointer<QLineEdit> target(edits[focusedEdit]);
      QTimer::singleShot(0, fresh, [target]() { if (target) target->setFocus(); });
    }
  }
  if (focusedEdit < 0 && focusedBtn >= 0) {
    const auto btns = visibleFocusableBtns(fresh);
    if (!btns.isEmpty()) {
      QPointer<QAbstractButton> target(btns[std::min(focusedBtn, int(btns.size()) - 1)]);
      QTimer::singleShot(0, fresh, [target]() { if (target && target->isEnabled()) target->setFocus(); });
    }
  }
  if (scroll > 0) {
    if (auto *sa = fresh->findChild<QScrollArea *>(QStringLiteral("panelScroll"))) {
      QPointer<QScrollArea> guard(sa);
      QTimer::singleShot(0, sa, [guard, scroll]() {
        if (guard) guard->verticalScrollBar()->setValue(scroll);
      });
    }
  }
}

// --- Account, Blacklist & Watchlist ---

void MainWindow::restoreAccountDeferred() {
  if (accountRestoreStarted_ || accountBusy_ || profile_.has_value()) return;
  accountRestoreStarted_ = true;
  accountRestoreTimer_.stop();

  QString credErr;
  auto creds = credStore_.load(&credErr);
  if (!creds) {
    accountIssue_ = credErr;
    if (activePanelName_ == QLatin1String("account")) refreshOpenPanel();
    return;
  }

  accountBusy_ = true;
  if (activePanelName_ == QLatin1String("account")) refreshOpenPanel();
  const quint64 opId = ++accountOpId_;
  const qint64 gen = credentialGeneration_;
  const qint64 rev = accountRevision_;
  accountOpToken_ = api_.validateCredentials(*creds, [this, creds = *creds, opId, gen, rev](std::optional<Profile> p, const QString &err) {
    if (opId == accountOpId_) accountBusy_ = false;
    if (opId != accountOpId_ || gen != credentialGeneration_ || rev != accountRevision_) return;
    if (!p || !err.isEmpty()) {
      accountIssue_ = err.isEmpty() ? QStringLiteral("Could not verify saved account") : err;
      if (activePanelName_ == QLatin1String("account")) refreshOpenPanel();
      return;
    }
    api_.setCredentials(creds);
    profile_ = *p;
    accountIssue_.clear();
    ++accountRevision_;
    blacklist_ = parseBlacklist(p->blacklistedTags, settings_.disabledBlacklist);
    recompileBlacklist();
    const bool sameAccountSession = sessionAccountId_.has_value() && *sessionAccountId_ == p->id;
    if (!sameAccountSession) reactionOverrides_.clear();
    if ((!pages_.isEmpty() || loadingSearch_) && !sameAccountSession) {
      accountRefreshPending_ = true;
    }
    if (!pages_.isEmpty()) {
      if (viewer_->isOpen()) {
        pendingBlacklistRebuild_ = true;
        const qint64 curId = viewer_->currentPostId();
        if (const Post *post = findLoadedPost(curId)) {
          const int idx = findSlotIndex(curId);
          viewer_->updatePostState(*post, idx > 0, idx + 1 < flatSlots_.size() || hasNextCursor_, true, accountRefreshPending_);
        }
      } else {
        rebuildPagesForBlacklist();
      }
    }
    if (!activePanelName_.isEmpty()) refreshOpenPanel();
  });
}

void MainWindow::performLogin(const QString &username, const QString &apiKey) {
  if (accountBusy_ && profile_.has_value()) return;
  accountRestoreStarted_ = true;
  accountRestoreTimer_.stop();
  blacklistSyncTimer_.stop();
  ++blacklistSyncVersion_;
  accountBusy_ = true;
  accountIssue_.clear();
  const Credentials creds{username, apiKey};
  // Fix bug #8: do NOT increment credentialGeneration_ before validation succeeds,
  // so a mistyped login never breaks in-flight Save+ downloads for the current account!
  const quint64 opId = ++accountOpId_;
  const qint64 startGen = credentialGeneration_;

  if (blacklistSyncToken_) {
    blacklistSyncToken_->cancel();
    blacklistSyncToken_.reset();
  }
  blacklistStatus_.clear();
  blacklistIssue_.clear();
  if (accountOpToken_) {
    accountOpToken_->cancel();
    accountOpToken_.reset();
  }
  api_.abortActiveIfStale();

  accountOpToken_ = api_.validateCredentials(creds, [this, creds, opId, startGen](std::optional<Profile> p, const QString &err) {
    if (opId == accountOpId_) accountBusy_ = false;
    if (opId != accountOpId_ || startGen != credentialGeneration_) return;
    if (!p || !err.isEmpty()) {
      accountIssue_ = err.isEmpty() ? QStringLiteral("Sign in failed") : err;
      toast_->showMessage(accountIssue_);
      if (activePanelName_ == QLatin1String("account")) refreshOpenPanel();
      return;
    }

    const qint64 nextGen = ++credentialGeneration_;
    QString saveErr;
    if (!credStore_.save(creds, [this, nextGen]() { return credentialGeneration_ == nextGen; }, &saveErr)) {
      accountIssue_ = saveErr;
      toast_->showMessage(QStringLiteral("Could not save credentials: ") + saveErr);
      if (activePanelName_ == QLatin1String("account")) refreshOpenPanel();
      return;
    }

    api_.setCredentials(creds);
    profile_ = *p;
    sessionAccountId_ = p->id;
    ++accountRevision_;
    accountRefreshPending_ = false;
    pendingBlacklistRebuild_ = false;  // Fix bug #5!
    blacklist_ = parseBlacklist(p->blacklistedTags, settings_.disabledBlacklist);
    recompileBlacklist();
    toast_->showMessage(QStringLiteral("Signed in as ") + p->name);
    closeAllPanels();
    startSearch(draftQuery_, true, false);
  });
}

void MainWindow::performLogout() {
  if (accountBusy_) return;
  accountRestoreStarted_ = true;
  accountRestoreTimer_.stop();
  blacklistSyncTimer_.stop();
  ++blacklistSyncVersion_;
  if (blacklistSyncToken_) {
    blacklistSyncToken_->cancel();
    blacklistSyncToken_.reset();
  }
  blacklistStatus_.clear();
  blacklistIssue_.clear();
  ++accountOpId_;
  if (accountOpToken_) {
    accountOpToken_->cancel();
    accountOpToken_.reset();
  }

  const qint64 nextGen = ++credentialGeneration_;
  api_.invalidateCredentials();
  QString clearErr;
  if (!credStore_.clear([this, nextGen]() { return credentialGeneration_ == nextGen; }, &clearErr)) {
    accountIssue_ = clearErr.isEmpty() ? QStringLiteral("Could not clear saved credentials") : clearErr;
    toast_->showMessage(accountIssue_);
  } else {
    accountIssue_.clear();
  }
  profile_.reset();
  sessionAccountId_.reset();
  accountRefreshPending_ = false;
  pendingBlacklistRebuild_ = false;
  ++accountRevision_;
  blacklist_.clear();
  compiledBlacklist_ = {};
  bypassedBlacklist_ = {};
  if (gallery_) gallery_->setBlacklistPaused(prefs_.blacklistPaused);
  viewer_->setBlacklistRules({}, prefs_.blacklistPaused);
  if (clearErr.isEmpty()) toast_->showMessage(QStringLiteral("Signed out"));
  closeAllPanels();
  startSearch(draftQuery_, true, false);
}

void MainWindow::mutateBlacklist(const QVector<BlacklistRule> &nextRules) {
  blacklist_ = nextRules;
  recompileBlacklist();
  settings_.disabledBlacklist = disabledBlacklistTexts(blacklist_);
  scheduleSettingsSave();

  blacklistStatus_ = QStringLiteral("Syncing…");
  blacklistIssue_.clear();
  ++blacklistSyncVersion_;
  if (blacklistSyncToken_) {
    blacklistSyncToken_->cancel();
    blacklistSyncToken_.reset();
    api_.abortActiveIfStale();
  }
  blacklistSyncTimer_.start();

  viewer_->setBlacklistRules(blacklist_, prefs_.blacklistPaused);
  if (viewer_->isOpen()) {
    pendingBlacklistRebuild_ = true;
  } else {
    rebuildPagesForBlacklist();
  }
  if (activePanelName_ == QLatin1String("blacklist")) refreshOpenPanel();
}

void MainWindow::recompileBlacklist() {
  // A paused blacklist filters nothing; the rules, their per-rule switches and the account copy stay intact.
  compiledBlacklist_ = prefs_.blacklistPaused ? CompiledBlacklist{} : CompiledBlacklist::compile(blacklist_);
  bypassedBlacklist_ = CompiledBlacklist::compileInactive(blacklist_, prefs_.blacklistPaused);
  if (gallery_) gallery_->setBlacklistPaused(prefs_.blacklistPaused);
  if (viewer_) viewer_->setBlacklistRules(blacklist_, prefs_.blacklistPaused);
}

void MainWindow::setBlacklistPaused(bool paused) {
  if (prefs_.blacklistPaused == paused) return;
  prefs_.blacklistPaused = paused;
  prefsDirty_ = true;
  flushPreferences(false);
  recompileBlacklist();
  if (viewer_->isOpen()) {
    pendingBlacklistRebuild_ = true;
  } else {
    rebuildPagesForBlacklist();
    updateEmptyState();
  }
  toast_->showMessage(paused ? QStringLiteral("Blacklist paused") : QStringLiteral("Blacklist on"), 1800);
  if (!activePanelName_.isEmpty()) {
    const bool closing = (activePopover_ && activePopover_->isClosing()) ||
                         ((!activePopover_ || activePanelOrigin_ == QLatin1String("menu")) &&
                          menuPopover_ && menuPopover_->isClosing());
    if (!closing) {
      if (menuPopover_ && activePanelName_ != QLatin1String("menu")) {
        destroyPopover(menuPopover_);
      }
      refreshOpenPanel();
    }
  }
}

void MainWindow::setAutoUpdateEnabled(bool enabled) {
  if (prefs_.autoUpdate == enabled) return;
  prefs_.autoUpdate = enabled;
  if (updater_) updater_->setAutomatic(enabled);
  prefsDirty_ = true;
  flushPreferences(false);
}

void MainWindow::syncBlacklistToServer() {
  if (!profile_) return;
  if (blacklistSyncToken_) {
    blacklistSyncToken_->cancel();
    blacklistSyncToken_.reset();
    api_.abortActiveIfStale();
  }
  const quint64 ver = blacklistSyncVersion_;
  const qint64 rev = accountRevision_;
  const QString activeText = serializeActiveBlacklist(blacklist_);
  blacklistSyncToken_ = api_.updateBlacklist(profile_->id, activeText, [this, ver, rev](std::optional<Profile> p, const QString &err) {
    if (ver != blacklistSyncVersion_ || rev != accountRevision_) return;
    if (!err.isEmpty()) {
      blacklistStatus_.clear();
      blacklistIssue_ = QStringLiteral("Sync failed: ") + err;
    } else {
      if (p) profile_ = *p;
      blacklistStatus_.clear();
      blacklistIssue_.clear();
    }
    if (activePanelName_ == QLatin1String("blacklist")) refreshOpenPanel();
  });
}

void MainWindow::rebuildPagesForBlacklist() {
  // Fix bug #4: rebuilds deterministically from immutable content-addressed snapshots without aborting on scroll!
  const ScrollAnchor prevAnchor = gallery_->captureAnchor();
  QVector<qint64> prevIds;
  prevIds.reserve(flatSlots_.size());
  for (const auto &s : flatSlots_) prevIds.push_back(s.id);

  QSet<qint64> seenRaw;
  QSet<qint64> surviving;
  counts_ = {};

  for (StoredPage &page : pages_) {
    QVector<Post> rawPosts;
    bool haveRaw = false;
    bool fromSnapshot = false;
    if (auto raw = cache_.readSnapshot(page.snapshotKey)) {
      const QJsonDocument doc = QJsonDocument::fromJson(*raw);
      if (doc.isArray()) {
        for (const auto &v : doc.array()) {
          if (v.isObject()) rawPosts.push_back(Post::fromJson(v.toObject()));
        }
        haveRaw = true;
        fromSnapshot = true;
      }
    }
    if (!haveRaw && page.posts.has_value()) {
      for (const auto &op : *page.posts) {
        if (op.has_value()) {
          Post p = *op;
          // Preserve locally-reacted posts when re-filtering from resident fallback posts,
          // without wiping non-overridden server vote/favorite state.
          if (auto it = reactionOverrides_.constFind(p.id); it != reactionOverrides_.constEnd()) {
            if (it->vote.has_value()) p.vote = 0;
            if (it->isFavorited.has_value()) p.isFavorited = false;
          }
          rawPosts.push_back(std::move(p));
        }
      }
      haveRaw = true;
    }
    if (!haveRaw) {
      for (const auto &item : page.items) {
        seenRaw.insert(item.id);
        surviving.insert(item.id);
      }
      counts_.raw += page.items.size();
      counts_.available += page.items.size();
      continue;
    }
    if (fromSnapshot) page.restoreFailed = false;
    auto filtered = filterSearchPosts(rawPosts, compiledBlacklist_, submittedQuery_, &seenRaw);
    counts_.raw += filtered.rawCount;
    counts_.available += filtered.availableCount;
    counts_.blacklisted += filtered.blacklistedCount;
    counts_.reacted += filtered.reactedHiddenCount;

    page.items.clear();
    QVector<std::optional<Post>> loaded;
    for (Post p : filtered.visible) {
      if (auto it = reactionOverrides_.constFind(p.id); it != reactionOverrides_.constEnd()) {
        if (it->vote.has_value()) p.vote = *it->vote;
        if (it->isFavorited.has_value()) p.isFavorited = *it->isFavorited;
      }
      page.items.push_back({p.id, p.ratio(), p.vote == 1 || p.isFavorited});
      loaded.push_back(std::move(p));
      surviving.insert(page.items.last().id);
    }
    if (page.posts.has_value()) page.posts = std::move(loaded);
  }
  seenRawIds_ = std::move(seenRaw);
  int trailingEmpty = 0;
  for (int i = pages_.size() - 1; i >= 0 && pages_[i].items.isEmpty(); --i) ++trailingEmpty;
  consecutiveEmptyPages_ = trailingEmpty;
  if (nextPageError_ == QLatin1String("No matching posts on recent pages")) {
    nextPageError_.clear();
    gallery_->setNextPageError({});
  }

  rebuildFlatSlotsAndSyncGallery(false);
  if (prevAnchor.valid) {
    const qint64 targetId = nearestSurvivingId(prevIds, surviving, prevAnchor.id);
    if (targetId > 0) gallery_->restoreAnchor({targetId, prevAnchor.offset, true});
  }
  scheduleSessionSave();
}

void MainWindow::refreshWatchedTags() {
  if (settings_.watched.isEmpty()) return;
  cancelWatchedRefresh();
  watchedRefreshing_ = true;
  watchedRefreshIdx_ = 0;
  watchedRefreshTags_.clear();
  watchedRefreshTags_.reserve(settings_.watched.size());
  for (const auto &w : settings_.watched) watchedRefreshTags_.push_back(w.name);
  const quint64 epoch = ++watchedRefreshEpoch_;

  // The pending request's callback owns the step; the step only refers to itself weakly (no cycle).
  auto step = std::make_shared<std::function<void()>>();
  std::weak_ptr<std::function<void()>> weakStep = step;
  *step = [this, epoch, weakStep]() {
    // A newer refresh owns the flag; a stale chain just stops.
    if (epoch != watchedRefreshEpoch_) return;
    if (!watchedRefreshing_ || watchedRefreshIdx_ >= watchedRefreshTags_.size()) {
      watchedRefreshing_ = false;
      watchedRefreshTags_.clear();
      if (activePanelName_ == QLatin1String("watchlist")) refreshOpenPanel();
      return;
    }
    const QString tagName = watchedRefreshTags_[watchedRefreshIdx_++];
    auto self = weakStep.lock();
    static const QRegularExpression kHasOrderRe(QStringLiteral("(?:^|\\s)order:\\S+"), QRegularExpression::CaseInsensitiveOption);
    const QString pollDraft = kHasOrderRe.match(tagName).hasMatch() ? tagName : (tagName + QStringLiteral(" order:id_desc"));
    const QString pollQuery = composeSearchQuery(pollDraft, settings_.rating);
    const bool allowReacted = requestsReactedPosts(pollQuery);
    api_.search(pollQuery, QString(), true, true,
                [this, epoch, tagName, allowReacted, step = self](std::optional<SearchPage> page, const QString &err) {
                  if (!watchedRefreshing_ || epoch != watchedRefreshEpoch_) return;
                  if (!err.isEmpty() &&
                      (err.contains(QStringLiteral("cancelled"), Qt::CaseInsensitive) ||
                       err.contains(QStringLiteral("queue"), Qt::CaseInsensitive))) {
                    watchedRefreshing_ = false;
                    watchedRefreshTags_.clear();
                    return;
                  }
                  if (page && err.isEmpty()) {
                    QVector<Post> visiblePosts;
                    visiblePosts.reserve(page->posts.size());
                    qint64 rawMaxId = 0;
                    for (const Post &p : page->posts) {
                      rawMaxId = std::max(rawMaxId, p.id);
                      const bool reacted = (p.vote == 1 || p.isFavorited);
                      if (p.hasPreview() && compiledBlacklist_.isAllowed(p) && (allowReacted || !reacted)) {
                        visiblePosts.push_back(p);
                      }
                    }
                    for (auto &w : settings_.watched) {
                      if (w.name == tagName) {
                        const bool firstSync = (w.checkpoint == 0);
                        applyWatchedPage(w, visiblePosts, firstSync);
                        if (firstSync && rawMaxId > w.checkpoint) w.checkpoint = rawMaxId;
                        break;
                      }
                    }
                    scheduleSettingsSave();
                    if (activePanelName_ == QLatin1String("watchlist")) refreshOpenPanel();
                  }
                  QPointer<MainWindow> guard(this);
                  QMetaObject::invokeMethod(
                      this,
                      [guard, step]() {
                        if (guard && step) (*step)();
                      },
                      Qt::QueuedConnection);
                });
  };
  (*step)();
}

void MainWindow::cancelWatchedRefresh() {
  if (watchedRefreshing_) {
    watchedRefreshing_ = false;
    watchedRefreshTags_.clear();
    ++watchedRefreshEpoch_;
    api_.cancelBackgroundSearches();
  }
}

// --- Persistence ---

void MainWindow::scheduleSettingsSave() {
  settingsDirty_ = true;
  settingsSaveTimer_.start();
}

void MainWindow::flushSettings(bool synchronous) {
  settingsSaveTimer_.stop();
  if (synchronous) {
    if (settingsDirty_) ++(*settingsWriteGen_);
    persistencePool_.waitForDone();
    if (!settingsDirty_ && settingsPersistedGen_->load() < settingsWriteGen_->load()) {
      settingsDirty_ = true;
    }
  }
  if (!settingsDirty_) return;
  if (!settingsWritable_) {
    toast_->showMessage(QStringLiteral("Could not save settings: Settings file is read-only after backup failure"));
    return;
  }

  const quint64 gen = ++(*settingsWriteGen_);
  settingsDirty_ = false;

  if (synchronous) {
    QString err;
    if (saveSettings(profileDir_, settings_, settingsWritable_, &err)) {
      settingsPersistedGen_->store(gen);
    } else {
      settingsDirty_ = true;
      toast_->showMessage(QStringLiteral("Could not save settings: ") + err);
    }
    return;
  }

  // Serialize + fsync settings.json off the GUI thread so slow disks never stall UI controls.
  const QString dir = profileDir_;
  Settings toWrite = settings_;
  const bool writable = settingsWritable_;
  auto genPtr = settingsWriteGen_;
  auto persistedPtr = settingsPersistedGen_;
  QPointer<MainWindow> guard(this);
  persistencePool_.start([guard, dir, toWrite = std::move(toWrite), writable, gen, genPtr, persistedPtr]() mutable {
    Platform::lowerWorkerThreadPriority();
    if (genPtr->load() != gen) return;
    QString err;
    const bool ok = saveSettings(dir, toWrite, writable, &err, [gen, genPtr]() { return genPtr->load() == gen; });
    if (ok) {
      persistedPtr->store(gen);
      return;
    }
    if (!guard || genPtr->load() != gen) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, gen, genPtr, err = std::move(err)]() {
          if (!guard || genPtr->load() != gen) return;
          guard->settingsDirty_ = true;
          if (!err.isEmpty()) guard->toast_->showMessage(QStringLiteral("Could not save settings: ") + err);
        },
        Qt::QueuedConnection);
  });
}

void MainWindow::flushPreferences(bool synchronous) {
  if (synchronous) {
    if (prefsDirty_) ++(*prefsWriteGen_);
    persistencePool_.waitForDone();
    if (!prefsDirty_ && prefsPersistedGen_->load() < prefsWriteGen_->load()) {
      prefsDirty_ = true;
    }
  }
  if (!prefsDirty_) return;
  if (!prefsWritable_) {
    toast_->showMessage(QStringLiteral("Could not save preferences: Preferences file is read-only after backup failure"));
    return;
  }

  const quint64 gen = ++(*prefsWriteGen_);
  prefsDirty_ = false;

  if (synchronous) {
    QString err;
    if (saveUiPreferences(profileDir_, prefs_, prefsWritable_, &err)) {
      prefsPersistedGen_->store(gen);
    } else {
      prefsDirty_ = true;
      toast_->showMessage(QStringLiteral("Could not save preferences: ") + err);
    }
    return;
  }

  // Serialize + fsync preferences.json off the GUI thread.
  const QString dir = profileDir_;
  const UiPreferences toWrite = prefs_;
  const bool writable = prefsWritable_;
  auto genPtr = prefsWriteGen_;
  auto persistedPtr = prefsPersistedGen_;
  QPointer<MainWindow> guard(this);
  persistencePool_.start([guard, dir, toWrite, writable, gen, genPtr, persistedPtr]() {
    Platform::lowerWorkerThreadPriority();
    if (genPtr->load() != gen) return;
    QString err;
    const bool ok = saveUiPreferences(dir, toWrite, writable, &err, [gen, genPtr]() { return genPtr->load() == gen; });
    if (ok) {
      persistedPtr->store(gen);
      return;
    }
    if (!guard || genPtr->load() != gen) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, gen, genPtr, err = std::move(err)]() {
          if (!guard || genPtr->load() != gen) return;
          guard->prefsDirty_ = true;
          if (!err.isEmpty()) guard->toast_->showMessage(QStringLiteral("Could not save preferences: ") + err);
        },
        Qt::QueuedConnection);
  });
}

SearchSession MainWindow::buildCurrentSession() const {
  SearchSession s;
  s.version = 1;
  s.query = submittedQuery_;
  s.draft = draftQuery_;
  s.rating = settings_.rating;
  if (sessionAccountId_) s.accountId = sessionAccountId_;
  else if (profile_ && !accountRefreshPending_) s.accountId = profile_->id;
  s.pages.reserve(pages_.size());
  for (const auto &p : pages_) s.pages.push_back({p.cursor, p.snapshotKey, p.items});
  s.nextCursor = nextCursor_;
  s.hasNextCursor = hasNextCursor_;
  s.anchor = gallery_->captureAnchor();
  s.counts = counts_;
  for (auto it = reactionOverrides_.constBegin(); it != reactionOverrides_.constEnd(); ++it) {
    s.reactions.push_back(*it);
  }
  return s;
}

void MainWindow::scheduleSessionSave() {
  sessionDirty_ = true;
  sessionSaveTimer_.start();
}

void MainWindow::flushSession(bool synchronous) {
  sessionSaveTimer_.stop();
  if (synchronous) {
    if (sessionDirty_) ++(*sessionWriteGen_);
    persistencePool_.waitForDone();
    if (!sessionDirty_ && persistedWriteGen_->load() < sessionWriteGen_->load()) {
      sessionDirty_ = true;
    }
  }
  if (!sessionDirty_) return;
  // Preserve previous committed session if a replacement search hasn't committed its first page yet!
  const SearchSession toWrite = pages_.isEmpty() && committedSession_.has_value()
                                    ? *committedSession_
                                    : buildCurrentSession();
  if (toWrite.query.isEmpty() || toWrite.pages.isEmpty()) return;
  if (!sessionWritable_) return;

  const quint64 gen = ++(*sessionWriteGen_);
  committedSession_ = toWrite;
  sessionDirty_ = false;

  QSet<QString> writtenKeys;
  for (const auto &p : toWrite.pages) {
    if (!p.snapshotKey.isEmpty()) writtenKeys.insert(p.snapshotKey);
  }

  if (synchronous) {
    if (saveSearchSession(profileDir_, toWrite, sessionWritable_)) {
      persistedWriteGen_->store(gen);
      persistedSessionSnapshotKeys_ = std::move(writtenKeys);
    } else {
      sessionDirty_ = true;
    }
    return;
  }

  // Serialize + fsync session.json off the GUI thread during scrolling so large sessions never hitch!
  const QString dir = profileDir_;
  const bool writable = sessionWritable_;
  auto genPtr = sessionWriteGen_;
  auto persistedGenPtr = persistedWriteGen_;
  QPointer<MainWindow> guard(this);
  persistencePool_.start([guard, dir, toWrite, writtenKeys = std::move(writtenKeys), writable, gen, genPtr,
                          persistedGenPtr]() mutable {
    Platform::lowerWorkerThreadPriority();
    if (genPtr->load() != gen) return;
    const bool ok = saveSearchSession(dir, toWrite, writable, nullptr,
                                      [gen, genPtr]() { return genPtr->load() == gen; });
    if (ok) persistedGenPtr->store(gen);
    if (!guard) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, ok, gen, genPtr, writtenKeys = std::move(writtenKeys)]() mutable {
          if (!guard || genPtr->load() != gen) return;
          if (ok) guard->persistedSessionSnapshotKeys_ = std::move(writtenKeys);
          else guard->sessionDirty_ = true;
        },
        Qt::QueuedConnection);
  });
}

void MainWindow::scheduleDownloadsSave() {
  downloadsDirty_ = true;
  downloadsSaveTimer_.start();
}

void MainWindow::flushDownloads(bool synchronous) {
  downloadsSaveTimer_.stop();
  if (synchronous) {
    if (downloadsDirty_) ++(*downloadsWriteGen_);
    persistencePool_.waitForDone();
    if (!downloadsDirty_ && downloadsPersistedGen_->load() < downloadsWriteGen_->load()) {
      downloadsDirty_ = true;
    }
  }
  if (!downloadsDirty_ || !downloadsWritable_) return;

  const quint64 gen = ++(*downloadsWriteGen_);
  downloadsDirty_ = false;

  if (synchronous) {
    if (saveDownloads(profileDir_, downloads_.jobs(), downloadsWritable_)) {
      downloadsPersistedGen_->store(gen);
    } else {
      downloadsDirty_ = true;
    }
    return;
  }

  // Serialize + fsync downloads.json off the GUI thread so progress/completion ticks never stall the UI.
  const QString dir = profileDir_;
  QVector<DownloadJob> toWrite = downloads_.jobs();
  const bool writable = downloadsWritable_;
  auto genPtr = downloadsWriteGen_;
  auto persistedPtr = downloadsPersistedGen_;
  QPointer<MainWindow> guard(this);
  persistencePool_.start([guard, dir, toWrite = std::move(toWrite), writable, gen, genPtr, persistedPtr]() mutable {
    Platform::lowerWorkerThreadPriority();
    if (genPtr->load() != gen) return;
    const bool ok = saveDownloads(dir, toWrite, writable, nullptr,
                                  [gen, genPtr]() { return genPtr->load() == gen; });
    if (ok) {
      persistedPtr->store(gen);
      return;
    }
    if (!guard || genPtr->load() != gen) return;
    QMetaObject::invokeMethod(
        guard,
        [guard, gen, genPtr]() {
          if (!guard || genPtr->load() != gen) return;
          guard->downloadsDirty_ = true;
        },
        Qt::QueuedConnection);
  });
}

// --- Events ---

void MainWindow::showEvent(QShowEvent *ev) {
  QMainWindow::showEvent(ev);
  if (layout()) layout()->activate();
  updateTopbarChrome();
}

void MainWindow::changeEvent(QEvent *ev) {
  QMainWindow::changeEvent(ev);
  if (ev->type() == QEvent::ApplicationPaletteChange || ev->type() == QEvent::PaletteChange) {
    Platform::invalidateCachedDisplayPrefs();
    if (settings_.theme == ThemeMode::System) applyTheme();
  } else if (ev->type() == QEvent::ApplicationActivate) {
    Platform::invalidateCachedDisplayPrefs();
  } else if (ev->type() == QEvent::WindowStateChange) {
    const bool full = (windowState() & Qt::WindowFullScreen) != 0;
    if (windowControlsPill_) {
      windowControlsPill_->setMaximized(isMaximized());
    }
    if (searchPillLayout_) {
      const int leftPad = (!full && Platform::isMacTrafficLightInsetNeeded()) ? 80 : 9;
      searchPillLayout_->setContentsMargins(leftPad, 2, 4, 2);
      updateTopbarChrome();
    }
  }
}

void MainWindow::resizeEvent(QResizeEvent *ev) {
  QMainWindow::resizeEvent(ev);
  updateTopbarChrome();
}

void MainWindow::closeEvent(QCloseEvent *ev) {
  // Fix backend bug #3: flush ALL pending settings, preferences, session, and downloads synchronously on exit!
  flushSettings(true);
  flushPreferences(true);
  flushSession(true);
  flushDownloads(true);
  QMainWindow::closeEvent(ev);
}

void MainWindow::keyPressEvent(QKeyEvent *ev) {
  if (ev->key() == Qt::Key_Escape) {
    if (suggestionsBox_->isVisible()) {
      hideSuggestions();
      ev->accept();
      return;
    }
    if (!activePanelName_.isEmpty()) {
      const bool closing = (activePopover_ && activePopover_->isClosing()) ||
                           (menuPopover_ && menuPopover_->isClosing());
      if (!closing && activePanelOrigin_ == QLatin1String("menu") && activePanelName_ != QLatin1String("menu")) {
        togglePanel(QStringLiteral("menu"), QStringLiteral("menu"));
      } else {
        closeAllPanels();
      }
      ev->accept();
      return;
    }
    if (viewer_->isOpen()) {
      viewer_->closeViewer();
      ev->accept();
      return;
    }
    if (searchEdit_->hasFocus()) {
      searchEdit_->clearFocus();
      searchExpanded_ = !searchEdit_->text().isEmpty();
      updateTopbarChrome();
      gallery_->setFocus();
      ev->accept();
      return;
    }
  }

  if (!searchEdit_->hasFocus() && activePanelName_.isEmpty()) {
    if ((ev->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier)) == Qt::NoModifier && ev->key() == Qt::Key_Slash) {
      if (viewer_->isOpen()) viewer_->closeViewer();
      searchExpanded_ = true;
      updateTopbarChrome();
      searchEdit_->setFocus();
      searchEdit_->selectAll();
      ev->accept();
      return;
    }
    if ((ev->modifiers() & ~(Qt::ShiftModifier | Qt::KeypadModifier)) == Qt::NoModifier && ev->key() == Qt::Key_Question && !viewer_->isOpen()) {
      togglePanel(QStringLiteral("shortcuts"), QStringLiteral("menu"));
      ev->accept();
      return;
    }
  }
  QMainWindow::keyPressEvent(ev);
}

void MainWindow::mousePressEvent(QMouseEvent *ev) {
  if (ev->button() == Qt::LeftButton && ev->position().y() < 40.0) {
    Platform::startWindowDrag(this);
    return;
  }
  QMainWindow::mousePressEvent(ev);
}

void MainWindow::mouseDoubleClickEvent(QMouseEvent *ev) {
  if (ev->button() == Qt::LeftButton && ev->position().y() < 40.0) {
    Platform::titleBarDoubleClick(this);
    return;
  }
  QMainWindow::mouseDoubleClickEvent(ev);
}

bool MainWindow::eventFilter(QObject *obj, QEvent *ev) {
  if (obj == centralWidget() && ev->type() == QEvent::Resize) {
    layoutOverlays();
    return false;
  }
  if (obj == searchEdit_) {
    if (ev->type() == QEvent::FocusIn) {
      searchExpanded_ = true;
      updateTopbarChrome();
    } else if (ev->type() == QEvent::FocusOut) {
      QTimer::singleShot(120, this, [this]() {
        if (!searchEdit_->hasFocus()) {
          hideSuggestions();
          // Don't collapse search pill while a toolbar- or menu-anchored popover is open (prevents anchor jump).
          if (activePanelOrigin_ != QLatin1String("toolbar") && activePanelOrigin_ != QLatin1String("menu")) {
            searchExpanded_ = !searchEdit_->text().isEmpty();
            updateTopbarChrome();
          }
        }
      });
    } else if (ev->type() == QEvent::KeyPress && suggestionsBox_->isVisible()) {
      auto *ke = static_cast<QKeyEvent *>(ev);
      const int count = suggestionsList_->count();
      if (count > 0) {
        if (ke->key() == Qt::Key_Down) {
          const int next = (suggestionsList_->currentRow() + 1) % count;
          suggestionsList_->setCurrentRow(next);
          return true;
        }
        if (ke->key() == Qt::Key_Up) {
          const int cur = suggestionsList_->currentRow();
          const int prev = (cur <= 0 ? count - 1 : cur - 1);
          suggestionsList_->setCurrentRow(prev);
          return true;
        }
        if (ke->key() == Qt::Key_Tab) {
          const int row = suggestionsList_->currentRow() >= 0 ? suggestionsList_->currentRow() : 0;
          if (row < suggestions_.size()) applySuggestion(suggestions_[row].name);
          return true;
        }
      }
    }
  }
  return QMainWindow::eventFilter(obj, ev);
}

#ifdef LIBFURRY_QA
QJsonObject MainWindow::qaState() const {
  QWidget *fw = focusWidget();
  return {
      {QStringLiteral("query"), submittedQuery_},
      {QStringLiteral("draft"), draftQuery_},
      {QStringLiteral("rating"), ratingFilterToString(settings_.rating)},
      {QStringLiteral("gridStyle"), gridStyleToString(settings_.gridStyle)},
      {QStringLiteral("columns"), settings_.columns},
      {QStringLiteral("effectiveColumns"), gallery_->effectiveColumns()},
      {QStringLiteral("theme"), themeModeToString(settings_.theme)},
      {QStringLiteral("isLight"), Theme::isLight()},
      {QStringLiteral("loading"), loadingSearch_},
      {QStringLiteral("slotCount"), flatSlots_.size()},
      {QStringLiteral("pageCount"), pages_.size()},
      {QStringLiteral("focusedIndex"), gallery_->focusedIndex()},
      {QStringLiteral("focusWidget"), fw ? QString::fromLatin1(fw->metaObject()->className()) : QString()},
      {QStringLiteral("viewerOpen"), viewer_->isOpen()},
      {QStringLiteral("viewerPostId"), double(viewer_->currentPostId())},
      {QStringLiteral("viewerZoom"), viewer_->currentZoom()},
      {QStringLiteral("viewerSideMode"), viewer_->sideModeName()},
      {QStringLiteral("viewerMediaError"), viewer_->hasMediaError()},
      {QStringLiteral("viewerNextBtnX"), viewer_->nextButtonX()},
      {QStringLiteral("viewerCursor"), int(viewer_->cursor().shape())},
      {QStringLiteral("activePanel"), activePanelName_},
      {QStringLiteral("searchExpanded"), searchExpanded_},
      {QStringLiteral("suggestionsVisible"), suggestionsBox_->isVisible()},
      {QStringLiteral("shimmerActive"), gallery_->isShimmerActive()},
      {QStringLiteral("searchPillX"), searchPill_->x()},
      {QStringLiteral("searchPillWidth"), searchPill_->width()},
      {QStringLiteral("gridPillX"), gridPill_->x()},
      {QStringLiteral("gridPillWidth"), gridPill_->width()},
      {QStringLiteral("windowControlsSide"),
       Platform::windowControlsSpec().side == Platform::WindowControlsSide::Left
           ? QStringLiteral("left")
           : (Platform::windowControlsSpec().side == Platform::WindowControlsSide::Right ? QStringLiteral("right")
                                                                                         : QStringLiteral("none"))},
      {QStringLiteral("windowControlsVisible"), windowControlsPill_ && windowControlsPill_->isVisible()},
      {QStringLiteral("windowControlsX"), windowControlsPill_ ? windowControlsPill_->x() : -1},
      {QStringLiteral("windowControlsWidth"), windowControlsPill_ ? windowControlsPill_->width() : 0},
      {QStringLiteral("menuBtnX"), menuBtn_->mapTo(this, QPoint(menuBtn_->width() / 2, 0)).x()},
      {QStringLiteral("gridPillX"), gridPill_->x()},
      {QStringLiteral("blacklistPaused"), prefs_.blacklistPaused},
      {QStringLiteral("blacklistCount"), blacklist_.size()},
      {QStringLiteral("bypassedBlacklistTiles"), [&]() {
         int n = 0;
         for (const auto &s : flatSlots_) {
           if (!s.bypassedBlacklistRules.isEmpty()) ++n;
         }
         return n;
       }()},
      {QStringLiteral("viewerBypassedRules"), viewer_->bypassedBlacklistRuleCount()},
      {QStringLiteral("viewerVideoBarVisible"), viewer_->isVideoBarVisible()},
      {QStringLiteral("viewerVideoPlaying"), viewer_->isVideoPlaying()},
      {QStringLiteral("viewerVideoMuted"), viewer_->isVideoMuted()},
      {QStringLiteral("viewerVideoLooping"), viewer_->isVideoLooping()},
      {QStringLiteral("viewerVideoRate"), viewer_->videoPlaybackRate()},
      {QStringLiteral("viewerVideoBuffered"), viewer_->videoBufferedFraction()},
      {QStringLiteral("downloadsCount"), downloads_.jobs().size()},
      {QStringLiteral("thumbsCached"), thumbs_.cachedCount()},
      {QStringLiteral("thumbsBytes"), double(thumbs_.memoryBytes())},
      {QStringLiteral("paintCount"), double(gallery_->paintCount())},
      {QStringLiteral("lastPaintedTiles"), gallery_->lastPaintedTiles()},
      {QStringLiteral("scrollY"), gallery_->verticalScrollBar()->value()},
      {QStringLiteral("toast"), toast_->currentMessage()},
  };
}

void MainWindow::qaSubmitSearch(const QString &query) {
  searchEdit_->setText(query);
  startSearch(query, false, true);
}

void MainWindow::qaSetGridStyle(GridStyle style) {
  settings_.gridStyle = style;
  gallery_->setGridStyle(style);
  scheduleSettingsSave();
}

void MainWindow::qaSetColumns(int cols) {
  settings_.columns = std::clamp(cols, kMinColumns, kMaxColumns);
  colSlider_->setValue(settings_.columns);
  gallery_->setRequestedColumns(settings_.columns);
  scheduleSettingsSave();
}

void MainWindow::qaSetTheme(ThemeMode mode) {
  settings_.theme = mode;
  applyTheme();
  scheduleSettingsSave();
}

void MainWindow::qaSetRating(RatingFilter r) {
  settings_.rating = r;
  scheduleSettingsSave();
  startSearch(draftQuery_, false, false);
}

void MainWindow::qaOpenViewer(qint64 postId) {
  if (postId <= 0 && !flatSlots_.isEmpty()) postId = flatSlots_[0].id;
  openViewerForPost(postId);
}

void MainWindow::qaCloseViewer() { viewer_->closeViewer(); }

void MainWindow::qaOpenPanel(const QString &name) {
  if (name.isEmpty()) closeAllPanels();
  else togglePanel(name, QStringLiteral("menu"));
}

void MainWindow::qaLoadSyntheticPages(int pageCount, const QString &thumbUrl) {
  ++searchGeneration_;
  loadingSearch_ = false;
  pages_.clear();
  seenRawIds_.clear();
  pages_.reserve(pageCount);
  for (int p = 0; p < pageCount; ++p) {
    StoredPage sp;
    sp.cursor = p == 0 ? QString() : QString::number(p + 1);
    sp.snapshotKey = QString::number(p).rightJustified(64, QLatin1Char('0'));
    QVector<std::optional<Post>> posts;
    posts.reserve(kSearchPageSize);
    sp.items.reserve(kSearchPageSize);
    for (int i = 0; i < kSearchPageSize; ++i) {
      Post post;
      post.id = 5000000 + p * kSearchPageSize + i;
      post.width = 800 + int((post.id * 137) % 1600);
      post.height = 600 + int((post.id * 251) % 1400);
      post.fileExt = QStringLiteral("png");
      post.fileUrl = thumbUrl;
      post.previewUrl = thumbUrl;
      post.previewWebp = thumbUrl;
      post.sampleUrl = thumbUrl;
      post.tags = QStringLiteral("fox wolf canine anthro solo hi_res");
      post.rating = QStringLiteral("s");
      post.score = 100;
      post.favCount = 50;
      post.uploader = QStringLiteral("artist");
      sp.items.push_back({post.id, post.ratio(), false});
      posts.push_back(std::move(post));
    }
    sp.posts = std::move(posts);
    pages_.push_back(std::move(sp));
  }
  gallery_->setLoading(false);
  rebuildFlatSlotsAndSyncGallery(false);
}
#endif

}  // namespace libfurry
