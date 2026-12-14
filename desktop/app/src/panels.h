#pragma once

#include "types.h"
#include "widgets.h"
#include <QLineEdit>
#include <QVector>
#include <functional>

namespace libfurry {

struct PanelCallbacks {
  std::function<void(const QString &panelName)> openPanel;
  std::function<void()> closeAll;
  std::function<void(const QString &query)> searchQuery;
  std::function<void()> refreshSearch;
  std::function<void(RatingFilter)> setRating;
  std::function<void(ThemeMode)> setTheme;
  std::function<void()> chooseDownloadFolder;
  std::function<void(const QString &user, const QString &key)> login;
  std::function<void()> retryAccount;
  std::function<void()> logout;
  std::function<void()> refreshAccountResults;
  std::function<void(const QString &rule)> addBlacklistRule;
  std::function<void(int index)> toggleBlacklistRule;
  std::function<void(int index)> removeBlacklistRule;
  std::function<void()> retryBlacklistSync;
  std::function<void(const QString &tag)> addWatchedTag;
  std::function<void(const QString &tag)> removeWatchedTag;
  std::function<void(const QString &tag)> markWatchedRead;
  std::function<void()> refreshWatched;
  std::function<void(const QString &jobId)> cancelDownload;
  std::function<void(const QString &jobId)> retryDownload;
  std::function<void()> clearFinishedDownloads;
  std::function<void(bool paused)> setBlacklistPaused;
  std::function<void(const QString &query)> removeHistoryEntry;
  std::function<void()> clearHistory;
  std::function<void(bool enabled)> setAutoUpdate;
  std::function<void()> checkUpdates;
  std::function<void()> installUpdate;
};

struct PanelState {
  Settings settings;
  std::optional<Profile> profile;
  QString accountIssue;
  bool accountBusy = false;
  bool accountRefreshPending = false;
  QVector<BlacklistRule> blacklist;
  bool blacklistPaused = false;
  QString blacklistStatus;
  QString blacklistIssue;
  QVector<DownloadJob> downloads;
  QStringList storageIssues;
  QString activePanel;
  bool autoUpdate = true;
  QString appVersion;
  QString updateState;
  QString availableUpdateVersion;
};

Popover *buildMenuPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildHistoryPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildRatingPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildSettingsPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildAccountPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildBlacklistPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildWatchlistPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildDownloadsPopover(QWidget *host, const PanelState &state, const PanelCallbacks &cb);
Popover *buildShortcutsPopover(QWidget *host);
// Updates an active download's progress in an open downloads panel without rebuilding it.
// Returns false when the panel has to be rebuilt (status changed, row missing).
bool updateDownloadRow(Popover *pop, const DownloadJob &job);

// Colour and letter of a rating badge (S green, Q amber, E red); All has no single colour.
QColor ratingColor(RatingFilter rating);
QString ratingLetter(RatingFilter rating);
// Paints the rating badge used in the rating panel, the menu and the topbar.
void paintRatingBadge(QPainter &p, const QRectF &rect, RatingFilter rating);

}  // namespace libfurry
