#include "preparation_setup.hpp"
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() == 4 && args[1] == "--fixture-check") {
        std::string input;
        if (std::getline(std::cin, input)) return 1; // Noninteractive children must receive EOF.
        return args[3] == "fatal" ? 1 : QFile::exists(args[2]) ? 0 : 2;
    }
    if (args.size() == 4 && args[1] == "--fixture-install") {
        if (args[3] == "fail") return 1;
        if (args[3] == "noop") return 0;
        QFile marker(args[2]); return marker.open(QIODevice::WriteOnly) ? 0 : 1;
    }
    try {
        QTemporaryDir directory;
        if (!directory.isValid()) throw std::runtime_error("Temporary directory unavailable");
        const auto marker = directory.filePath("ready");
        const auto exe = QCoreApplication::applicationFilePath();
        auto scenario = [&](const QString& mode, bool consent, int expected) {
            QFile::remove(marker);
            if (mode == "ready") { QFile file(marker); if (!file.open(QIODevice::WriteOnly)) throw std::runtime_error("fixture"); }
            ps2launcher::PreparationSetup setup({exe,"--fixture-check",marker,mode},
                {exe,"--fixture-install",marker,mode}, directory.filePath("setup.log"));
            QEventLoop loop;
            int outcome = -1, prompts = 0;
            QObject::connect(&setup, &ps2launcher::PreparationSetup::consentRequired, &loop, [&] {
                ++prompts;
                if (prompts > 1) { setup.cancel(); return; }
                if (consent) setup.accept(); else setup.cancel();
            });
            QObject::connect(&setup, &ps2launcher::PreparationSetup::ready, &loop, [&] { outcome = 0; loop.quit(); });
            QObject::connect(&setup, &ps2launcher::PreparationSetup::cancelled, &loop, [&] { outcome = 2; loop.quit(); });
            QObject::connect(&setup, &ps2launcher::PreparationSetup::failed, &loop, [&](const QString&) { outcome = 1; loop.quit(); });
            QTimer timeout; timeout.setSingleShot(true);
            QObject::connect(&timeout, &QTimer::timeout, &loop, [&] { loop.quit(); });
            timeout.start(10000);
            if (!setup.check() || setup.check()) throw std::runtime_error("Concurrent setup accepted");
            loop.exec();
            if (outcome != expected || setup.busy()) throw std::runtime_error("Unexpected setup outcome");
            if (!consent && mode != "ready" && QFile::exists(marker)) throw std::runtime_error("Installed without consent");
            if ((mode == "ready" || mode == "fatal") && prompts) throw std::runtime_error("Unexpected install prompt");
        };
        scenario("ready", false, 0);
        scenario("missing", false, 2);
        scenario("missing", true, 0);
        scenario("fail", true, 1);
        scenario("fatal", false, 1);
        scenario("noop", true, 1); // Success exit alone cannot certify readiness.
        std::cout << "Preparation setup flow passed; no system installer executed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n'; return 1;
    }
}
