#include "updater.h"
#include "platform.h"
#include "update.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <algorithm>
#include <deque>
#include <functional>
#include <mutex>

namespace libfurry {

namespace {
constexpr const char *kDefaultFeedUrl =
    "https://github.com/hikariatama/libfurry/releases/latest/download/qt-update.json";
constexpr qint64 kMaxManifestBytes = 512LL * 1024;
constexpr qint64 kMaxSignatureBytes = 16LL * 1024;
constexpr qint64 kMaxUpdaterWriteQueueBytes = 2LL * 1024 * 1024;
}  // namespace

struct Updater::PayloadWriter : std::enable_shared_from_this<PayloadWriter> {
  QString updatesDir;
  QString path;
  QPointer<Updater> owner;
  QThreadPool *pool = nullptr;

  std::mutex mu;
  QFile file;
  std::deque<QByteArray> chunks;
  qint64 queuedBytes = 0;
  bool opened = false;
  bool everCreated = false;
  bool workerRunning = false;
  bool backpressured = false;
  bool abortRequested = false;
  bool finishRequested = false;
  bool failed = false;
  QString error;

  std::function<void()> onDrainReady;
  std::function<void(const QString &err)> onError;
  std::function<void(bool ok, const QString &err)> onFinished;

  bool isBackpressured() {
    std::lock_guard<std::mutex> lk(mu);
    return backpressured;
  }

  bool enqueue(QByteArray chunk) {
    bool needSchedule = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      if (abortRequested || failed || finishRequested) return false;
      queuedBytes += chunk.size();
      chunks.push_back(std::move(chunk));
      if (queuedBytes >= kMaxUpdaterWriteQueueBytes) backpressured = true;
      if (!workerRunning) {
        workerRunning = true;
        needSchedule = true;
      }
    }
    if (needSchedule) scheduleWorker();
    return true;
  }

