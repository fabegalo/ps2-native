#pragma once
#include <QObject>
#include <QProcess>
#include <QStringList>

namespace ps2launcher {
// Host prerequisite setup; it does not create or own a console session.
class PreparationSetup : public QObject {
    Q_OBJECT
public:
    PreparationSetup(QStringList check, QStringList install, QString log, QObject* parent = nullptr);
    ~PreparationSetup() override;
    bool busy() const { return phase_ != Idle; }
    bool installing() const { return phase_ == Installing; }
    QString statusText() const;
    bool check();
    void accept();
    void cancel();
signals:
    void changed();
    void consentRequired();
    void ready();
    void cancelled();
    void failed(const QString& message);
private:
    enum Phase { Idle, Checking, Consent, Installing, Rechecking } phase_ = Idle;
    void start(Phase phase, const QStringList& command);
    void fail(const QString& message);
    QProcess process_;
    QStringList check_, install_;
    QString log_;
};
} // namespace ps2launcher
