#pragma once

#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

class QWidget;

namespace libfurry::Platform {

enum class WindowControlButton { Minimize, Maximize, Close };
enum class WindowControlsSide { None, Left, Right };

struct WindowControlsSpec {
  WindowControlsSide side = WindowControlsSide::None;
  QVector<WindowControlButton> buttons;
  bool frameless = false;
};

struct InstallInfo {
  QString install;
  QString probe;
  QString kind;
  QString unavailableReason;
  QStringList relaunch;
};

WindowControlsSpec windowControlsSpec();
WindowControlsSpec parseWindowControlsOverride(const QString &raw);
void configureWindowChrome(QWidget *window);
void layoutWindowControls(QWidget *window);
void startWindowDrag(QWidget *window);
void titleBarDoubleClick(QWidget *window);
bool isMacTrafficLightInsetNeeded();
QString shortcutLabel(const QString &key);
QString shortcutSpacedLabel(const QString &key);
QString platformKey();
InstallInfo installInfo();
bool systemPrefersLightTheme();
bool reduceMotionEnabled();
void invalidateCachedDisplayPrefs();
void lowerWorkerThreadPriority();
void releaseFreeMemory();
bool openExternalPostUrl(qint64 postId);

}  // namespace libfurry::Platform
