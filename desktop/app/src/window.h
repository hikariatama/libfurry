#pragma once

#include "blacklist.h"
#include "cache_storage.h"
#include "downloads.h"
#include "e621_client.h"
#include "gallery.h"
#include "panels.h"
#include "search_logic.h"
#include "storage.h"
#include "thumbs.h"
#include "types.h"
#include "updater.h"
#include "viewer.h"
#include "widgets.h"

#include <QHash>
#include <QJsonObject>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QPointer>
#include <QSet>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <memory>
#include <optional>

class QHBoxLayout;

namespace libfurry {

class MainWindow : public QMainWindow {
  Q_OBJECT
public:
  MainWindow(const QString &profileDir, const NetworkPolicy &netPolicy,
             CredentialStore::Backend credBackend = CredentialStore::Backend::PlatformDefault,
             QWidget *parent = nullptr);
  ~MainWindow() override;

  GalleryView *gallery() const { return gallery_; }

#ifdef LIBFURRY_QA
  QJsonObject qaState() const;
  void qaSubmitSearch(const QString &query);
  void qaSetGridStyle(GridStyle style);
  void qaSetColumns(int cols);
  void qaSetTheme(ThemeMode mode);
  void qaSetRating(RatingFilter r);
  void qaOpenViewer(qint64 postId);
  void qaCloseViewer();
  void qaOpenPanel(const QString &name);
  void qaLoadSyntheticPages(int pageCount, const QString &thumbUrl);
#endif

protected:
  void showEvent(QShowEvent *ev) override;
  void changeEvent(QEvent *ev) override;
  void resizeEvent(QResizeEvent *ev) override;
  void closeEvent(QCloseEvent *ev) override;
  void keyPressEvent(QKeyEvent *ev) override;
  void mousePressEvent(QMouseEvent *ev) override;
  void mouseDoubleClickEvent(QMouseEvent *ev) override;
  bool eventFilter(QObject *obj, QEvent *ev) override;

private:
  void setupUi();
  void layoutOverlays();
  void applyTheme();
  void updateTopbarChrome();
  void updateDownloadPill();
  void updateStorageBanner();

  // Search & Pagination
  void startSearch(const QString &draftInput, bool refresh = false, bool pushHistory = true);
  void loadNextPage();
  void restoreEvictedPage(int pageIndex);
  void rebuildFlatSlotsAndSyncGallery(bool preserveAnchor = false);
  void onGalleryVisibleRange(int firstIdx, int lastIdx, int effectiveCols);
  void updateEmptyState();
  QSet<QString> protectedSnapshotKeys() const;

  // Autocomplete
  void requestAutocomplete(const QString &fullText);
  void showSuggestions(const QVector<TagSuggestion> &items);
  void hideSuggestions();
  void applySuggestion(const QString &tagName);

  // Viewer & Post Actions
  void openViewerForPost(qint64 postId);
  void moveViewer(int delta);
  void fetchPostDetail(qint64 postId, bool immediate = false);
  void openAccountPanel();
  void performUpvote(qint64 postId);
  void performFavorite(qint64 postId, bool active);
  bool performDownload(qint64 postId, bool combined);
  void applyLocalReaction(qint64 postId, std::optional<int> vote, std::optional<bool> fav);
  const Post *findLoadedPost(qint64 postId) const;
  int findSlotIndex(qint64 postId) const;
  qint64 activeTargetPostId() const;

  // Popovers
  void togglePanel(const QString &name, const QString &origin);
  void closeAllPanels();
  void refreshOpenPanel();
  PanelState currentPanelState() const;
  PanelCallbacks makePanelCallbacks();

  // Account, Blacklist & Watchlist
  void restoreAccountDeferred();
  void performLogin(const QString &username, const QString &apiKey);
  void performLogout();
  void mutateBlacklist(const QVector<BlacklistRule> &nextRules);
  void syncBlacklistToServer();
  void recompileBlacklist();
  void setBlacklistPaused(bool paused);
  void setAutoUpdateEnabled(bool enabled);
  void rebuildPagesForBlacklist();
  void refreshWatchedTags();
  void cancelWatchedRefresh();

  // Persistence (coalesced off-main-thread writes; flushed synchronously on close/quit)
  void scheduleSettingsSave();
  void flushSettings(bool synchronous = false);
  void flushPreferences(bool synchronous = false);
  void scheduleSessionSave();
  void flushSession(bool synchronous = false);
  void scheduleDownloadsSave();
  void flushDownloads(bool synchronous = false);
  SearchSession buildCurrentSession() const;

  QString profileDir_;
  CredentialStore credStore_;
  CacheStorage cache_;
  E621Client api_;
  DownloadManager downloads_;
  ThumbPipeline thumbs_;

  // Persistent state & writability guards
  Settings settings_;
  bool settingsWritable_ = true;
  UiPreferences prefs_;
  bool prefsWritable_ = true;
  bool rebuildingPanel_ = false;
  bool sessionWritable_ = true;
  bool downloadsWritable_ = true;
  QStringList storageIssues_;
  bool settingsDirty_ = false;
  bool prefsDirty_ = false;
  bool sessionDirty_ = false;
  bool downloadsDirty_ = false;

