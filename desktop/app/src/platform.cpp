#include "platform.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QPalette>
#include <QProcess>
#include <QRegularExpression>
#include <QStyleHints>
#include <QSysInfo>
#include <QTextStream>
#include <QThread>
#include <QUrl>
#include <QWidget>
#include <QWindow>

#ifdef Q_OS_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(Q_OS_LINUX)
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <sys/resource.h>
#endif

namespace libfurry::Platform {

namespace {

QVector<WindowControlButton> parseGnomeSide(const QString &part) {
  QVector<WindowControlButton> out;
  const QStringList tokens = part.split(QLatin1Char(','), Qt::SkipEmptyParts);
  for (QString tok : tokens) {
    tok = tok.trimmed().toLower();
    if (tok == QLatin1String("minimize") || tok == QLatin1String("min")) {
      if (!out.contains(WindowControlButton::Minimize)) out.push_back(WindowControlButton::Minimize);
    } else if (tok == QLatin1String("maximize") || tok == QLatin1String("max")) {
      if (!out.contains(WindowControlButton::Maximize)) out.push_back(WindowControlButton::Maximize);
    } else if (tok == QLatin1String("close")) {
      if (!out.contains(WindowControlButton::Close)) out.push_back(WindowControlButton::Close);
    }
  }
  return out;
}

WindowControlsSpec pickFromSides(const QVector<WindowControlButton> &left, const QVector<WindowControlButton> &right,
                                 bool frameless) {
  WindowControlsSpec spec;
  spec.frameless = frameless;
  const bool closeLeft = left.contains(WindowControlButton::Close);
  const bool closeRight = right.contains(WindowControlButton::Close);
  if (closeLeft && !closeRight) {
    spec.side = WindowControlsSide::Left;
    spec.buttons = left;
  } else if (closeRight) {
    spec.side = WindowControlsSide::Right;
    spec.buttons = right;
  } else if (!left.isEmpty()) {
    spec.side = WindowControlsSide::Left;
    spec.buttons = left;
  } else if (!right.isEmpty()) {
    spec.side = WindowControlsSide::Right;
    spec.buttons = right;
  }
  return spec;
}

WindowControlsSpec parseGnomeLayoutString(QString raw, bool frameless) {
  raw = raw.trimmed();
  if ((raw.startsWith(QLatin1Char('\'')) && raw.endsWith(QLatin1Char('\''))) ||
      (raw.startsWith(QLatin1Char('"')) && raw.endsWith(QLatin1Char('"')))) {
    raw = raw.mid(1, raw.size() - 2).trimmed();
  }
  const int colon = raw.indexOf(QLatin1Char(':'));
  if (colon < 0) return {};
  return pickFromSides(parseGnomeSide(raw.left(colon)), parseGnomeSide(raw.mid(colon + 1)), frameless);
}

#ifdef Q_OS_LINUX
QString xdgConfigHome() {
  const QString env = qEnvironmentVariable("XDG_CONFIG_HOME").trimmed();
  return env.isEmpty() ? QDir::home().filePath(QStringLiteral(".config")) : env;
}

QVector<WindowControlButton> parseKwinButtons(const QString &chars) {
  QVector<WindowControlButton> out;
  for (const QChar c : chars) {
    if (c == QLatin1Char('I') && !out.contains(WindowControlButton::Minimize)) out.push_back(WindowControlButton::Minimize);
    else if (c == QLatin1Char('A') && !out.contains(WindowControlButton::Maximize)) out.push_back(WindowControlButton::Maximize);
    else if (c == QLatin1Char('X') && !out.contains(WindowControlButton::Close)) out.push_back(WindowControlButton::Close);
  }
  return out;
}

QVector<WindowControlButton> parseXfceButtons(const QString &chars) {
  QVector<WindowControlButton> out;
  for (const QChar c : chars) {
    if (c == QLatin1Char('H') && !out.contains(WindowControlButton::Minimize)) out.push_back(WindowControlButton::Minimize);
    else if (c == QLatin1Char('M') && !out.contains(WindowControlButton::Maximize)) out.push_back(WindowControlButton::Maximize);
    else if (c == QLatin1Char('C') && !out.contains(WindowControlButton::Close)) out.push_back(WindowControlButton::Close);
  }
  return out;
}

WindowControlsSpec detectKdeWindowControls() {
  QFile f(QDir(xdgConfigHome()).filePath(QStringLiteral("kwinrc")));
  if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
  QTextStream in(&f);
  bool inSection = false;
  QString leftRaw, rightRaw;
  bool foundAny = false;
  while (!in.atEnd()) {
    const QString line = in.readLine().trimmed();
    if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;
    if (line.startsWith(QLatin1Char('['))) {
      inSection = (line == QLatin1String("[org.kde.kdecoration2]"));
      continue;
    }
    if (!inSection) continue;
    const int eq = line.indexOf(QLatin1Char('='));
    if (eq <= 0) continue;
    const QString k = line.left(eq).trimmed();
    const QString v = line.mid(eq + 1).trimmed();
    if (k == QLatin1String("ButtonsOnLeft")) { leftRaw = v; foundAny = true; }
    else if (k == QLatin1String("ButtonsOnRight")) { rightRaw = v; foundAny = true; }
  }
  if (!foundAny) return {};
  return pickFromSides(parseKwinButtons(leftRaw), parseKwinButtons(rightRaw), true);
}

WindowControlsSpec detectXfceWindowControls() {
  QFile f(QDir(xdgConfigHome()).filePath(QStringLiteral("xfce4/xfconf/xfce-perchannel-xml/xfwm4.xml")));
  if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
  const QString xml = QString::fromUtf8(f.read(256 * 1024));
  static const QRegularExpression rx(
      QStringLiteral(R"(name\s*=\s*["']button_layout["'][^>]*value\s*=\s*["']([^"']+)["'])"));
  const auto m = rx.match(xml);
  if (!m.hasMatch()) return {};
  const QString val = m.captured(1);
  const int bar = val.indexOf(QLatin1Char('|'));
  if (bar < 0) return {};
  return pickFromSides(parseXfceButtons(val.left(bar)), parseXfceButtons(val.mid(bar + 1)), true);
}

WindowControlsSpec detectGtkIniWindowControls() {
  const QString cfg = xdgConfigHome();
  for (const char *rel : {"gtk-4.0/settings.ini", "gtk-3.0/settings.ini"}) {
    QFile f(QDir(cfg).filePath(QString::fromLatin1(rel)));
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) continue;
    QTextStream in(&f);
    while (!in.atEnd()) {
      const QString line = in.readLine().trimmed();
      if (line.startsWith(QLatin1String("gtk-decoration-layout"))) {
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq > 0) {
          const auto spec = parseGnomeLayoutString(line.mid(eq + 1), true);
          if (spec.side != WindowControlsSide::None) return spec;
        }
      }
    }
  }
  return {};
}