  void abortAsync() {
    bool needSchedule = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      abortRequested = true;
      chunks.clear();
      queuedBytes = 0;
      backpressured = false;
      onDrainReady = {};
      onError = {};
      onFinished = {};
      if (!workerRunning && (opened || everCreated)) {
        workerRunning = true;
        needSchedule = true;
      }
    }
    if (needSchedule) scheduleWorker();
  }

  void finishAsync(std::function<void(bool ok, const QString &err)> cb) {
    bool needSchedule = false;
    {
      std::lock_guard<std::mutex> lk(mu);
      onFinished = std::move(cb);
      finishRequested = true;
      if (!workerRunning) {
        workerRunning = true;
        needSchedule = true;
      }
    }
    if (needSchedule) scheduleWorker();
  }

  void scheduleWorker() {
    if (!pool) return;
    auto self = shared_from_this();
    pool->start([self = std::move(self)]() { self->runWorker(); });
  }

  void runWorker() {
    for (;;) {
      std::deque<QByteArray> batch;
      bool doAbort = false;
      bool doFinish = false;
      bool alreadyFailed = false;
      QString failErr;
      std::function<void(bool, const QString &)> finCb;
      {
        std::lock_guard<std::mutex> lk(mu);
        if (abortRequested) {
          doAbort = true;
          chunks.clear();
          queuedBytes = 0;
        } else if (failed) {
          alreadyFailed = true;
          failErr = error;
          chunks.clear();
          queuedBytes = 0;
          if (finishRequested) {
            doFinish = true;
            finCb = std::move(onFinished);
          }
        } else if (!chunks.empty()) {
          batch.swap(chunks);
        } else if (finishRequested) {
          doFinish = true;
          finCb = std::move(onFinished);
        } else {
          workerRunning = false;
          return;
        }
      }

      if (doAbort || alreadyFailed) {
        if (file.isOpen()) file.close();
        bool needRemove = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          opened = false;
          needRemove = everCreated;
          everCreated = false;
          onDrainReady = {};
          onError = {};
          onFinished = {};
          workerRunning = false;
        }
        if (needRemove) QFile::remove(path);
        if (alreadyFailed && doFinish && finCb && owner) {
          QPointer<Updater> guard = owner;
          QMetaObject::invokeMethod(
              guard,
              [guard, cb = std::move(finCb), failErr]() mutable {
                if (guard) cb(false, failErr);
              },
              Qt::QueuedConnection);
        }
        return;
      }

      if (!batch.empty()) {
        bool isOpened = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          isOpened = opened;
        }
        if (!isOpened) {
          QDir().mkpath(updatesDir);
          file.setFileName(path);
          if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            const QString err = QStringLiteral("Could not write update file");
            std::function<void(const QString &)> errCb;
            {
              std::lock_guard<std::mutex> lk(mu);
              failed = true;
              error = err;
              chunks.clear();
              queuedBytes = 0;
              errCb = onError;
            }
            if (errCb && owner) {
              QPointer<Updater> guard = owner;
              QMetaObject::invokeMethod(
                  guard,
                  [guard, errCb = std::move(errCb), err]() mutable {
                    if (guard) errCb(err);
                  },
                  Qt::QueuedConnection);
            }
            continue;
          }
          std::lock_guard<std::mutex> lk(mu);
          opened = true;
          everCreated = true;
        }

        qint64 batchBytes = 0;
        bool writeErr = false;
        bool abortedMid = false;
        for (const QByteArray &c : batch) {
          {
            std::lock_guard<std::mutex> lk(mu);
            if (abortRequested) {
              abortedMid = true;
              break;
            }
          }
          if (file.write(c) != c.size()) {
            writeErr = true;
            break;
          }
          batchBytes += c.size();
        }
        if (abortedMid) continue;
        if (writeErr) {
          const QString err = QStringLiteral("Could not write update file");
          std::function<void(const QString &)> errCb;
          {
            std::lock_guard<std::mutex> lk(mu);
            failed = true;
            error = err;
            chunks.clear();
            queuedBytes = 0;
            errCb = onError;
          }
          if (errCb && owner) {
            QPointer<Updater> guard = owner;
            QMetaObject::invokeMethod(
                guard,
                [guard, errCb = std::move(errCb), err]() mutable {
                  if (guard) errCb(err);
                },
                Qt::QueuedConnection);
          }
          continue;
        }
        std::function<void()> drainCb;
        {
          std::lock_guard<std::mutex> lk(mu);
          queuedBytes = std::max<qint64>(0, queuedBytes - batchBytes);
          if (backpressured && queuedBytes <= kMaxUpdaterWriteQueueBytes / 2) {
            backpressured = false;
            drainCb = onDrainReady;
          }
        }
        if (drainCb && owner) {
          QPointer<Updater> guard = owner;
          QMetaObject::invokeMethod(
              guard,
              [guard, drainCb = std::move(drainCb)]() mutable {
                if (guard) drainCb();
              },
              Qt::QueuedConnection);
        }
        continue;
      }

      if (doFinish) {
        bool ok = true;
        QString err;
        bool isOpened = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          isOpened = opened;
        }
        if (isOpened) {
          if (!file.flush() || file.error() != QFileDevice::NoError) {
            ok = false;
            err = QStringLiteral("Could not flush update file");
          }
          file.close();
          std::lock_guard<std::mutex> lk(mu);
          opened = false;
        }
        bool abortedNow = false;
        {
          std::lock_guard<std::mutex> lk(mu);
          abortedNow = abortRequested;
          onDrainReady = {};
          onError = {};
          onFinished = {};
          workerRunning = false;
        }
        if (abortedNow || !ok) {
          bool needRemove = false;
          {
            std::lock_guard<std::mutex> lk(mu);
            needRemove = everCreated;
            everCreated = false;
          }
          if (needRemove) QFile::remove(path);
        }
        if (!abortedNow && finCb && owner) {
          QPointer<Updater> guard = owner;
          QMetaObject::invokeMethod(
              guard,
              [guard, cb = std::move(finCb), ok, err]() mutable {
                if (guard) cb(ok, err);
              },
              Qt::QueuedConnection);
        }
        return;
      }
    }
  }
};

Updater::Updater(QString profileDir, bool offlineTestMode, QObject *parent)
    : QObject(parent), profileDir_(std::move(profileDir)), offlineTestMode_(offlineTestMode) {
  workerPool_.setMaxThreadCount(1);
  periodic_.setInterval(15 * 60 * 1000);
  periodic_.setTimerType(Qt::VeryCoarseTimer);
  connect(&periodic_, &QTimer::timeout, this, [this]() { checkNow(false); });
}

Updater::~Updater() {
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
  }
  if (payloadWriter_) {
    payloadWriter_->abortAsync();
    payloadWriter_.reset();
  }
  workerPool_.waitForDone();
}

void Updater::setState(const QString &next) {
  if (state_ == next) return;
  state_ = next;
  emit stateChanged();
}

