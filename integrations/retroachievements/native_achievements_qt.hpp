#pragma once
#include "native_achievements.hpp"
#include <QAction>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QThread>

namespace native_ra {
// Keep the native sign-in dialog and the bounded HTTP call off Qt's GUI thread.
inline void install(QQmlApplicationEngine& engine, Console console) {
    auto* action = new QAction(&engine);
    QObject::connect(action, &QAction::triggered, &engine, [action, console] {
        if (!action->isEnabled()) return;
        action->setEnabled(false);
        auto* worker = QThread::create([console] { configure(console); });
        worker->setParent(action);
        QObject::connect(worker, &QThread::finished, action, [action, worker] {
            action->setEnabled(true);
            worker->deleteLater();
        });
        worker->start();
    });
    engine.rootContext()->setContextProperty(QStringLiteral("AchievementAccount"), action);
}
} // namespace native_ra
