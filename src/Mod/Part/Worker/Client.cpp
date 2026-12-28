// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Client.h"
#include "ProcessCleanup.h"

#include <algorithm>
#include <exception>
#include <memory>
#include <sys/stat.h>
#include <QFile>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QProcess>

namespace OcctWorker
{
namespace
{
std::atomic_bool stopping {false};
constexpr std::size_t largeRequest = 16 * 1024 * 1024;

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

Session::~Session()
{
    reset();
}

void Session::reset()
{
    if (idle) {
        stopProcess(std::move(idle));
    }
}

void Client::checkCancellation() const
{
    if (quitting() || (cancelled && cancelled->load()) || (cancelRequested && cancelRequested())) {
        throw Error(Failure::Cancelled, "OCCT computation cancelled");
    }
}

Frame Client::exchange(const Frame& input) const
{
    if (largeTimeoutMs > timeoutMs && input.geometry.size() > largeRequest) {
        auto large = *this;
        large.timeoutMs = largeTimeoutMs;
        if (largeCancelRequested) {
            large.cancelRequested = largeCancelRequested;
        }
        return large.exchange(input);
    }
    require(QFileInfo(executable).isAbsolute() && timeoutMs > 0);
    QDeadlineTimer deadline(timeoutMs, Qt::PreciseTimer);
    const bool longRequest = timeoutMs > 60000;
    if (session) {
        // The package may be upgraded or removed while a process is idle.
        struct stat info {};
        const bool present = ::stat(QFile::encodeName(executable).constData(), &info) == 0;
        const auto device = static_cast<std::uint64_t>(info.st_dev);
        const auto inode = static_cast<std::uint64_t>(info.st_ino);
        if (session->idle) {
            auto& idle = *session->idle;
            // Poll once for exit even on a thread without a Qt event loop.
            if (session->expires.hasExpired() || idle.program() != executable || !present
                || session->device != device || session->inode != inode
                || idle.processEnvironment().contains(QStringLiteral("FCOW_LONG_REQUEST")) != longRequest
                || idle.waitForFinished(0) || idle.state() != QProcess::Running
                || idle.bytesAvailable()) {
                session->reset();
            }
        }
        session->device = device;
        session->inode = inode;
    }
    auto process = session ? std::move(session->idle) : nullptr;
    const bool launch = !process;
    if (launch) {
        process = std::make_unique<QProcess>();
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
        if (longRequest) {
            environment.insert(QStringLiteral("FCOW_LONG_REQUEST"), QStringLiteral("1"));
        }
        process->setProcessEnvironment(environment);
    }

    ReplyReader reader(input.id, session != nullptr);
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
            if (launch) {
                QStringList args;
                if (session) {
                    args << QStringLiteral("--persistent");
                    if (auto* app = QCoreApplication::instance()) {
                        // The listener stays on the caller thread even if a failed
                        // QProcess is handed to a background reaper.
                        session->listener = std::make_unique<QObject>();
                        const auto retire = [slot = session] { slot->reset(); };
                        auto* context = session->listener.get();
                        QObject::connect(app, &QCoreApplication::aboutToQuit, context, retire);
                        QObject::connect(app, &QObject::destroyed, context, retire);
                    }
                }
                process->start(executable, args);
                while (!process->waitForStarted(interval())) {
                    check();
                    if (process->state() != QProcess::Starting) {
                        throw Error(Failure::Launch, "Cannot start OCCT worker");
                    }
                }
            }
            check();
            if (process->write(packet.data(), packet.size()) != qint64(packet.size())) {
                throw Error(Failure::Crash, "Cannot write to OCCT worker");
            }
            if (!session) {
                process->closeWriteChannel();
            }
        }
        // QProcess pumps both pipes without a nested GUI event loop.
        while (process->state() != QProcess::NotRunning) {
            check();
            if (session) {
                process->waitForReadyRead(interval());
            }
            else {
                process->waitForFinished(interval());
            }
            drain();
            if (reader.reusable()) {
                check();
                auto reply = reader.finish();
                require(reply.metadata.contains("status") && reply.metadata["status"] == "OK");
                if (process->state() != QProcess::Running) {
                    throw Error(Failure::Crash, "OCCT worker exited abnormally");
                }
                session->expires = QDeadlineTimer(30000);
                session->idle = std::move(process);
                return reply;
            }
        }
        drain();
        check();
        if (process->exitStatus() != QProcess::NormalExit || process->exitCode() != 0) {
            throw Error(Failure::Crash, "OCCT worker exited abnormally");
        }
    }
    catch (...) {
        if (process) {
            stopProcess(std::move(process));
        }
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

Result Client::compute(Frame input) const
{
    addSteps(input, steps);
    try {
        auto result = decode(exchange(input), input);
        checkCancellation();
        return result;
    }
    catch (...) {
        // A syntactically complete reply can still contain invalid geometry/history.
        if (session) {
            session->reset();
        }
        throw;
    }
}

Result Client::booleanOperation(const Shapes& operands, BooleanOp op, double fuzzy,
                                bool approximation) const
{
    checkCancellation();
    const auto input = booleanRequest(nextId.fetch_add(1), operands, op, fuzzy, approximation);
    return compute(input);
}

Result Client::wireOffset(const TopoDS_Shape& source, const Shapes& wires,
                          const WireOffset& params) const
{
    checkCancellation();
    return compute(wireOffsetRequest(nextId.fetch_add(1), source, wires, params));
}

Result Client::loft(const Shapes& named, const Shapes& profiles, const Loft& params) const
{
    checkCancellation();
    return compute(loftRequest(nextId.fetch_add(1), named, profiles, params));
}

Result Client::pipeShell(const Shapes& named, const TopoDS_Shape& spine, const Shapes& profiles,
                         const PipeShell& params) const
{
    checkCancellation();
    return compute(pipeShellRequest(nextId.fetch_add(1), named, spine, profiles, params));
}

Result Client::pipe(const TopoDS_Shape& spine, const TopoDS_Shape& profile,
                    std::optional<double> finish) const
{
    checkCancellation();
    return compute(pipeRequest(nextId.fetch_add(1), spine, profile, finish));
}

Result Client::rebuild(const Shapes& named, const Shapes& pieces, Part::Rebuild kind,
                       const std::vector<double>& values) const
{
    checkCancellation();
    return compute(rebuildRequest(nextId.fetch_add(1), named, pieces, kind, values));
}

Result Client::refine(const TopoDS_Shape& source) const
{
    checkCancellation();
    return compute(refineRequest(nextId.fetch_add(1), source));
}

Part::RepairResult Client::repair(Part::Repair kind, const Shapes& shapes,
                                  const std::vector<double>& values) const
{
    checkCancellation();
    auto reply = compute(repairRequest(nextId.fetch_add(1), kind, shapes, values));
    return {reply.extra.front().front(), std::move(*reply.followed.states)};
}

Result Client::thickness(const TopoDS_Shape& source, const Shapes& faces, const Offset& params) const
{
    checkCancellation();
    return compute(thicknessRequest(nextId.fetch_add(1), source, faces, params));
}

Result Client::generalFuse(const Shapes& operands, double fuzzy) const
{
    checkCancellation();
    return compute(generalFuseRequest(nextId.fetch_add(1), operands, fuzzy));
}

Result Client::draft(const TopoDS_Shape& source, const Shapes& faces, const Draft& params) const
{
    checkCancellation();
    return compute(draftRequest(nextId.fetch_add(1), source, faces, params));
}

Result Client::defeaturing(const TopoDS_Shape& source, const Shapes& faces) const
{
    checkCancellation();
    return compute(defeaturingRequest(nextId.fetch_add(1), source, faces));
}

Result Client::prismUntil(const Shapes& named, const TopoDS_Shape& base, const TopoDS_Shape& profile,
                          const TopoDS_Shape& support, const TopoDS_Shape& upTo,
                          const gp_Dir& direction, int mode) const
{
    checkCancellation();
    return compute(prismUntilRequest(nextId.fetch_add(1), named, base, profile, support, upTo,
                                     direction, mode));
}

Part::HiddenLines Client::hiddenLines(const TopoDS_Shape& shape, const HLRAlgo_Projector& projector,
                                      const Part::HiddenLineOptions& options) const
{
    checkCancellation();
    const auto reply = compute(hiddenLinesRequest(nextId.fetch_add(1), shape, projector, options));
    const auto& shapes = reply.extra.front();
    Part::HiddenLines lines;
    const auto middle = shapes.begin() + lines.visible.size();
    std::copy(shapes.begin(), middle, lines.visible.begin());
    std::copy(middle, shapes.end(), lines.hidden.begin());
    return lines;
}

TopoDS_Shape Client::splitFlat(const Shapes& shapes, double fuzzy, bool keepInputs,
                               std::string& warnings) const
{
    checkCancellation();
    auto reply = compute(splitFlatRequest(nextId.fetch_add(1), shapes, fuzzy, keepInputs));
    warnings = std::move(reply.message);
    return reply.extra.front().front();
}

TopoDS_Shape Client::revolutionUntil(const Part::RevolutionUntil& params) const
{
    checkCancellation();
    return compute(revolutionUntilRequest(nextId.fetch_add(1), params)).extra.front().front();
}

TopoDS_Shape Client::primitive(const Part::PrimitiveSpec& params) const
{
    checkCancellation();
    return compute(primitiveRequest(nextId.fetch_add(1), params)).extra.front().front();
}

Shapes Client::transform(const TopoDS_Shape& shape, const std::vector<gp_Trsf>& trsfs, bool copy) const
{
    checkCancellation();
    return compute(transformRequest(nextId.fetch_add(1), shape, trsfs, copy)).extra.front();
}

TopoDS_Shape Client::transform(const TopoDS_Shape& shape, const gp_GTrsf& trsf, bool copySource,
                               bool copy) const
{
    checkCancellation();
    return compute(transformRequest(nextId.fetch_add(1), shape, trsf, copySource, copy))
        .extra.front().front();
}

Result Client::sweep(const TopoDS_Shape& base, const Part::SweepSpec& params) const
{
    checkCancellation();
    return compute(sweepRequest(nextId.fetch_add(1), base, params));
}

Part::SurfaceReply Client::surface(const Part::SurfaceCall& call) const
{
    checkCancellation();
    return compute(surfaceRequest(nextId.fetch_add(1), call)).surface;
}

Part::Occt::Reply Client::calls(const std::string& algorithm, const Part::Occt::Calls& calls,
                                std::string document) const
{
    checkCancellation();
    return compute(callsRequest(nextId.fetch_add(1), algorithm, calls, std::move(document))).calls;
}

Result Client::offset(const TopoDS_Shape& source, const Offset& params) const
{
    checkCancellation();
    const auto input = offsetRequest(nextId.fetch_add(1), source, params);
    return compute(input);
}

Result Client::chamfer(const TopoDS_Shape& base, const Shapes& edges, const Sizes& sizes,
                       const Chamfer& params) const
{
    checkCancellation();
    const auto input = chamferRequest(nextId.fetch_add(1), base, edges, sizes, params);
    return compute(input);
}

Result Client::fillet(const TopoDS_Shape& base, const Shapes& edges, const Sizes& radii) const
{
    checkCancellation();
    auto input = request(nextId.fetch_add(1), base, edges, radii);
    return compute(input);
}
}  // namespace OcctWorker
