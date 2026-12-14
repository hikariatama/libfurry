#ifdef LIBFURRY_QA
#include "qa.h"
#include "gallery.h"
#include "viewer.h"
#include "window.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QEnterEvent>
#include <QKeySequence>
#include <QScrollBar>
#include <QShortcut>
#include <QTcpSocket>
#include <QTest>
#include <QWheelEvent>
#include <algorithm>
#include <vector>
#ifdef Q_OS_MACOS
#include <mach/mach.h>
#endif
#ifdef Q_OS_LINUX
#include <unistd.h>
#endif

namespace libfurry {

static double processRssMb() {
#ifdef Q_OS_MACOS
  mach_task_basic_info info{};
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
    return double(info.resident_size) / (1024.0 * 1024.0);
#endif
#ifdef Q_OS_LINUX
  QFile f(QStringLiteral("/proc/self/statm"));
  if (f.open(QIODevice::ReadOnly)) {
    const QList<QByteArray> parts = f.readAll().trimmed().split(' ');
    const long pageSize = sysconf(_SC_PAGESIZE);
    const qint64 ps = pageSize > 0 ? qint64(pageSize) : 4096LL;
    if (parts.size() >= 2) return double(parts[1].toLongLong() * ps) / (1024.0 * 1024.0);
  }
#endif
  return 0.0;
}

QaDriver::QaDriver(MainWindow *window, quint16 port, QObject *parent) : QObject(parent), window_(window) {
  server_.listen(QHostAddress::LocalHost, port);
  connect(&server_, &QTcpServer::newConnection, this, &QaDriver::onConnection);
}

void QaDriver::onConnection() {
  while (QTcpSocket *sock = server_.nextPendingConnection()) {
    auto buf = std::make_shared<QByteArray>();
    auto handled = std::make_shared<bool>(false);
    QPointer<QTcpSocket> sockGuard(sock);
    connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
    auto sendError = [](QTcpSocket *s, const QByteArray &statusLine) {
      if (!s || s->state() != QAbstractSocket::ConnectedState) return;
      s->write("HTTP/1.1 " + statusLine + "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
      s->flush();
      s->disconnectFromHost();
    };
    connect(sock, &QTcpSocket::readyRead, this, [this, sockGuard, buf, handled, sendError]() {
      if (*handled || !sockGuard) return;
      constexpr qint64 kMaxQaRequestBytes = 1024 * 1024;
      const qint64 allowance = std::max<qint64>(1, kMaxQaRequestBytes - buf->size() + 1);
      buf->append(sockGuard->read(allowance));
      if (buf->size() > kMaxQaRequestBytes) {
        *handled = true;
        disconnect(sockGuard, &QTcpSocket::readyRead, this, nullptr);
        buf->clear();
        sendError(sockGuard, "413 Payload Too Large");
        return;
      }
      const int sep = buf->indexOf("\r\n\r\n");
      if (sep < 0) return;
      const QByteArray head = buf->left(sep);
      const QList<QByteArray> lines = head.split('\n');
      if (lines.isEmpty()) return;
      const QList<QByteArray> parts = lines[0].trimmed().split(' ');
      const QString path = parts.size() >= 2 ? QString::fromUtf8(parts[1]) : QStringLiteral("/");
      qint64 cl = 0;
      for (int i = 1; i < lines.size(); ++i) {
        const QByteArray l = lines[i].trimmed();
        if (l.toLower().startsWith("content-length:")) {
          bool ok = false;
          const qint64 parsed = l.mid(15).trimmed().toLongLong(&ok, 10);
          if (!ok || parsed < 0) {
            *handled = true;
            disconnect(sockGuard, &QTcpSocket::readyRead, this, nullptr);
            buf->clear();
            sendError(sockGuard, "400 Bad Request");
            return;
          }
          if (parsed > kMaxQaRequestBytes || qint64(sep) + 4 + parsed > kMaxQaRequestBytes) {
            *handled = true;
            disconnect(sockGuard, &QTcpSocket::readyRead, this, nullptr);
            buf->clear();
            sendError(sockGuard, "413 Payload Too Large");
            return;
          }
          cl = parsed;
        }
      }
      const qint64 bodyAvail = qint64(buf->size()) - qint64(sep) - 4;
      if (bodyAvail < cl) return;

      *handled = true;
      disconnect(sockGuard, &QTcpSocket::readyRead, this, nullptr);
      const QByteArray body = buf->mid(sep + 4, int(cl));
      buf->clear();

      const QJsonObject replyObj = handleCommand(path, body);
      if (!sockGuard || sockGuard->state() != QAbstractSocket::ConnectedState) return;
      const QByteArray payload = QJsonDocument(replyObj).toJson(QJsonDocument::Compact);
      QByteArray wire = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: " +
                        QByteArray::number(payload.size()) + "\r\n\r\n" + payload;
      sockGuard->write(wire);
      sockGuard->flush();
      sockGuard->disconnectFromHost();
    });
  }
}

QJsonObject QaDriver::handleCommand(const QString &path, const QByteArray &body) {
  const QJsonObject req = QJsonDocument::fromJson(body).object();

  if (path == QLatin1String("/state")) {
    return window_->qaState();
  }
  if (path == QLatin1String("/search")) {
    window_->qaSubmitSearch(req.value(QStringLiteral("query")).toString());
    return {{QStringLiteral("ok"), true}};
  }
  if (path == QLatin1String("/style")) {
    auto gs = gridStyleFromString(req.value(QStringLiteral("style")).toString());
    if (gs) window_->qaSetGridStyle(*gs);
    return {{QStringLiteral("ok"), gs.has_value()}};
  }
  if (path == QLatin1String("/columns")) {
    window_->qaSetColumns(req.value(QStringLiteral("columns")).toInt(8));
    return {{QStringLiteral("ok"), true}};
  }
  if (path == QLatin1String("/theme")) {
    auto tm = themeModeFromString(req.value(QStringLiteral("theme")).toString());
    if (tm) window_->qaSetTheme(*tm);
    return {{QStringLiteral("ok"), tm.has_value()}};
  }
  if (path == QLatin1String("/rating")) {
    auto rf = ratingFilterFromString(req.value(QStringLiteral("rating")).toString());
    if (rf) window_->qaSetRating(*rf);
    return {{QStringLiteral("ok"), rf.has_value()}};
  }
  if (path == QLatin1String("/open_viewer")) {
    window_->qaOpenViewer(qint64(req.value(QStringLiteral("postId")).toDouble(0)));
    return {{QStringLiteral("ok"), true}};
  }
  if (path == QLatin1String("/close_viewer")) {
    window_->qaCloseViewer();
    return {{QStringLiteral("ok"), true}};
  }
  if (path == QLatin1String("/panel")) {
    window_->qaOpenPanel(req.value(QStringLiteral("name")).toString());
    return {{QStringLiteral("ok"), true}};
  }
  if (path == QLatin1String("/load_synthetic_session")) {
    // Populates N pages (default 50 = 8,000 posts) with local thumb URL for apples-to-apples UI scroll benchmark!
    const int pages = req.value(QStringLiteral("pages")).toInt(50);
    const QString thumbUrl = req.value(QStringLiteral("thumbUrl")).toString();
    window_->qaLoadSyntheticPages(pages, thumbUrl);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("slots"), window_->gallery()->slotCount()}};
  }
  if (path == QLatin1String("/bench_scroll")) {
    const int steps = std::clamp(req.value(QStringLiteral("steps")).toInt(100), 1, 500);
    const int delta = req.value(QStringLiteral("stepPx")).toInt(420);
    auto *gal = window_->gallery();
    std::vector<double> times;
    times.reserve(size_t(steps));
    QElapsedTimer total;
    total.start();
    for (int i = 1; i <= steps; ++i) {
      QElapsedTimer step;
      step.start();
      gal->verticalScrollBar()->setValue(std::min(gal->verticalScrollBar()->maximum(), i * delta));
      gal->viewport()->repaint();
      QCoreApplication::processEvents();
      times.push_back(step.nsecsElapsed() / 1e6);
    }
    const double totalMs = total.nsecsElapsed() / 1e6;
    std::sort(times.begin(), times.end());
    double sum = 0.0;
    for (double t : times) sum += t;
    const double mean = times.empty() ? 0.0 : sum / double(times.size());
    const double p95 = times.empty() ? 0.0 : times[std::min(times.size() - 1, size_t(times.size() * 0.95))];
    return {
        {QStringLiteral("ok"), true},
        {QStringLiteral("totalMs"), std::round(totalMs * 100.0) / 100.0},
        {QStringLiteral("meanStepMs"), std::round(mean * 100.0) / 100.0},
        {QStringLiteral("p95StepMs"), std::round(p95 * 100.0) / 100.0},
        {QStringLiteral("tilesPainted"), gal->lastPaintedTiles()},
        {QStringLiteral("paintCount"), double(gal->paintCount())},
        {QStringLiteral("rssMb"), std::round(processRssMb() * 10.0) / 10.0},
    };
  }
  // Synthetic input for visual QA. Coordinates are window points; nothing touches the real cursor or keyboard.
  const auto targetAt = [this, &req](QPoint *local) -> QWidget * {
    const QPoint pos(req.value(QStringLiteral("x")).toInt(), req.value(QStringLiteral("y")).toInt());
    QWidget *w = window_->childAt(pos);
    if (!w) w = window_;
    *local = w->mapFrom(window_, pos);
    return w;
  };
  if (path == QLatin1String("/click")) {
    QPoint local;
    QWidget *w = targetAt(&local);
    const QString targetClass = QString::fromLatin1(w->metaObject()->className());
    if (req.value(QStringLiteral("double")).toBool()) QTest::mouseDClick(w, Qt::LeftButton, Qt::NoModifier, local);
    else QTest::mouseClick(w, Qt::LeftButton, Qt::NoModifier, local);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
  }
  if (path == QLatin1String("/move")) {
    const QPoint pos(req.value(QStringLiteral("x")).toInt(), req.value(QStringLiteral("y")).toInt());
    QPoint local;
    QWidget *w = targetAt(&local);
    QPointer<QWidget> target(w);
    const QString targetClass = QString::fromLatin1(w->metaObject()->className());
    const QPointF global = w->mapToGlobal(QPointF(local));
    if (hoverTarget_ != target) {
      if (hoverTarget_) {
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(hoverTarget_, &leave);
      }
      if (!target) return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
      QEnterEvent enter(QPointF(local), QPointF(pos), global);
      QApplication::sendEvent(target, &enter);
      hoverTarget_ = target;
    }
    if (!target) return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
    QMouseEvent move(QEvent::MouseMove, QPointF(local), QPointF(pos), global, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(target, &move);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
  }
  if (path == QLatin1String("/wheel")) {
    QPoint local;
    QWidget *w = targetAt(&local);
    const QString targetClass = QString::fromLatin1(w->metaObject()->className());
    const int dy = req.value(QStringLiteral("dy")).toInt();
    QWheelEvent wheel(QPointF(local), w->mapToGlobal(QPointF(local)), QPoint(0, dy), QPoint(0, dy * 3 / 2), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QApplication::sendEvent(w, &wheel);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
  }
  if (path == QLatin1String("/key")) {
    // A window shortcut (e.g. "Ctrl+L") is triggered directly; any other key goes to the focused widget.
    const QKeySequence seq = QKeySequence::fromString(req.value(QStringLiteral("seq")).toString());
    if (seq.isEmpty()) return {{QStringLiteral("ok"), false}};
    Qt::KeyboardModifiers mods = seq[0].keyboardModifiers();
    if (req.value(QStringLiteral("shift")).toBool()) mods |= Qt::ShiftModifier;
    if (req.value(QStringLiteral("ctrl")).toBool()) mods |= Qt::ControlModifier;
    if (mods == seq[0].keyboardModifiers()) {
      for (QShortcut *sc : window_->findChildren<QShortcut *>()) {
        if (sc->key() == seq && sc->isEnabled()) {
          emit sc->activated();
          return {{QStringLiteral("ok"), true}, {QStringLiteral("shortcut"), true}};
        }
      }
    }
    QWidget *w = window_->focusWidget() ? window_->focusWidget() : window_;
    const QString targetClass = QString::fromLatin1(w->metaObject()->className());
    QTest::keyClick(w, seq[0].key(), mods);
    return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
  }
  if (path == QLatin1String("/type")) {
    QWidget *w = window_->focusWidget() ? window_->focusWidget() : window_;
    const QString targetClass = QString::fromLatin1(w->metaObject()->className());
    QTest::keyClicks(w, req.value(QStringLiteral("text")).toString());
    return {{QStringLiteral("ok"), true}, {QStringLiteral("target"), targetClass}};
  }
  if (path == QLatin1String("/resize")) {
    window_->resize(req.value(QStringLiteral("w")).toInt(1500), req.value(QStringLiteral("h")).toInt(940));
    return {{QStringLiteral("ok"), true}};
  }
  if (path == QLatin1String("/quit")) {
    QTimer::singleShot(10, qApp, &QApplication::quit);
    return {{QStringLiteral("ok"), true}};
  }
  return {{QStringLiteral("ok"), false}, {QStringLiteral("error"), QStringLiteral("unknown endpoint")}};
}

}  // namespace libfurry
#endif