QString Updater::feedUrl() const {
  const QString overrideUrl = qEnvironmentVariable("LIBFURRY_UPDATE_FEED").trimmed();
  if (!overrideUrl.isEmpty()) return overrideUrl;
  if (offlineTestMode_) return {};
  return QString::fromLatin1(kDefaultFeedUrl);
}

QNetworkAccessManager *Updater::network() {
  if (!network_) {
    network_ = new QNetworkAccessManager(this);
    network_->setRedirectPolicy(QNetworkRequest::NoLessSafeRedirectPolicy);
    network_->setTransferTimeout(30000);
  }
  return network_;
}

void Updater::start() {
  const auto info = Platform::installInfo();
  if (!info.install.isEmpty() && !QFile::exists(QDir(profileDir_).filePath(QStringLiteral("update-plan.json")))) {
    const QString installPath = info.install;
    workerPool_.start([installPath]() { update::cleanupOldUpdate(installPath); });
  }
  for (const int delay : {0, 1000, 3000, 6000}) {
    QTimer::singleShot(delay, this, &Updater::reportPreviousResult);
  }
  if (automatic_ && !feedUrl().isEmpty()) {
    QTimer::singleShot(5000, this, [this]() {
      if (automatic_) checkNow(false);
    });
    periodic_.start();
  }
}

void Updater::setAutomatic(bool automatic) {
  automatic_ = automatic;
  if (automatic_ && !feedUrl().isEmpty()) periodic_.start();
  else periodic_.stop();
}

void Updater::reportPreviousResult() {
  QFile result(QDir(profileDir_).filePath(QStringLiteral("update-result.json")));
  if (!result.open(QIODevice::ReadOnly)) return;
  const QString status =
      QJsonDocument::fromJson(result.read(65536)).object().value(QLatin1String("status")).toString();
  result.close();
  result.remove();
  previousResult_ = status;
  if (status == QLatin1String("updated")) {
    emit message(0, QStringLiteral("Updated to v%1").arg(update::currentVersion()));
  } else if (status == QLatin1String("rolled-back") || status == QLatin1String("failed")) {
    emit message(1, QStringLiteral("Update failed — rolled back to previous version"));
  }
}

void Updater::markHealthyIfUpdating() {
  const QDir profile(profileDir_);
  const QString planPath = profile.filePath(QStringLiteral("update-plan.json"));
  if (!QFile::exists(planPath)) return;
  QFile health(profile.filePath(QStringLiteral("update-health")));
  if (health.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    health.write("ok\n");
    health.close();
  }
  QFile::remove(planPath);
  for (const int delay : {500, 1500, 3000, 6000}) {
    QTimer::singleShot(delay, this, &Updater::reportPreviousResult);
  }
}

void Updater::fail(const QString &text) {
  setState(QStringLiteral("failed"));
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
    reply_->deleteLater();
  }
  if (payloadWriter_) {
    payloadWriter_->abortAsync();
    payloadWriter_.reset();
  }
  emit failed(text);
}

void Updater::checkNow(bool interactive) {
  const QString feed = feedUrl();
  if (feed.isEmpty()) {
    if (interactive) emit message(2, QStringLiteral("Updates are disabled in isolated test mode"));
    return;
  }
  if (state_ == QLatin1String("checking") || state_ == QLatin1String("downloading") ||
      state_ == QLatin1String("staging") || state_ == QLatin1String("restarting")) {
    return;
  }
  interactive_ = interactive;
  setState(QStringLiteral("checking"));
  if (interactive) emit message(2, QStringLiteral("Checking for updates…"));

  QNetworkRequest req{QUrl(feed)};
  req.setHeader(QNetworkRequest::UserAgentHeader,
                QStringLiteral("libfurry/%1").arg(update::currentVersion()));
  reply_ = network()->get(req);
  connect(reply_, &QNetworkReply::finished, this, [this, reply = reply_]() {
    reply->deleteLater();
    if (state_ != QLatin1String("checking")) return;
    if (reply->error() != QNetworkReply::NoError) {
      setState(QStringLiteral("idle"));
      if (interactive_) emit message(1, QStringLiteral("Could not check for updates"));
      return;
    }
    const QByteArray body = reply->read(kMaxManifestBytes + 1);
    if (body.size() > kMaxManifestBytes) {
      setState(QStringLiteral("idle"));
      if (interactive_) emit message(1, QStringLiteral("Update manifest is too large"));
      return;
    }
    fetchSignature(body);
  });
}

