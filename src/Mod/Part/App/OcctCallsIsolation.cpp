// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctCalls.h"
#include "OcctIsolation.h"
#include "OcctProbes.h"

#include <algorithm>
#include <filesystem>
#include <Standard_Failure.hxx>
#include <Base/Console.h>
#include <Base/Sequencer.h>

#ifdef FC_USE_OCCT_WORKER
# include <Interface_Static.hxx>
# include <Message.hxx>
# include <Message_Messenger.hxx>
# include <MoniTool_TypedValue.hxx>
# include <Mod/Part/Worker/PartBridge.h>
#endif

using namespace Part;

namespace
{
using Occt::Triple;

[[maybe_unused]] Triple triple(const gp_XYZ& v)
{
    return {v.X(), v.Y(), v.Z()};
}

#ifdef FC_USE_OCCT_WORKER
// No value means that the model exceeds the limits of the worker protocol. No worker failed on it,
// so the caller can compute it in this process.
std::optional<Occt::Reply> send(
    const OcctWorker::Client& client,
    const std::string& algorithm,
    const Occt::Calls& calls,
    const std::string& caller
)
{
    try {
        auto reply = client.calls(algorithm, calls);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        Base::Console().log("OCCT worker: {} completed\n", caller);
        return reply;
    }
    catch (const OcctWorker::Error& error) {
        if (error.code == OcctWorker::Failure::Limit) {
            Base::Console().warning("The model is too large for the OCCT worker: {}\n", caller);
            return {};
        }
        OcctWorker::raise(error);
    }
}

void checkModel(const Occt::Reply& reply)
{
    if (reply.error) {
        std::rethrow_exception(reply.error);
    }
}

// The callers handle OCCT failures, as from the same algorithm in this process.
std::optional<std::vector<TopoDS_Shape>> tool(
    OcctWorker::Operation operation,
    const char* name,
    std::vector<Occt::Arg> args,
    std::size_t results = 1
)
{
    if (!OcctWorker::enabled(operation)) {
        return {};
    }
    std::optional<Occt::Reply> reply;
    try {
        reply = send(OcctWorker::applicationClient(), "tool", {{name, std::move(args)}}, name);
    }
    catch (const Base::AbortException&) {
        throw OcctWorkerFailure("User aborted");
    }
    catch (const OcctWorkerError& error) {
        throw OcctWorkerFailure(error.what());
    }
    catch (const Base::Exception& error) {
        throw Standard_Failure(error.what());
    }
    if (!reply) {
        return {};
    }
    checkModel(*reply);
    if (reply->shapes.size() != results) {
        throw OcctWorkerFailure("Rejected OCCT worker message");
    }
    return std::move(reply->shapes);
}

struct Settings: MoniTool_TypedValue
{
    using MoniTool_TypedValue::Stats;
};

// Files and scripts can take minutes. The progress bar delivers the Escape key meanwhile.
struct LongRequest
{
    explicit LongRequest(const char* text)
        : client(OcctWorker::applicationClient())
    {
        client.timeoutMs = OcctWorker::backgroundTimeoutMs;
        // In a background thread the progress bar belongs to another operation.
        if (client.cancelRequested) {
            progress.emplace(text, 0);
            client.cancelRequested = OcctWorker::askCancel;
        }
    }

    std::optional<Base::SequencerLauncher> progress;
    OcctWorker::Client client;
};

// The reader settings are global in OCCT. The preferences and scripts change them.
Occt::Calls readerSettings()
{
    Occt::Calls calls;
    for (const auto& [name, value] : Settings::Stats().Items()) {
        const char* text = Interface_Static::CVal(name.ToCString());
        if (text && !name.StartsWith("write.")) {
            calls.push_back({name.ToCString(), {std::string(text)}});
        }
    }
    return calls;
}

std::optional<Occt::Reply> sendRead(const std::string& algorithm, const Occt::Calls& calls)
{
    const LongRequest request("Reading file...");
    auto reply = send(request.client, algorithm, calls, "file reader");
    if (reply) {
        for (const auto& [gravity, text] : reply->messages) {
            Message::DefaultMessenger()->Send(text.c_str(), static_cast<Message_Gravity>(gravity));
        }
        checkModel(*reply);
    }
    return reply;
}

// The Python classes read these values without a check.
bool complete(const std::string& algorithm, const std::string& call, const Occt::Reply& reply)
{
    const auto shapes = reply.shapes.size();
    const auto counts = reply.counts.size();
    if (algorithm == "pipeShell") {
        return call == "simulate" || (counts > 2 && (!reply.counts[0] || shapes > 2));
    }
    if (algorithm == "filling") {
        return counts == 1
            && (!reply.counts[0] || (call == "error" ? reply.numbers.size() == 1 : shapes == 1 && reply.numbers.size() == 3));
    }
    if (algorithm == "featurePrism") {
        return call == "curves" || (shapes == 1 && (call == "centerCurve" || counts == 1));
    }
    if (algorithm == "hiddenLines") {
        return shapes == (call == "edges" ? 1 : 11);
    }
    if (algorithm.ends_with("2d")) {
        return call == "result" ? shapes == 3 : counts == 1;
    }
    return shapes == 1;
}
#endif
}  // namespace

