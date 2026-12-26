// SPDX-License-Identifier: LGPL-2.1-or-later
// Separate process: this test deliberately ends and recreates the Qt application.
#include "Client.h"
#include "ProcessCleanup.h"
#include "OcctWorkerPid.h"

#include <atomic>
#include <fstream>
#include <thread>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <QTimer>

namespace
{
using namespace OcctWorker;

bool cancelled(const Client& client)
{
    try {
        client.checkCancellation();
        return false;
    }
    catch (const Error& error) {
        return error.code == Failure::Cancelled;
    }
}

bool rejectsExchange(const Client& client)
{
    try {
        client.exchange({1, {{"test", "env"}}, {}});
        return false;
    }
    catch (const Error& error) {
        return error.code == Failure::Cancelled;
    }
}

bool checkCleanup(const QString& executable, bool failLaunch = false)
{
    // No event loop in the calling thread. Both objects must actually die.
    struct Observed
    {
        std::atomic_bool correctThread {false};
        std::atomic_bool processGone {false};
        std::atomic_bool threadGone {false};
    };
    auto seen = std::make_shared<Observed>();
    pid_t pid = 0;
    std::jthread caller([&] {
        auto child = std::make_unique<QProcess>();
        child->start(executable, QStringList {});
        if (!child->waitForStarted(3000)) {
            return;
        }
        pid = static_cast<pid_t>(child->processId());
        auto callerId = std::this_thread::get_id();
        QObject::connect(child.get(), &QObject::destroyed, [seen, callerId, failLaunch] {
            seen->correctThread = (std::this_thread::get_id() == callerId) == failLaunch;
            // A self-connection would retain the adopted thread's own Qt data.
            QObject::connect(QThread::currentThread(), &QObject::destroyed,
                             QCoreApplication::instance(), [seen] { seen->threadGone = true; },
                             Qt::DirectConnection);
            seen->processGone = true;
        });
        if (failLaunch) {
            detail::reapWith(std::move(child), [](auto) -> std::future<void> {
                throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
            });
        }
        else {
            detail::reapAsync(std::move(child));
        }
    });
    caller.join();
    QElapsedTimer timer;
    timer.start();
    while (!seen->threadGone && timer.elapsed() < 2000) {
        QThread::msleep(5);
    }
    return seen->correctThread && seen->processGone && seen->threadGone && Test::waitForExit(pid);
}
}

int main(int argc, char** argv)
{
    if (argc != 2) {
        return 1;
    }
    OcctWorker::Client client {QString::fromLocal8Bit(argv[1]), 6000};
    bool first = false;
    {
        QCoreApplication app(argc, argv);
        QObject::connect(&app, &QCoreApplication::aboutToQuit, [&] { first = rejectsExchange(client); });
        QTimer::singleShot(0, &app, &QCoreApplication::quit);
        app.exec();
        first = first && rejectsExchange(client);
    }

    bool restarted = false;
    {
        QCoreApplication app(argc, argv);
        restarted = !cancelled(client);
        QTimer::singleShot(0, &app, &QCoreApplication::quit);
        app.exec();
        restarted = restarted && cancelled(client);
    }
    QCoreApplication app(argc, argv);
    restarted = restarted && !cancelled(client);
    const bool cleaned = checkCleanup(client.executable) && checkCleanup(client.executable, true);
    if (!first || !restarted || !cleaned) {
        qCritical("first shutdown blocked=%d restart allowed=%d cleanup complete=%d",
                  first, restarted, cleaned);
        return 2;
    }
    QTemporaryDir dir;
    if (!dir.isValid()) {
        return 3;
    }
    Session idle;
    auto warm = client;
    warm.session = &idle;
    warm.exchange({2, {{"test", "warm"}}, {}});
    const auto idlePid = static_cast<pid_t>(idle.pid());
    bool exitCleanup = false;
    QObject::connect(&app, &QCoreApplication::aboutToQuit, [&] {
        exitCleanup = checkCleanup(client.executable);
    });
    const auto ready = dir.filePath(QStringLiteral("ready")).toStdString();
    OcctWorker::Frame request {1, {{"test", "hang"}, {"ready", ready}}, {}};
    bool stopped = false;
    std::jthread computation([&] {
        try {
            client.exchange(request);
        }
        catch (const OcctWorker::Error& error) {
            stopped = error.code == OcctWorker::Failure::Cancelled;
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
    return stopped && exitCleanup && delay.isValid() && delay.elapsed() < 1500
            && idle.pid() == 0 && OcctWorker::Test::waitForExit(idlePid)
            && OcctWorker::Test::waitForExit(pid)
        ? 0 : 4;
}
