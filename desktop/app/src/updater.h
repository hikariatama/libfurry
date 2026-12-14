#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <memory>

class QNetworkReply;

namespace libfurry {

// Signed auto-updater following Room237's design:
// fetch qt-update.json + .minisig, verify Ed25519 signature, download with progress,
// verify SHA-256 & stage in background, then hand over to standalone libfurry-update-helper
// with health check and automatic rollback.
class Updater : public QObject {
  Q_OBJECT
public:
  explicit Updater(QString profileDir, bool offlineTestMode = false, QObject *parent = nullptr);
  ~Updater() override;

  void start();
  void setAutomatic(bool automatic);
  void checkNow(bool interactive);
  void install();
  void cancel();
  void markHealthyIfUpdating();
  void reportPreviousResult();

  QString state() const { return state_; }
  QString availableVersion() const { return version_; }
  QString previousResult() const { return previousResult_; }

signals:
  void stateChanged();
  void message(int kind, QString text);  // 0 success, 1 error, 2 info
  void available(QString version);
  void manualOnly(QString reason, QString version);
  void downloading();
  void staging();
  void progress(double fraction);
  void failed(QString text);
  void readyToRestart();

private:
  struct PayloadWriter;

  void setState(const QString &next);
  void fetchSignature(const QByteArray &manifest);
  void verifyManifest(const QByteArray &manifest, const QByteArray &signature);
  void downloadPayload();
  void stagePayload();
  void fail(const QString &text);
  QString feedUrl() const;
  QNetworkAccessManager *network();

  QString profileDir_;
  bool offlineTestMode_ = false;
  bool automatic_ = true;
  bool interactive_ = false;
  QString state_ = QStringLiteral("idle");
  QString previousResult_;
  QString version_;
  QString url_;
  QString sha256_;
  QString kind_;
  QString payloadPath_;
  qint64 size_ = 0;

  QNetworkAccessManager *network_ = nullptr;
  QPointer<QNetworkReply> reply_;
  std::shared_ptr<PayloadWriter> payloadWriter_;
  QTimer periodic_;
  QThreadPool workerPool_;
};

}  // namespace libfurry