WindowControlsSpec detectLinuxWindowControls() {
  const bool interactive = (QGuiApplication::platformName() != QLatin1String("offscreen")) &&
                           (!qEnvironmentVariableIsEmpty("DISPLAY") || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"));
  const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP").toLower();

  if (desktop.contains(QLatin1String("kde")) || desktop.contains(QLatin1String("plasma"))) {
    const auto kde = detectKdeWindowControls();
    if (kde.side != WindowControlsSide::None) return kde;
  } else if (desktop.contains(QLatin1String("xfce"))) {
    const auto xfce = detectXfceWindowControls();
    if (xfce.side != WindowControlsSide::None) return xfce;
  }

  if (interactive) {
    QProcess proc;
    proc.start(QStringLiteral("gsettings"),
               {QStringLiteral("get"), QStringLiteral("org.gnome.desktop.wm.preferences"), QStringLiteral("button-layout")});
    if (proc.waitForFinished(250) && proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0) {
      const auto gnome = parseGnomeLayoutString(QString::fromUtf8(proc.readAllStandardOutput()), true);
      if (gnome.side != WindowControlsSide::None) return gnome;
    }
  }

  const auto gtk = detectGtkIniWindowControls();
  if (gtk.side != WindowControlsSide::None) return gtk;

  WindowControlsSpec def;
  def.frameless = true;
  def.side = WindowControlsSide::Right;
  def.buttons = {WindowControlButton::Minimize, WindowControlButton::Maximize, WindowControlButton::Close};
  return def;
}
#endif

}  // namespace