std::optional<std::vector<TopoDS_Shape>> Part::readFile(const std::string& path, FileKind kind, bool oneShape)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Import)) {
        auto calls = kind == FileKind::Brep ? Occt::Calls() : readerSettings();
        calls.push_back({"read", {std::filesystem::absolute(path).string(), int(kind), oneShape}});
        if (auto reply = sendRead("read", calls)) {
            if (reply->counts.size() != 1 || (reply->counts[0] && oneShape && reply->shapes.size() != 1)) {
                throw OcctWorkerError("Rejected OCCT worker message");
            }
            if (!reply->counts[0]) {
                return {};
            }
            return std::move(reply->shapes);
        }
    }
#endif
    return Occt::readFile(path, kind, oneShape);
}

std::optional<std::string> Part::readDocument([[maybe_unused]] const DocumentFile& file)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Import)) {
        auto calls = readerSettings();
        calls.push_back(
            {"document",
             {std::filesystem::absolute(file.path).string(),
              int(file.kind),
              file.codePage,
              file.visibleOnly,
              file.autoNaming}}
        );
        if (auto reply = sendRead("document", calls)) {
            return std::move(reply->document);
        }
    }
#endif
    return {};
}

std::vector<TopoDS_Shape> Part::normalProjections(
    const TopoDS_Shape& target,
    const std::vector<TopoDS_Shape>& shapes
)
{
    if (shapes.empty()) {
        return {};
    }
#ifdef FC_USE_OCCT_WORKER
    std::vector<Occt::Arg> args {target};
    args.insert(args.end(), shapes.begin(), shapes.end());
    if (auto results = tool(OcctWorker::Operation::Projection, "normalProjection", std::move(args), shapes.size())) {
        return std::move(*results);
    }
#endif
    return Occt::normalProjections(target, shapes);
}

std::vector<TopoDS_Shape> Part::cutByHalfSpaces(
    const TopoDS_Shape& shape,
    const std::vector<TopoDS_Shape>& planes,
    const std::vector<gp_Pnt>& points
)
{
#ifdef FC_USE_OCCT_WORKER
    std::vector<Occt::Arg> args {shape};
    for (std::size_t i = 0; i < planes.size(); ++i) {
        args.emplace_back(planes[i]);
        args.emplace_back(triple(points.at(i).XYZ()));
    }
    if (auto shapes = tool(OcctWorker::Operation::Boolean, "cutByHalfSpaces", std::move(args), planes.size())) {
        return std::move(*shapes);
    }
#endif
    return Occt::cutByHalfSpaces(shape, planes, points);
}

TopoDS_Shape Part::extrudeTool(const TopoDS_Shape& profile, const gp_Vec& vector, bool fill)
{
#ifdef FC_USE_OCCT_WORKER
    if (auto shapes = tool(OcctWorker::Operation::TechDraw, "extrudeTool", {profile, triple(vector.XYZ()), fill})) {
        return shapes->front();
    }
#endif
    return Occt::extrudeTool(profile, vector, fill);
}

TopoDS_Shape Part::cylinderTool(const gp_Ax2& axes, double radius, double height)
{
#ifdef FC_USE_OCCT_WORKER
    if (auto shapes = tool(
            OcctWorker::Operation::TechDraw,
            "cylinderTool",
            {triple(axes.Location().XYZ()), triple(axes.Direction().XYZ()), triple(axes.XDirection().XYZ()), radius, height}
        )) {
        return shapes->front();
    }
#endif
    return Occt::cylinderTool(axes, radius, height);
}

TopoDS_Shape Part::planarFace(const std::vector<TopoDS_Shape>& wires, bool onXY)
{
#ifdef FC_USE_OCCT_WORKER
    std::vector<Occt::Arg> args {onXY};
    args.insert(args.end(), wires.begin(), wires.end());
    if (auto shapes = tool(OcctWorker::Operation::TechDraw, "planarFace", std::move(args))) {
        return shapes->front();
    }
#endif
    return Occt::planarFace(wires, onXY);
}