void Updater::fetchSignature(const QByteArray &manifest) {
  const QString sigUrl = feedUrl() + QStringLiteral(".minisig");
  QNetworkRequest req{QUrl(sigUrl)};
  req.setHeader(QNetworkRequest::UserAgentHeader,
                QStringLiteral("libfurry/%1").arg(update::currentVersion()));
  reply_ = network()->get(req);
  connect(reply_, &QNetworkReply::finished, this, [this, reply = reply_, manifest]() {
    reply->deleteLater();
    if (state_ != QLatin1String("checking")) return;
    if (reply->error() != QNetworkReply::NoError) {
      setState(QStringLiteral("idle"));
      if (interactive_) emit message(1, QStringLiteral("Could not download update signature"));
      return;
    }
    const QByteArray sig = reply->read(kMaxSignatureBytes + 1);
    if (sig.size() > kMaxSignatureBytes) {
      setState(QStringLiteral("idle"));
      if (interactive_) emit message(1, QStringLiteral("Update signature is invalid"));
      return;
    }
    verifyManifest(manifest, sig);
  });
}

void Updater::verifyManifest(const QByteArray &manifest, const QByteArray &signature) {
  const QString pubOverride = qEnvironmentVariable("LIBFURRY_UPDATE_PUBKEY_OVERRIDE").trimmed();
  const auto res = update::checkManifest(manifest, signature, update::currentVersion(), Platform::platformKey(),
                                         pubOverride, qEnvironmentVariableIsSet("LIBFURRY_UPDATE_LOOPBACK"));
  if (!res.ok) {
    setState(QStringLiteral("idle"));
    qWarning("Update check rejected: %s", qPrintable(res.error));
    if (interactive_) emit message(1, QStringLiteral("Update signature verification failed"));
    return;
  }
  if (!res.available) {
    setState(QStringLiteral("idle"));
    if (interactive_) {
      emit message(0, QStringLiteral("libfurry v%1 is up to date").arg(update::currentVersion()));
    }
    return;
  }
  version_ = res.version;
  url_ = res.url;
  sha256_ = res.sha256;
  kind_ = res.kind;
  size_ = res.size;
  setState(QStringLiteral("available"));

  const auto info = Platform::installInfo();
  if (!info.unavailableReason.isEmpty() || info.kind != kind_) {
    emit manualOnly(info.unavailableReason, version_);
  } else {
    emit available(version_);
  }
}

void Updater::install() {
  if (state_ != QLatin1String("available") && state_ != QLatin1String("failed")) return;
  downloadPayload();
}

void Updater::cancel() {
  if (state_ != QLatin1String("downloading")) return;
  setState(QStringLiteral("available"));
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
    reply_->deleteLater();
  }
  if (payloadWriter_) {
    payloadWriter_->abortAsync();
    payloadWriter_.reset();
  }
  emit available(version_);
}

