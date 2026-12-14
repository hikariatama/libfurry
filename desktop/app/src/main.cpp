#include "network.h"
#include "platform.h"
#include "storage.h"
#include "theme.h"
#include "window.h"
#ifdef LIBFURRY_QA
#include "qa.h"
#endif

#include <QApplication>
#include <QColorSpace>
#include <QDir>
#include <QIcon>
#include <QSurfaceFormat>
#include <algorithm>
#include <cstdio>

#ifndef Q_OS_WIN
#include <sys/resource.h>
#ifdef Q_OS_MACOS
#include <sys/sysctl.h>
#endif
static void raiseFileDescriptorLimit() {
  struct rlimit limit {};
  if (getrlimit(RLIMIT_NOFILE, &limit) != 0) return;
  rlim_t target = 10240;
#ifdef Q_OS_MACOS
  int maxPerProc = 0;
  size_t len = sizeof(maxPerProc);
  if (sysctlbyname("kern.maxfilesperproc", &maxPerProc, &len, nullptr, 0) == 0 && maxPerProc > 0) {
    target = std::min<rlim_t>(target, rlim_t(maxPerProc));
  }
#endif
  if (limit.rlim_max != RLIM_INFINITY) target = std::min(target, limit.rlim_max);
  if (limit.rlim_cur >= target) return;
  limit.rlim_cur = target;
  setrlimit(RLIMIT_NOFILE, &limit);
}
#endif

int main(int argc, char **argv) {
  for (int i = 1; i < argc; ++i) {
    if (qstrcmp(argv[i], "--profile") == 0 || qstrcmp(argv[i], "--api-base") == 0) {
      ++i;
      continue;
    }
    if (qstrcmp(argv[i], "--version") == 0) {
      std::fprintf(stdout, "%s\n", LIBFURRY_VERSION);
      return 0;
    }
    if (qstrcmp(argv[i], "--print-default-paths") == 0) {
      std::fprintf(stdout, "profile=%s\n", qPrintable(libfurry::CredentialStore::defaultProfileDir()));
      return 0;
    }
  }

#ifndef Q_OS_WIN
  raiseFileDescriptorLimit();
#endif

  QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
  fmt.setColorSpace(QColorSpace::SRgb);
  QSurfaceFormat::setDefaultFormat(fmt);

  // A native video surface must not turn its sibling widgets native as well.
  QApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
  QApplication app(argc, argv);
  QApplication::setApplicationName(QStringLiteral("libfurry"));
  QApplication::setApplicationVersion(QStringLiteral(LIBFURRY_VERSION));
  QApplication::setOrganizationDomain(QStringLiteral("local.e322.mac"));
#ifndef Q_OS_MACOS
  // macOS takes the Dock icon from the bundle's AppIcon.icns, which carries the system margins;
  // overriding it at runtime with the full-bleed PNG makes the Dock icon oversized.
  QApplication::setWindowIcon(QIcon(QStringLiteral(":/window-icon.png")));
#endif

  libfurry::Theme::applyApplicationStyle();
  libfurry::Theme::applyApplicationFont();

  QString profileDir;
  libfurry::NetworkPolicy netPolicy;
  auto credBackend = libfurry::CredentialStore::Backend::PlatformDefault;

  const QStringList args = QCoreApplication::arguments();
  for (int i = 1; i < args.size(); ++i) {
    if (args[i] == QLatin1String("--profile")) {
      if (i + 1 >= args.size() || args[i + 1].trimmed().isEmpty()) {
        std::fprintf(stderr, "Error: --profile requires a non-empty directory path\n");
        return 2;
      }
      profileDir = QDir::cleanPath(QDir(args[++i]).absolutePath());
      credBackend = libfurry::CredentialStore::Backend::FileOnly;
    }
#ifdef LIBFURRY_QA
    else if (args[i] == QLatin1String("--api-base")) {
      if (i + 1 >= args.size() || args[i + 1].trimmed().isEmpty()) {
        std::fprintf(stderr, "Error: --api-base requires a valid URL\n");
        return 2;
      }
      const QUrl u(args[++i]);
      const QString scheme = u.scheme().toLower();
      const QString host = u.host().toLower();
      const bool loopbackHost = (host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost") ||
                                 host == QLatin1String("::1"));
      if (!u.isValid() || u.isRelative() || (scheme != QLatin1String("http") && scheme != QLatin1String("https")) ||
          !u.userInfo().isEmpty() || !loopbackHost) {
        std::fprintf(stderr, "Error: --api-base must be a loopback http(s) URL\n");
        return 2;
      }
      netPolicy.apiBaseOverride = u;
      netPolicy.mediaBaseOverride = u;
    }
#endif
  }

#ifdef LIBFURRY_QA
  int qaPort = 0;
  if (qEnvironmentVariableIsSet("LIBFURRY_QA_PORT")) {
    bool ok = false;
    qaPort = qEnvironmentVariable("LIBFURRY_QA_PORT").trimmed().toInt(&ok, 10);
    if (!ok || qaPort < 1 || qaPort > 65535) {
      std::fprintf(stderr, "Error: LIBFURRY_QA_PORT must be a base-10 TCP port in 1..65535\n");
      return 2;
    }
  }
#endif

  if (profileDir.isEmpty()) {
    profileDir = libfurry::CredentialStore::defaultProfileDir();
  }
  QDir().mkpath(profileDir);

  libfurry::MainWindow window(profileDir, netPolicy, credBackend);

#ifdef LIBFURRY_QA
  if (qaPort > 0) {
    auto *qaDriver = new libfurry::QaDriver(&window, quint16(qaPort), &window);
    if (!qaDriver->isListening()) {
      std::fprintf(stderr, "Error: failed to bind QA driver on 127.0.0.1:%d\n", qaPort);
      return 2;
    }
  }
#endif

  window.show();
  return app.exec();
}
