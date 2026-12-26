// SPDX-License-Identifier: LGPL-2.1-or-later
// Separate process: this test deliberately ends the application event loop.
#include "Client.h"
#include "ProcessCleanup.h"

#include <cerrno>
#include <csignal>
#include <fstream>
#include <thread>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTimer>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTemporaryDir dir;
    if (argc != 2 || !dir.isValid()) {
        return 1;
    }
    // Force the asynchronous ownership path with an actual running helper.
    auto orphan = std::make_unique<QProcess>();
    orphan->start(QString::fromLocal8Bit(argv[1]), QStringList {});
    if (!orphan->waitForStarted(3000)) {
        return 2;
    }
    const auto orphanPid = static_cast<pid_t>(orphan->processId());
    OcctWorker::detail::reapAsync(std::move(orphan));
    QElapsedTimer cleanup;
    cleanup.start();
    while (kill(orphanPid, 0) == 0 && cleanup.elapsed() < 2000) {
        QThread::msleep(5);
    }
    if (kill(orphanPid, 0) != -1 || errno != ESRCH) {
        return 3;
    }

    const auto ready = dir.filePath(QStringLiteral("ready")).toStdString();
    OcctWorker::Client client {QString::fromLocal8Bit(argv[1]), 6000};
    OcctWorker::Frame request {1, {{"test", "hang"}, {"ready", ready}}, {}};
    bool cancelled = false;
    std::jthread computation([&] {
        try {
            client.exchange(request);
        }
        catch (const OcctWorker::Error& error) {
            cancelled = error.code == OcctWorker::Failure::Cancelled;
        }
    });

    pid_t pid = 0;
    QElapsedTimer delay;
    QTimer poll;
    QObject::connect(&poll, &QTimer::timeout, [&] {
        if (std::ifstream(ready) >> pid && pid > 0) {
            delay.start();
            app.quit();
        }
    });
    poll.start(10);
    QTimer::singleShot(4000, &app, &QCoreApplication::quit);
    app.exec();
    computation.join();
    return cancelled && pid > 0 && delay.isValid() && delay.elapsed() < 1500
            && kill(pid, 0) == -1 && errno == ESRCH
        ? 0 : 1;
}