void Updater::downloadPayload() {
  setState(QStringLiteral("downloading"));
  const QString updatesDir = QDir(profileDir_).filePath(QStringLiteral("updates"));
  payloadPath_ = QDir(updatesDir).filePath(QStringLiteral("payload-") + version_);
  if (payloadWriter_) payloadWriter_->abortAsync();
  auto writer = std::make_shared<PayloadWriter>();
  writer->updatesDir = updatesDir;
  writer->path = payloadPath_;
  writer->owner = this;
  writer->pool = &workerPool_;
  payloadWriter_ = writer;

  emit downloading();
  emit progress(0.0);

  QNetworkRequest req{QUrl(url_)};
  req.setHeader(QNetworkRequest::UserAgentHeader,
                QStringLiteral("libfurry/%1").arg(update::currentVersion()));
  req.setRawHeader("Accept-Encoding", "identity");
  reply_ = network()->get(req);
  reply_->setReadBufferSize(256 * 1024);

  auto received = std::make_shared<qint64>(0);
  QPointer<QNetworkReply> replyGuard(reply_);
  auto drainReply = [this, replyGuard, writer, received](bool ignoreBackpressure) -> bool {
    if (state_ != QLatin1String("downloading") || !replyGuard || payloadWriter_ != writer) return false;
    while (replyGuard->bytesAvailable() > 0) {
      if (!ignoreBackpressure && writer->isBackpressured()) break;
      const qint64 remaining = size_ - *received;
      const QByteArray chunk = replyGuard->read(std::min<qint64>(256 * 1024, std::max<qint64>(0, remaining) + 1));
      if (chunk.isEmpty()) break;
      if (chunk.size() > remaining) {
        fail(QStringLiteral("Downloaded update exceeds expected size"));
        return false;
      }
      *received += chunk.size();
      if (!writer->enqueue(chunk)) {
        fail(QStringLiteral("Could not write update file"));
        return false;
      }
    }
    return true;
  };

  {
    std::lock_guard<std::mutex> lk(writer->mu);
    writer->onError = [this, writer](const QString &err) {
      if (state_ == QLatin1String("downloading") && payloadWriter_ == writer) {
        fail(err);
      }
    };
    writer->onDrainReady = [drainReply]() { drainReply(false); };
  }

  connect(reply_, &QNetworkReply::readyRead, this, [drainReply]() { drainReply(false); });
  connect(reply_, &QNetworkReply::downloadProgress, this, [this](qint64 rec, qint64) {
    if (state_ == QLatin1String("downloading") && size_ > 0) {
      emit progress(std::clamp(double(rec) / double(size_), 0.0, 1.0));
    }
  });
  connect(reply_, &QNetworkReply::finished, this, [this, reply = reply_, writer, drainReply]() {
    reply->deleteLater();
    if (state_ != QLatin1String("downloading") || payloadWriter_ != writer) return;
    if (reply->error() != QNetworkReply::NoError) {
      fail(QStringLiteral("Update download failed"));
      return;
    }
    if (!drainReply(true)) return;
    // Flush and close update payload off the GUI thread before staging.
    writer->finishAsync([this, writer](bool ok, const QString &err) {
      if (state_ != QLatin1String("downloading") || payloadWriter_ != writer) return;
      payloadWriter_.reset();
      if (!ok) {
        fail(err.isEmpty() ? QStringLiteral("Could not write update file") : err);
        return;
      }
      stagePayload();
    });
  });
}

void Updater::stagePayload() {
  setState(QStringLiteral("staging"));
  emit staging();

  const auto info = Platform::installInfo();
  update::StagePlan sp;
  sp.payloadPath = payloadPath_;
  sp.sha256 = sha256_;
  sp.size = size_;
  sp.kind = kind_;
  sp.install = info.install;
  sp.probe = info.probe;
  sp.version = version_;

  QPointer<Updater> guard(this);
  workerPool_.start([guard, sp, info, profileDir = profileDir_]() {
    const auto staged = update::stageUpdate(sp);
    QFile::remove(sp.payloadPath);

    QMetaObject::invokeMethod(
        guard,
        [guard, staged, info, profileDir]() {
          if (!guard) return;
          if (!staged.ok) {
            qWarning("Update staging rejected: %s", qPrintable(staged.error));
            guard->fail(QStringLiteral("Update verification failed"));
            return;
          }
          guard->setState(QStringLiteral("restarting"));

          QStringList launch = info.relaunch;
          QStringList extra;
          const QStringList args = QCoreApplication::arguments();
          for (int i = 1; i + 1 < args.size(); ++i) {
            if (args[i] == QLatin1String("--profile")) extra << args[i] << args[i + 1];
          }
          if (!extra.isEmpty() && !launch.isEmpty()) {
            if (launch.first() == QLatin1String("/usr/bin/open")) launch << QStringLiteral("--args");
            launch << extra;
          }

          const QDir profile(profileDir);
          update::HelperPlan hp;
          hp.waitPid = QCoreApplication::applicationPid();
          hp.install = info.install;
          hp.staged = staged.stagedPath;
          hp.backup = staged.backupPath;
          hp.launch = launch;
          hp.healthFile = profile.filePath(QStringLiteral("update-health"));
          hp.resultFile = profile.filePath(QStringLiteral("update-result.json"));
          const int envTimeout = qEnvironmentVariableIntValue("LIBFURRY_UPDATE_HEALTH_TIMEOUT");
          hp.healthTimeoutSecs = envTimeout > 0 ? envTimeout : 90;

          QString launchErr;
          if (!update::launchUpdateHelper(hp, &launchErr)) {
            qWarning("Update helper launch failed: %s", qPrintable(launchErr));
            guard->fail(QStringLiteral("Could not start update installer"));
            return;
          }
          emit guard->readyToRestart();
        },
        Qt::QueuedConnection);
  });
}

}  // namespace libfurry