WindowControlsSpec parseWindowControlsOverride(const QString &raw) {
  const QString val = raw.trimmed().toLower();
  WindowControlsSpec spec;
  if (val.isEmpty()) return spec;
  if (val == QLatin1String("native")) {
    spec.frameless = false;
    spec.side = WindowControlsSide::None;
    return spec;
  }
  if (val == QLatin1String("none") || val == QLatin1String("off") || val == QLatin1String("hidden")) {
    spec.frameless = true;
    spec.side = WindowControlsSide::None;
    return spec;
  }
  if (val == QLatin1String("left")) {
    spec.frameless = true;
    spec.side = WindowControlsSide::Left;
    spec.buttons = {WindowControlButton::Close, WindowControlButton::Minimize, WindowControlButton::Maximize};
    return spec;
  }
  if (val == QLatin1String("right")) {
    spec.frameless = true;
    spec.side = WindowControlsSide::Right;
    spec.buttons = {WindowControlButton::Minimize, WindowControlButton::Maximize, WindowControlButton::Close};
    return spec;
  }
  if (val.contains(QLatin1Char(':'))) {
    return parseGnomeLayoutString(raw, true);
  }
  return spec;
}

QString shortcutLabel(const QString &key) {
#ifdef Q_OS_MACOS
  return QStringLiteral("⌘") + key;
#else
  return QStringLiteral("Ctrl+") + key;
#endif
}

QString shortcutSpacedLabel(const QString &key) {
#ifdef Q_OS_MACOS
  return QStringLiteral("⌘ ") + key;
#else
  return QStringLiteral("Ctrl+") + key;
#endif
}

bool openExternalPostUrl(qint64 postId) {
  if (postId <= 0) return false;
  return QDesktopServices::openUrl(QUrl(QStringLiteral("https://e621.net/posts/%1").arg(postId)));
}

QString platformKey() {
  const QString arch = QSysInfo::buildCpuArchitecture() == QLatin1String("arm64")
                           ? QStringLiteral("aarch64")
                           : QStringLiteral("x86_64");
#ifdef Q_OS_MACOS
  return QStringLiteral("darwin-") + arch;
#elif defined(Q_OS_WIN)
  return QStringLiteral("windows-") + arch;
#else
  return (qEnvironmentVariableIsSet("APPIMAGE") ? QStringLiteral("linux-appimage-") : QStringLiteral("linux-")) + arch;
#endif
}

InstallInfo installInfo() {
  InstallInfo info;
  const QString appDir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_MACOS
  QDir bundle(appDir);
  if (bundle.dirName() == QLatin1String("MacOS") && bundle.cdUp() && bundle.dirName() == QLatin1String("Contents") &&
      bundle.cdUp() && bundle.dirName().endsWith(QLatin1String(".app"))) {
    info.install = bundle.absolutePath();
    info.probe = QStringLiteral("Contents/MacOS/libfurry-update-helper");
    info.kind = QStringLiteral("tar.gz");
    info.relaunch = {QStringLiteral("/usr/bin/open"), QStringLiteral("-n"), info.install};
    if (qEnvironmentVariableIsSet("LIBFURRY_UPDATE_DIRECT_RELAUNCH")) {
      info.relaunch = {QCoreApplication::applicationFilePath()};
    }
    if (info.install.contains(QLatin1String("/AppTranslocation/")) || info.install.startsWith(QLatin1String("/Volumes/"))) {
      info.unavailableReason = QStringLiteral("translocated");
    }
  } else {
    info.install = appDir;
    info.probe = QStringLiteral("libfurry-update-helper");
    info.kind = QStringLiteral("tar.gz");
    info.relaunch = {QCoreApplication::applicationFilePath()};
    info.unavailableReason = QStringLiteral("unbundled");
  }
#elif defined(Q_OS_WIN)
  info.install = appDir;
  info.probe = QStringLiteral("libfurry-update-helper.exe");
  info.kind = QStringLiteral("tar.gz");
  info.relaunch = {QDir(appDir).filePath(QFileInfo(QCoreApplication::applicationFilePath()).fileName())};
#else
  if (const QString image = qEnvironmentVariable("APPIMAGE").trimmed(); !image.isEmpty()) {
    info.install = image;
    info.kind = QStringLiteral("appimage");
    info.relaunch = {image};
  } else {
    info.install = QFileInfo(appDir).fileName() == QLatin1String("bin") ? QFileInfo(appDir).absolutePath() : appDir;
    info.probe = QDir(info.install).relativeFilePath(QDir(appDir).filePath(QStringLiteral("libfurry-update-helper")));
    info.kind = QStringLiteral("tar.gz");
    info.relaunch = {QCoreApplication::applicationFilePath()};
    if (info.install.startsWith(QLatin1String("/usr/")) || info.install.startsWith(QLatin1String("/opt/"))) {
      info.unavailableReason = QStringLiteral("packaged");
    }
  }
#endif
  if (info.unavailableReason.isEmpty() && !info.install.isEmpty() &&
      !QFileInfo(QFileInfo(info.install).absolutePath()).isWritable()) {
    info.unavailableReason = QStringLiteral("readonly");
  }
  return info;
}

