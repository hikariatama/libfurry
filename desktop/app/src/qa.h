#pragma once

#ifdef LIBFURRY_QA
#include <QObject>
#include <QPointer>
#include <QWidget>
#include <QTcpServer>

namespace libfurry {

class MainWindow;

// Lightweight loopback HTTP JSON driver (built ONLY when LIBFURRY_QA=ON and active ONLY when LIBFURRY_QA_PORT is set).
// Enables deterministic offscreen GUI tests & apples-to-apples Qt UI scroll/startup/RSS performance benchmarks!
class QaDriver : public QObject {
  Q_OBJECT
public:
  QaDriver(MainWindow *window, quint16 port, QObject *parent = nullptr);
  bool isListening() const { return server_.isListening(); }

private:
  void onConnection();
  QJsonObject handleCommand(const QString &path, const QByteArray &body);

  MainWindow *window_ = nullptr;
  QTcpServer server_;
  QPointer<QWidget> hoverTarget_;
};

}  // namespace libfurry
#endif
