#include "cover_cache.hpp"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSaveFile>
#include <memory>
#include <utility>

namespace ps2launcher {
namespace {
constexpr qint64 kMaxCover = 2 * 1024 * 1024;
constexpr qint64 kMaxCache = 64 * 1024 * 1024;
bool validSerial(const QString& serial) {
    static const QRegularExpression pattern(QStringLiteral("^[A-Z]{4}-[0-9]{5}$"));
    return serial.size() == 10 && pattern.match(serial).hasMatch();
}
bool validImage(const QByteArray& bytes) {
    if (bytes.isEmpty() || bytes.size() > kMaxCover) return false;
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "jpeg");
    const auto size = reader.size();
    if (!size.isValid() || size.width() > 4096 || size.height() > 4096 ||
        qint64(size.width()) * size.height() > 4 * 1024 * 1024) return false;
    return !reader.read().isNull();
}
} // namespace

CoverCache::CoverCache(QString directory, QNetworkAccessManager& network, QObject* parent)
    : QObject(parent), directory_(std::move(directory)), network_(network) {}

void CoverCache::request(const QString& serial, bool download) {
    if (!validSerial(serial)) return;
    if (QFileInfo(directory_).isSymLink()) return;
    const auto path = QDir(directory_).filePath(serial + QStringLiteral(".jpg"));
    const QFileInfo info(path);
    if (info.isSymLink()) return;
    QFile file(path);
    if (info.isFile() && info.size() <= kMaxCover && file.open(QIODevice::ReadOnly) && validImage(file.readAll())) {
        emit ready(serial, path);
        return;
    }
    if (!download || attempted_.contains(serial)) return;
    attempted_.insert(serial);
    pending_.enqueue(serial);
    emit pendingChanged();
    pump();
}

bool CoverCache::makeRoom(qint64 bytes) {
    if (QFileInfo(directory_).isSymLink()) return false;
    QDir directory(directory_);
    if (!directory.mkpath(QStringLiteral("."))) return false;
    const auto files = directory.entryInfoList({QStringLiteral("*.jpg")}, QDir::Files | QDir::NoSymLinks, QDir::Time | QDir::Reversed);
    qint64 total = 0;
    for (const auto& file : files)
        if (validSerial(file.completeBaseName())) total += file.size();
    for (const auto& file : files) {
        if (total + bytes <= kMaxCache) break;
        if (validSerial(file.completeBaseName()) && QFile::remove(file.absoluteFilePath())) total -= file.size();
    }
    return total + bytes <= kMaxCache;
}

void CoverCache::pump() {
    while (active_ < 2 && !pending_.isEmpty()) {
        const auto serial = pending_.dequeue();
        ++active_;
        const QUrl url(QStringLiteral("https://raw.githubusercontent.com/xlenore/ps2-covers/main/covers/default/%1.jpg").arg(serial));
        QNetworkRequest request(url);
        request.setTransferTimeout(15000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setRawHeader("User-Agent", "ps2-native cover downloader");
        auto* reply = network_.get(request);
        reply->setReadBufferSize(kMaxCover + 1);
        auto bytes = std::make_shared<QByteArray>();
        connect(reply, &QNetworkReply::readyRead, this, [reply, bytes] {
            bytes->append(reply->readAll());
            if (bytes->size() > kMaxCover) reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, bytes, serial] {
            bytes->append(reply->readAll());
            if (reply->error() == QNetworkReply::NoError &&
                reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 &&
                validImage(*bytes) && makeRoom(bytes->size())) {
                const auto path = QDir(directory_).filePath(serial + QStringLiteral(".jpg"));
                QSaveFile file(path);
                if (!QFileInfo(path).isSymLink() && file.open(QIODevice::WriteOnly) && file.write(*bytes) == bytes->size() && file.commit())
                    emit ready(serial, path);
            }
            reply->deleteLater();
            --active_;
            pump();
            emit pendingChanged();
        });
    }
}
} // namespace ps2launcher