#ifndef Q_OS_MACOS
WindowControlsSpec windowControlsSpec() {
  static const WindowControlsSpec cached = []() -> WindowControlsSpec {
    const QString env = qEnvironmentVariable("LIBFURRY_WINDOW_CONTROLS").trimmed();
    if (!env.isEmpty()) return parseWindowControlsOverride(env);
#ifdef Q_OS_WIN
    WindowControlsSpec win;
    win.frameless = true;
    win.side = WindowControlsSide::Right;
    win.buttons = {WindowControlButton::Minimize, WindowControlButton::Maximize, WindowControlButton::Close};
    return win;
#elif defined(Q_OS_LINUX)
    return detectLinuxWindowControls();
#else
    WindowControlsSpec def;
    def.frameless = true;
    def.side = WindowControlsSide::Right;
    def.buttons = {WindowControlButton::Minimize, WindowControlButton::Maximize, WindowControlButton::Close};
    return def;
#endif
  }();
  return cached;
}

void configureWindowChrome(QWidget *window) {
  if (!window) return;
  const auto spec = windowControlsSpec();
  if (!spec.frameless) return;
  window->setWindowFlags(window->windowFlags() | Qt::FramelessWindowHint | Qt::WindowSystemMenuHint |
                         Qt::WindowMinimizeButtonHint | Qt::WindowMaximizeButtonHint | Qt::WindowCloseButtonHint);
#ifdef Q_OS_WIN
  // Request native Windows 11 rounded corners and drop shadow on the frameless top-level window.
  if (HWND hwnd = reinterpret_cast<HWND>(window->winId())) {
    using DwmSetWindowAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
      if (auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
        constexpr DWORD kDwmwaWindowCornerPreference = 33;
        constexpr DWORD kDwmwcpRound = 2;
        fn(hwnd, kDwmwaWindowCornerPreference, &kDwmwcpRound, sizeof(kDwmwcpRound));
      }
      FreeLibrary(dwm);
    }
  }
#endif
}

void layoutWindowControls(QWidget *) {}

void startWindowDrag(QWidget *window) {
  if (window && window->windowHandle() && !window->isFullScreen()) {
    window->windowHandle()->startSystemMove();
  }
}

void titleBarDoubleClick(QWidget *window) {
  if (!window || window->isFullScreen()) return;
  if (window->isMaximized()) window->showNormal();
  else window->showMaximized();
}

bool isMacTrafficLightInsetNeeded() { return false; }

bool systemPrefersLightTheme() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  if (auto *hints = QGuiApplication::styleHints()) {
    const auto scheme = hints->colorScheme();
    if (scheme != Qt::ColorScheme::Unknown) return scheme == Qt::ColorScheme::Light;
  }
#endif
  return QGuiApplication::palette().color(QPalette::Window).lightness() > 128;
}

bool reduceMotionEnabled() {
  static const bool reduced = []() {
    if (qEnvironmentVariableIntValue("LIBFURRY_REDUCE_MOTION") != 0) return true;
#ifdef Q_OS_WIN
    BOOL enabled = TRUE;
    return SystemParametersInfoW(0x1042 /* SPI_GETCLIENTAREAANIMATION */, 0, &enabled, 0) && !enabled;
#elif defined(Q_OS_LINUX)
    if (QGuiApplication::platformName() != QLatin1String("offscreen") &&
        (!qEnvironmentVariableIsEmpty("DISPLAY") || !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))) {
      QProcess proc;
      proc.start(QStringLiteral("gsettings"),
                 {QStringLiteral("get"), QStringLiteral("org.gnome.desktop.interface"), QStringLiteral("enable-animations")});
      return proc.waitForFinished(250) && proc.readAllStandardOutput().trimmed() == "false";
    }
    return false;
#else
    return false;
#endif
  }();
  return reduced;
}

void invalidateCachedDisplayPrefs() {}

void lowerWorkerThreadPriority() {
#ifdef Q_OS_LINUX
  setpriority(PRIO_PROCESS, 0, 5);
#elif defined(Q_OS_WIN)
  QThread::currentThread()->setPriority(QThread::LowPriority);
#endif
}

void releaseFreeMemory() {
#if defined(Q_OS_LINUX) && defined(__GLIBC__)
  malloc_trim(0);
#endif
}
#endif

}  // namespace libfurry::Platform
