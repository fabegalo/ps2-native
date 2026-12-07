#include "preparation_setup.hpp"

namespace ps2launcher {
PreparationSetup::PreparationSetup(QStringList check, QStringList install, QString log, QObject* parent)
    : QObject(parent), check_(std::move(check)), install_(std::move(install)), log_(std::move(log)) {
    process_.setProcessChannelMode(QProcess::MergedChannels);
    connect(&process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) fail(tr("Could not start Windows setup: %1").arg(process_.errorString()));
    });
    connect(&process_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (phase_ == Idle) return;
        if (status == QProcess::NormalExit && code == 0) {
            if (phase_ == Installing) { start(Rechecking, check_); return; }
            phase_ = Idle; emit changed(); emit ready();
        } else if (phase_ == Checking && status == QProcess::NormalExit && code == 2 && !install_.isEmpty()) {
            phase_ = Consent; emit changed(); emit consentRequired();
        } else if (code == 3010 && status == QProcess::NormalExit) {
            fail(tr("Restart Windows before preparing your games."));
        } else {
            fail(tr("Windows setup did not finish (code %1). See %2.").arg(code).arg(log_));
        }
    });
}

PreparationSetup::~PreparationSetup() {
    // QProcess only owns our wrapper, not the Microsoft installer's process tree.
    phase_ = Idle;
    if (process_.state() != QProcess::NotRunning) { process_.kill(); process_.waitForFinished(3000); }
}

QString PreparationSetup::statusText() const {
    if (phase_ == Checking || phase_ == Rechecking) return tr("Checking Windows components…");
    if (phase_ == Consent) return tr("Windows components need setup.");
    if (phase_ == Installing) return tr("Follow the Microsoft installer to finish setup.");
    return {};
}
void PreparationSetup::start(Phase phase, const QStringList& command) {
    phase_ = phase; emit changed();
    if (command.isEmpty()) { fail(tr("Windows setup is unavailable in this package.")); return; }
    process_.setStandardOutputFile(log_);
    process_.start(command.front(), command.mid(1));
    process_.closeWriteChannel();
}
bool PreparationSetup::check() {
    if (busy()) return false;
    start(Checking, check_);
    return true;
}
void PreparationSetup::accept() {
    if (phase_ == Consent) start(Installing, install_);
}
void PreparationSetup::cancel() {
    // The Microsoft installer owns system changes; never terminate its process tree.
    if (phase_ == Installing) return;
    if (phase_ == Checking || phase_ == Rechecking) {
        phase_ = Idle;
        process_.kill();
        process_.waitForFinished(3000);
    } else phase_ = Idle;
    emit changed(); emit cancelled();
}
void PreparationSetup::fail(const QString& message) {
    phase_ = Idle; emit changed(); emit failed(message);
}
} // namespace ps2launcher
