// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Client.h"

#include <algorithm>
#include <sstream>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QProcess>

namespace OcctWorker
{
void Client::checkCancellation() const
{
    if ((cancelled && cancelled->load()) || (cancelRequested && cancelRequested())) {
        throw Error(Failure::Cancelled, "OCCT computation cancelled");
    }
}

Frame Client::exchange(const Frame& input) const
{
    require(QFileInfo(executable).isAbsolute() && timeoutMs > 0);
    QDeadlineTimer deadline(timeoutMs, Qt::PreciseTimer);
    std::string bytes;
    std::size_t expected = 0;
    bool overflow = false;
    QProcess process;
    QProcessEnvironment environment;
    environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    process.setProcessEnvironment(environment);

    auto drain = [&] {
        // Discard diagnostic text. A worker may print private model details.
        process.readAllStandardError();
        const auto chunk = process.readAllStandardOutput();
        if (overflow) {
            return;
        }
        const auto limit = expected ? expected : headerSize + maxMetadata + maxGeometry;
        if (std::size_t(chunk.size()) > limit - bytes.size()) {
            overflow = true;
            process.kill();
            return;
        }
        bytes.append(chunk.constData(), chunk.size());
    };
    QObject::connect(&process, &QProcess::readyReadStandardOutput, drain);
    QObject::connect(&process, &QProcess::readyReadStandardError, drain);

    auto check = [&] {
        checkCancellation();
        if (deadline.hasExpired()) {
            throw Error(Failure::Timeout, "OCCT computation timed out");
        }
    };

    check();
    const auto packet = encode(input, Kind::Request);
    check();
    process.start(executable, QStringList {});
    try {
        if (!process.waitForStarted(int(deadline.remainingTime()))) {
            check();
            throw Error(Failure::Launch, "Cannot start OCCT worker");
        }
        if (process.write(packet.data(), packet.size()) != qint64(packet.size())) {
            throw Error(Failure::Crash, "Cannot write to OCCT worker");
        }
        process.closeWriteChannel();
        // QProcess pumps both pipes during blocking waits. Do not run a nested
        // GUI event loop while the document is recomputing.
        while (process.state() != QProcess::NotRunning) {
            check();
            process.waitForFinished(int(std::min<qint64>(25, deadline.remainingTime())));
            drain();
            if (!expected && bytes.size() >= headerSize) {
                expected = frameSize(bytes, Kind::Reply);
                require(bytes.size() <= expected);
            }
        }
        drain();
        check();
        require(!overflow);
        if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
            throw Error(Failure::Crash, "OCCT worker exited abnormally");
        }
    }
    catch (...) {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(-1);
        }
        throw;
    }

    std::istringstream stream(std::move(bytes));
    std::uint64_t id = 0;
    auto reply = read(stream, Kind::Reply, id);
    require(id == input.id);
    check();
    return reply;
}

namespace
{
std::atomic<std::uint64_t> nextId {1};
}

Result Client::booleanOperation(const Shapes& operands, BooleanOp op, double fuzzy) const
{
    const auto input = booleanRequest(nextId.fetch_add(1), operands, op, fuzzy);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}

Result Client::offset(const TopoDS_Shape& source, const Offset& params) const
{
    const auto input = offsetRequest(nextId.fetch_add(1), source, params);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}

Result Client::chamfer(const TopoDS_Shape& base, const Shapes& edges, const Chamfer& params) const
{
    const auto input = chamferRequest(nextId.fetch_add(1), base, edges, params);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}

Result Client::fillet(const TopoDS_Shape& base, const Shapes& edges, double radius) const
{
    auto input = request(nextId.fetch_add(1), base, edges, radius);
    auto result = decode(exchange(input), input);
    checkCancellation();
    return result;
}
}  // namespace OcctWorker
