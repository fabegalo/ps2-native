#include "cover_cache.hpp"
#include <QBuffer>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTemporaryDir>
#include <QTimer>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
void require(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }
struct Response { QByteArray bytes; int status = 200; };
class Reply : public QNetworkReply {
public:
    Reply(const QNetworkRequest& request, Response response, QObject* parent)
        : QNetworkReply(parent), bytes_(std::move(response.bytes)) {
        setRequest(request); setUrl(request.url()); setOperation(QNetworkAccessManager::GetOperation);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, response.status);
        open(QIODevice::ReadOnly);
        QTimer::singleShot(0, this, [this] { emit readyRead(); if (!done_) finish(); });
    }
    void abort() override { setError(OperationCanceledError, QStringLiteral("aborted")); if (!done_) finish(); }
    qint64 bytesAvailable() const override { return bytes_.size() - position_ + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char* target, qint64 maximum) override {
        const auto count = qMin(maximum, qint64(bytes_.size() - position_));
        if (count <= 0) return -1;
        std::memcpy(target, bytes_.constData() + position_, size_t(count)); position_ += count; return count;
    }
private:
    void finish() { done_ = true; setFinished(true); emit finished(); }
    QByteArray bytes_;
    qint64 position_ = 0;
    bool done_ = false;
};
class Network : public QNetworkAccessManager {
public:
    QByteArray jpeg;
    QHash<QString, Response> responses;
    QList<QUrl> requests;
    int active = 0, peak = 0;
protected:
    QNetworkReply* createRequest(Operation operation, const QNetworkRequest& request, QIODevice*) override {
        require(operation == GetOperation && request.transferTimeout() == 15000 &&
            request.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt() == QNetworkRequest::ManualRedirectPolicy,
            "Cover request lost timeout or redirect constraints");
        requests.push_back(request.url()); peak = qMax(peak, ++active);
        auto* reply = new Reply(request, responses.value(request.url().fileName(), Response{jpeg}), this);
        connect(reply, &QNetworkReply::finished, this, [this] { --active; });
        return reply;
    }
};
void wait(ps2launcher::CoverCache& cache) {
    QElapsedTimer timer; timer.start();
    while (cache.pendingCount() && timer.elapsed() < 5000) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    require(cache.pendingCount() == 0, "Cover queue did not finish");
}
QByteArray read(const QString& path) { QFile f(path); require(f.open(QIODevice::ReadOnly), "Cannot read cache"); return f.readAll(); }
}

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir temporary; require(temporary.isValid(), "Cannot create fixture");
        Network network;
        QImage image(32, 48, QImage::Format_RGB32); image.fill(Qt::blue);
        QBuffer output(&network.jpeg); output.open(QIODevice::WriteOnly); require(image.save(&output, "JPEG"), "Cannot encode fixture");
        const auto directory = temporary.path() + QStringLiteral("/covers");
        ps2launcher::CoverCache cache(directory, network);
        int ready = 0;
        QObject::connect(&cache, &ps2launcher::CoverCache::ready, &app, [&](const QString&, const QString& path) {
            require(read(path) == network.jpeg, "Cover bytes changed or publication was incomplete"); ++ready;
        });
        cache.request("SCUS-97402"); cache.request("SCUS-97402"); cache.request("SLUS-20115"); cache.request("SCUS-97399");
        wait(cache);
        require(ready == 3 && network.requests.size() == 3 && network.peak == 2, "Cover requests were duplicated or unbounded");
        require(network.requests.front().toString() == "https://raw.githubusercontent.com/xlenore/ps2-covers/main/covers/default/SCUS-97402.jpg", "Serial lookup used another URL");
        Network offline;
        ps2launcher::CoverCache reopened(directory, offline);
        int restored = 0;
        QObject::connect(&reopened, &ps2launcher::CoverCache::ready, &app, [&](const QString&, const QString&) { ++restored; });
        reopened.request("SCUS-97402", false); reopened.request("SCUS-00000", false);
        require(restored == 1 && offline.requests.isEmpty(), "Offline restart did not reuse the cache");
        for (const auto* serial : {"../SCUS-97402", "scus-97402", "", "SCUS-97402?key=x", "SCUS-97402\n"}) cache.request(serial);
        require(network.requests.size() == 3, "Invalid serial reached the network");
        network.responses["SCUS-00001.jpg"] = {{}, 404};
        network.responses["SCUS-00002.jpg"] = {"<html>not an image</html>", 200};
        network.responses["SCUS-00003.jpg"] = {{}, 302};
        network.responses["SCUS-00004.jpg"] = {QByteArray(2 * 1024 * 1024 + 1, 'x'), 200};
        for (const auto* serial : {"SCUS-00001", "SCUS-00002", "SCUS-00003", "SCUS-00004"}) cache.request(serial);
        wait(cache); cache.request("SCUS-00001");
        require(ready == 3 && network.requests.size() == 7 && !QFile::exists(directory + "/SCUS-00004.jpg"), "Failed cover was published or repeatedly requested");
        QFile old(directory + "/SLUS-00000.jpg"); require(old.open(QIODevice::WriteOnly) && old.resize(64 * 1024 * 1024), "Cannot create cache-budget fixture");
        old.setFileTime(QDateTime::fromSecsSinceEpoch(1), QFileDevice::FileModificationTime); old.close();
        QFile unrelated(directory + "/manual-note.jpg"); require(unrelated.open(QIODevice::WriteOnly), "Cannot create preservation fixture"); unrelated.write("keep"); unrelated.close();
        cache.request("SCUS-00005"); wait(cache);
        require(!old.exists() && read(unrelated.fileName()) == "keep" && ready == 4, "Cache eviction exceeded ownership or failed to free space");
        std::cout << "PASS cover serial matching, bounded requests, failures, atomic cache, eviction and offline restart\n";
        return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
