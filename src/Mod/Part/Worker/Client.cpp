// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Client.h"
#include "ProcessCleanup.h"

#include <algorithm>
#include <exception>
#include <memory>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QProcess>

namespace OcctWorker
{
namespace
{
std::atomic_bool stopping {false};

// Register before the first exchange, including when loaded into an existing app.
// Qt runs startup routines again for each new application instance.
void observeShutdown()
{
    stopping.store(false);
    auto* app = QCoreApplication::instance();
    QObject::connect(app, &QCoreApplication::aboutToQuit, app, [] { stopping.store(true); },
                     Qt::DirectConnection);
}
Q_COREAPP_STARTUP_FUNCTION(observeShutdown)

bool quitting()
{
    return stopping.load() || QCoreApplication::closingDown();
}

void stopProcess(std::unique_ptr<QProcess> process)
{
    if (process->state() == QProcess::NotRunning) {
        return;
    }
    process->kill();
    if (process->waitForFinished(100) || process->state() == QProcess::NotRunning) {
        return;
    }

    detail::reapAsync(std::move(process));
}
}  // namespace

void Client::checkCancellation() const
{
    if (quitting() || (cancelled && cancelled->load()) || (cancelRequested && cancelRequested())) {
        throw Error(Failure::Cancelled, "OCCT computation cancelled");
    }
}

Frame Client::exchange(const Frame& input) const
{
    require(QFileInfo(executable).isAbsolute() && timeoutMs > 0);
    QDeadlineTimer deadline(timeoutMs, Qt::PreciseTimer);
    auto process = std::make_unique<QProcess>();
    QProcessEnvironment environment;
    environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    process->setProcessEnvironment(environment);

    ReplyReader reader(input.id);
    std::exception_ptr readError;
    auto drain = [&] {
        // Never propagate an exception through a Qt signal.
        try {
            process->readAllStandardError();
            const auto chunk = process->readAllStandardOutput();
            if (!readError && !chunk.isEmpty()) {
                reader.append({chunk.constData(), std::size_t(chunk.size())});
            }
        }
        catch (...) {
            readError = std::current_exception();
            process->kill();
        }
    };
    auto check = [&] {
        checkCancellation();
        if (readError) {
            std::rethrow_exception(readError);
        }
        if (deadline.hasExpired()) {
            throw Error(Failure::Timeout, "OCCT computation timed out");
        }
    };
    auto interval = [&] { return int(std::min<qint64>(25, deadline.remainingTime())); };

    try {
        // Disconnect both callbacks before transferring ownership on failure.
        QObject listener;
        QObject::connect(process.get(), &QProcess::readyReadStandardOutput, &listener, drain);
        QObject::connect(process.get(), &QProcess::readyReadStandardError, &listener, drain);
        {
            check();
            const auto packet = encode(input, Kind::Request);
            check();
            process->start(executable, QStringList {});
            while (!process->waitForStarted(interval())) {
                check();
                if (process->state() != QProcess::Starting) {
                    throw Error(Failure::Launch, "Cannot start OCCT worker");
                }
            }
            check();
            if (process->write(packet.data(), packet.size()) != qint64(packet.size())) {
                throw Error(Failure::Crash, "Cannot write to OCCT worker");
            }
            process->closeWriteChannel();
        }
        // QProcess pumps both pipes without a nested GUI event loop.
        while (process->state() != QProcess::NotRunning) {
            check();
            process->waitForFinished(interval());
            drain();
        }
        drain();
        check();
        if (process->exitStatus() != QProcess::NormalExit || process->exitCode() != 0) {
            throw Error(Failure::Crash, "OCCT worker exited abnormally");
        }
    }
    catch (...) {
        stopProcess(std::move(process));
        throw;
    }

    auto reply = reader.finish();
    check();
    return reply;
}

namespace
{
std::atomic<std::uint64_t> nextId {1};
}

Result Client::booleanOperation(const Shapes& operands, BooleanOp op, double fuzzy) const
{
    checkCancellation();
    const auto input = booleanRequest(nextId.fetch_add(1), operands, op, fuzzy);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}

Result Client::offset(const TopoDS_Shape& source, const Offset& params) const
{
    checkCancellation();
    const auto input = offsetRequest(nextId.fetch_add(1), source, params);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}

Result Client::chamfer(const TopoDS_Shape& base, const Shapes& edges, const Chamfer& params) const
{
    checkCancellation();
    const auto input = chamferRequest(nextId.fetch_add(1), base, edges, params);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}

Result Client::fillet(const TopoDS_Shape& base, const Shapes& edges, double radius) const
{
    checkCancellation();
    auto input = request(nextId.fetch_add(1), base, edges, radius);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}
}  // namespace OcctWorker
