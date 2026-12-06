#pragma once

#include <QObject>
#include <QQueue>
#include <QSet>
#include <QString>

class QNetworkAccessManager;

namespace ps2launcher {
class CoverCache : public QObject {
    Q_OBJECT
public:
    CoverCache(QString directory, QNetworkAccessManager& network, QObject* parent = nullptr);
    void request(const QString& serial, bool download = true);
    int pendingCount() const { return active_ + static_cast<int>(pending_.size()); }
signals:
    void ready(const QString& serial, const QString& path);
    void pendingChanged();
private:
    void pump();
    bool makeRoom(qint64 bytes);
    QString directory_;
    QNetworkAccessManager& network_;
    QSet<QString> attempted_;
    QQueue<QString> pending_;
    int active_ = 0;
};
} // namespace ps2launcher