  QTimer settingsSaveTimer_;
  QTimer sessionSaveTimer_;
  QTimer downloadsSaveTimer_;
  QTimer cachePruneTimer_;
  QTimer autocompleteTimer_;
  QTimer blacklistSyncTimer_;
  QTimer detailDebounceTimer_;
  QTimer accountRestoreTimer_;

  // Account state (3-counter isolation)
  std::optional<Profile> profile_;
  std::optional<qint64> sessionAccountId_;
  QString accountIssue_;
  bool accountBusy_ = false;
  bool accountRefreshPending_ = false;
  qint64 credentialGeneration_ = 1;
  qint64 accountRevision_ = 1;
  bool accountRestoreStarted_ = false;
  quint64 accountOpId_ = 0;
  CancelTokenPtr accountOpToken_;

  // Blacklist state
  QVector<BlacklistRule> blacklist_;
  CompiledBlacklist compiledBlacklist_;
  CompiledBlacklist bypassedBlacklist_;
  QString blacklistStatus_;
  QString blacklistIssue_;
  quint64 blacklistSyncVersion_ = 0;
  CancelTokenPtr blacklistSyncToken_;
  bool pendingBlacklistRebuild_ = false;

  // Search & Resident Pages state
  QString draftQuery_;
  QString submittedQuery_ = QStringLiteral("order:hot");
  quint64 searchGeneration_ = 0;
  bool loadingSearch_ = false;
  bool loadingNext_ = false;
  QString searchError_;
  QString nextPageError_;
  int consecutiveEmptyPages_ = 0;
  QVector<StoredPage> pages_;
  QVector<Slot> flatSlots_;
  QHash<qint64, int> slotIndexById_;
  QSet<qint64> seenRawIds_;
  quint64 autocompleteGen_ = 0;
  QThreadPool persistencePool_;
  std::shared_ptr<std::atomic<quint64>> settingsWriteGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> settingsPersistedGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> prefsWriteGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> prefsPersistedGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> sessionWriteGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> persistedWriteGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> downloadsWriteGen_ = std::make_shared<std::atomic<quint64>>(0);
  std::shared_ptr<std::atomic<quint64>> downloadsPersistedGen_ = std::make_shared<std::atomic<quint64>>(0);
  QSet<QString> persistedSessionSnapshotKeys_;
  QString nextCursor_;
  bool hasNextCursor_ = false;
  SearchCounts counts_;
  QHash<qint64, ReactionOverride> reactionOverrides_;
  QSet<int> restoringPages_;
  std::optional<SearchSession> committedSession_;
  int lastVisiblePageFirst_ = 0;
  int lastVisiblePageLast_ = 0;

  // Detail LRU cache (80 entries)
  QHash<qint64, PostDetail> detailCache_;
  QVector<qint64> detailOrder_;
  qint64 pendingDetailPostId_ = 0;
  CancelTokenPtr detailToken_;

  // Watchlist polling state
  bool watchedRefreshing_ = false;
  int watchedRefreshIdx_ = 0;
  quint64 watchedRefreshEpoch_ = 0;
  QStringList watchedRefreshTags_;

  // UI Widgets
  GalleryView *gallery_ = nullptr;
  ViewerOverlay *viewer_ = nullptr;
  ToastHost *toast_ = nullptr;
  UpdateBanner *updateBanner_ = nullptr;
  Updater *updater_ = nullptr;

  GlassPill *searchPill_ = nullptr;
  QHBoxLayout *searchPillLayout_ = nullptr;
  QLabel *logoLabel_ = nullptr;
  IconButton *searchTriggerBtn_ = nullptr;
  QLineEdit *searchEdit_ = nullptr;
  IconButton *clearSearchBtn_ = nullptr;
  QWidget *barSep_ = nullptr;
  IconButton *blacklistBtn_ = nullptr;
  IconButton *historyBtn_ = nullptr;
  IconButton *ratingBtn_ = nullptr;
  IconButton *refreshBtn_ = nullptr;
  IconButton *menuBtn_ = nullptr;

  GlassPill *gridPill_ = nullptr;
  IconButton *gridStyleBtn_ = nullptr;
  ColumnSlider *colSlider_ = nullptr;
  QLabel *colLabel_ = nullptr;

  WindowControlsPill *windowControlsPill_ = nullptr;
  QVector<QWidget *> resizeGrips_;

  QWidget *suggestionsBox_ = nullptr;
  QListWidget *suggestionsList_ = nullptr;
  QVector<TagSuggestion> suggestions_;

  QWidget *footerBar_ = nullptr;
  QWidget *dragStrip_ = nullptr;
  ShortcutHint *favoriteHint_ = nullptr;
  ShortcutHint *keysBtn_ = nullptr;
  GlassPill *shortcutStrip_ = nullptr;
  PillButton *storageIssueBtn_ = nullptr;
  PillButton *toTopBtn_ = nullptr;
  PillButton *downloadStatusBtn_ = nullptr;

  QPointer<Popover> menuPopover_;
  QPointer<Popover> activePopover_;
  QString activePanelName_;
  QString activePanelOrigin_;
  bool searchExpanded_ = false;
};

}  // namespace libfurry