std::vector<TopoDS_Shape> Part::projectFaces(
    const std::vector<TopoDS_Shape>& faces,
    const HLRAlgo_Projector& projector,
    double tolerance
)
{
#ifdef FC_USE_OCCT_WORKER
    // One request for all faces.
    if (!faces.empty()) {
        std::vector<Occt::Arg> args {tolerance};
        Occt::addProjector(args, projector);
        args.insert(args.end(), faces.begin(), faces.end());
        if (auto shapes = tool(OcctWorker::Operation::TechDraw, "projectFaces", std::move(args), faces.size())) {
            return std::move(*shapes);
        }
    }
#endif
    return Occt::projectFaces(faces, projector, tolerance);
}

std::vector<TopoDS_Shape> Part::cleanWires(
    const std::vector<TopoDS_Shape>& edges,
    double precision,
    double tolerance
)
{
#ifdef FC_USE_OCCT_WORKER
    // One request for all wires.
    if (!edges.empty()) {
        std::vector<Occt::Arg> args {precision, tolerance};
        args.insert(args.end(), edges.begin(), edges.end());
        if (auto wires
            = tool(OcctWorker::Operation::TechDraw, "cleanWires", std::move(args), edges.size())) {
            return std::move(*wires);
        }
    }
#endif
    return Occt::cleanWires(edges, precision, tolerance);
}

void Part::probe(
    [[maybe_unused]] const char* algorithm,
    [[maybe_unused]] const std::function<Occt::Calls()>& calls
)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Script)) {
        const LongRequest request("Computing shape...");
        const auto reply = send(request.client, algorithm, calls(), algorithm);
        try {
            if (reply) {
                checkModel(*reply);
            }
        }
        catch (const Standard_Failure& error) {
            Base::Console().log("OCCT worker: {} test ended with {}\n", algorithm, error.what());
        }
    }
#endif
}

void Part::probeFix(
    ShapeFix_Root* tool,
    const char* action,
    const std::vector<Occt::Arg>& args,
    const Occt::Calls& settings
)
{
    probe("fix", [&] {
        auto calls = Occt::describeTool(*tool);
        calls.insert(calls.begin(), {tool->DynamicType()->Name(), {}});
        calls.insert(calls.end(), settings.begin(), settings.end());
        calls.push_back({action, args});
        return calls;
    });
}

void Part::probeFix(
    const char* kind,
    const char* action,
    const std::vector<Occt::Arg>& args,
    const Occt::Calls& inputs
)
{
    probe("fix", [&] {
        Occt::Calls calls {{kind, {}}};
        calls.insert(calls.end(), inputs.begin(), inputs.end());
        calls.push_back({action, args});
        return calls;
    });
}

OcctRecorder::OcctRecorder(const char* algorithm)
    : algorithm(algorithm)
#ifdef FC_USE_OCCT_WORKER
    , enabled(OcctWorker::enabled(OcctWorker::Operation::Script))
#else
    , enabled(false)
#endif
{}

void OcctRecorder::add(const char* name, std::vector<Occt::Arg> args)
{
    if (enabled) {
        calls.push_back({name, std::move(args)});
        replies.clear();
    }
}

std::optional<Occt::Reply> OcctRecorder::ask(
    [[maybe_unused]] const char* name,
    [[maybe_unused]] std::vector<Occt::Arg> args,
    [[maybe_unused]] std::optional<std::size_t> inputs
)
{
#ifdef FC_USE_OCCT_WORKER
    if (enabled) {
        Occt::Call call {name, std::move(args)};
        const std::size_t count = inputs.value_or(calls.size());
        const auto known = std::ranges::find_if(replies, [&](const Known& item) {
            return item.inputs == count && item.call == call;
        });
        if (known != replies.end()) {
            return known->reply;
        }
        Occt::Calls request(calls.begin(), calls.begin() + count);
        request.push_back(call);
        const LongRequest longRequest("Computing shape...");
        if (auto reply = send(longRequest.client, algorithm, request, algorithm)) {
            checkModel(*reply);
            if (!complete(algorithm, call.name, *reply)) {
                throw OcctWorkerError("Rejected OCCT worker message");
            }
            replies.push_back({count, std::move(call), *reply});
            return reply;
        }
        // Too large. The Python object computes from now on.
        enabled = false;
    }
#endif
    return {};
}
