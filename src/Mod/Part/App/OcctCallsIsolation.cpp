// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctCalls.h"
#include "OcctIsolation.h"
#include "OcctProbes.h"
#include "ProgressIndicator.h"

#include <algorithm>
#include <filesystem>
#include <BRepMesh_IncrementalMesh.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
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
    const std::string& caller,
    std::string document = {},
    bool repeatSlow = false
)
{
    try {
        auto reply = client.calls(algorithm, calls, std::move(document));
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
        if (error.code != OcctWorker::Failure::Timeout || !repeatSlow) {
            OcctWorker::raise(error);
        }
    }
    // Keep the display request's cancellation policy on the longer retry.
    auto retry = client;
    retry.timeoutMs = OcctWorker::backgroundTimeoutMs;
    return send(retry, algorithm, calls, caller);
}

void checkModel(const Occt::Reply& reply)
{
    if (reply.error) {
        std::rethrow_exception(reply.error);
    }
}

// The callers handle OCCT failures, as from the same algorithm in this process.
std::optional<Occt::Reply> toolReply(const std::function<std::optional<Occt::Reply>()>& request)
{
    try {
        auto reply = request();
        if (reply) {
            checkModel(*reply);
        }
        return reply;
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
}

std::optional<std::vector<TopoDS_Shape>> tool(
    OcctWorker::Operation operation,
    const char* name,
    std::vector<Occt::Arg> args,
    std::size_t results = 1,
    const char* algorithm = "tool"
)
{
    if (!OcctWorker::enabled(operation)) {
        return {};
    }
    auto reply = toolReply([&] {
        return send(OcctWorker::applicationClient(), algorithm, {{name, std::move(args)}}, name);
    });
    if (!reply) {
        return {};
    }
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

// The settings of the readers and writers are global in OCCT. The preferences and scripts change them.
Occt::Calls fileSettings(bool writer = false)
{
    Occt::Calls calls;
    for (const auto& [name, value] : Settings::Stats().Items()) {
        const char* text = Interface_Static::CVal(name.ToCString());
        if (text && (writer || !name.StartsWith("write."))) {
            calls.push_back({name.ToCString(), {std::string(text)}});
        }
    }
    return calls;
}

std::optional<Occt::Reply> sendFile(
    const std::string& algorithm,
    const Occt::Calls& calls,
    const char* caller = "file reader",
    std::string document = {}
)
{
    const LongRequest request(
        caller == std::string("file reader") ? "Reading file..." : "Writing file..."
    );
    auto reply = send(request.client, algorithm, calls, caller, std::move(document));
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
        auto calls = kind == FileKind::Brep ? Occt::Calls() : fileSettings();
        calls.push_back({"read", {std::filesystem::absolute(path).string(), int(kind), oneShape}});
        if (auto reply = sendFile("read", calls)) {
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

std::optional<std::string> Part::stepSummary(const std::string& path)
{
    std::optional<Occt::Reply> reply;
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Import)) {
        auto calls = fileSettings();
        calls.push_back({"stepSummary", {std::filesystem::absolute(path).string()}});
        reply = sendFile("stepSummary", calls);
        if (!reply) {
            // Reopening a large STEP file here would defeat process isolation.
            throw OcctWorkerError("STEP summary exceeds the OCCT worker size limit");
        }
    }
    else
#endif
    {
        // Keep the original UTF-8 filename, including on Windows without a worker.
        reply = Occt::replay("stepSummary", {{"stepSummary", {path}}});
        if (reply->error) {
            std::rethrow_exception(reply->error);
        }
    }
    if (reply->document.empty()) {
        return {};
    }
    return std::move(reply->document);
}

std::optional<std::string> Part::readDocument([[maybe_unused]] const DocumentFile& file)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Import)) {
        auto calls = fileSettings();
        calls.push_back(
            {"document",
             {std::filesystem::absolute(file.path).string(),
              int(file.kind),
              file.codePage,
              file.visibleOnly,
              file.autoNaming}}
        );
        if (auto reply = sendFile("document", calls)) {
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

WriteStatus Part::writeFile(
    const TopoDS_Shape& shape,
    const std::string& path,
    FileKind kind,
    const Deflection& deflection
)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Export)) {
        auto calls = kind == FileKind::Stl ? Occt::Calls() : fileSettings(true);
        calls.push_back(
            {"write",
             {shape,
              std::filesystem::absolute(path).string(),
              int(kind),
              deflection.linear,
              deflection.angular}}
        );
        if (const auto reply = sendFile("write", calls, "file writer")) {
            if (reply->counts.size() != 1) {
                throw OcctWorkerError("Rejected OCCT worker message");
            }
            return static_cast<WriteStatus>(reply->counts[0]);
        }
    }
#endif
    return Occt::writeFile(shape, path, kind, deflection);
}

std::optional<bool> Part::writeDocument(
    [[maybe_unused]] const DocumentTarget& target,
    [[maybe_unused]] const std::function<std::string()>& document
)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Export)) {
        auto calls = fileSettings(true);
        calls.push_back(
            {"writeDocument",
             {std::filesystem::absolute(target.path).string(),
              int(target.kind),
              target.author,
              target.organization,
              target.system,
              target.binary}}
        );
        if (const auto reply = sendFile("writeDocument", calls, "file writer", document())) {
            if (reply->counts.size() != 1) {
                throw OcctWorkerError("Rejected OCCT worker message");
            }
            return reply->counts[0] != 0;
        }
    }
#endif
    return {};
}

std::vector<BooleanFault> Part::checkForBoolean(const TopoDS_Shape& copy, const BooleanCheck& options)
{
    std::optional<std::vector<int>> found;
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Boolean)) {
        const LongRequest request("Checking shape...");
        const Occt::Calls calls {
            {"checkForBoolean",
             {copy,
              options.argumentType,
              options.selfIntersection,
              options.smallEdge,
              options.rebuildFace,
              options.continuity,
              options.tangent,
              options.mergeVertex,
              options.mergeEdge,
              options.curveOnSurface,
              options.parallel}}
        };
        if (auto reply = send(request.client, "shapeTool", calls, "Boolean check")) {
            checkModel(*reply);
            found = std::move(reply->counts);
        }
    }
#endif
    if (!found) {
        found = Occt::checkForBoolean(copy, options);
    }

    TopTools_IndexedMapOfShape subShapes;
    TopExp::MapShapes(copy, subShapes);
    std::vector<BooleanFault> faults;
    const auto& values = *found;
    for (std::size_t i = 0; i < values.size();) {
        if (i + 2 > values.size() || values[i + 1] < 0 || values[i + 1] > int(values.size() - i - 2)) {
            throw OcctWorkerError("Rejected OCCT worker message");
        }
        const std::size_t count = values[i + 1];
        auto& fault = faults.emplace_back(BooleanFault {values[i], {}});
        for (i += 2; fault.shapes.size() < count; ++i) {
            if (values[i] < 1 || values[i] > subShapes.Extent()) {
                throw OcctWorkerError("Rejected OCCT worker message");
            }
            fault.shapes.push_back(subShapes(values[i]));
        }
    }
    return faults;
}

TopoDS_Shape Part::pipeAlong(const TopoDS_Shape& spine, const TopoDS_Shape& profile)
{
#ifdef FC_USE_OCCT_WORKER
    if (auto shapes = tool(OcctWorker::Operation::Pipe, "pipeAlong", {spine, profile}, 1, "shapeTool")) {
        return shapes->front();
    }
#endif
    return Occt::pipeAlong(spine, profile);
}

TopoDS_Shape Part::pipeShellAlong(
    const TopoDS_Shape& spine,
    const std::vector<TopoDS_Shape>& profiles,
    bool solid,
    bool frenet,
    int transition
)
{
#ifdef FC_USE_OCCT_WORKER
    std::vector<Occt::Arg> args {solid, frenet, transition, spine};
    args.insert(args.end(), profiles.begin(), profiles.end());
    if (auto shapes
        = tool(OcctWorker::Operation::Pipe, "pipeShellAlong", std::move(args), 1, "shapeTool")) {
        return shapes->front();
    }
#endif
    return Occt::pipeShellAlong(
        spine,
        profiles,
        solid,
        frenet,
        transition,
        std::make_unique<ProgressIndicator>()->Start()
    );
}

TopoDS_Shape Part::projectOnto(const TopoDS_Shape& target, const std::vector<TopoDS_Shape>& shapes)
{
#ifdef FC_USE_OCCT_WORKER
    std::vector<Occt::Arg> args {target};
    args.insert(args.end(), shapes.begin(), shapes.end());
    if (auto results
        = tool(OcctWorker::Operation::Projection, "projectOnto", std::move(args), 1, "shapeTool")) {
        return results->front();
    }
#endif
    return Occt::projectOnto(target, shapes);
}

TopoDS_Shape Part::offsetFaces(
    const TopoDS_Shape& solid,
    const std::vector<std::pair<TopoDS_Shape, double>>& faces
)
{
#ifdef FC_USE_OCCT_WORKER
    std::vector<Occt::Arg> args {solid};
    for (const auto& [face, offset] : faces) {
        args.emplace_back(face);
        args.emplace_back(offset);
    }
    if (auto shapes
        = tool(OcctWorker::Operation::Offset, "offsetFaces", std::move(args), 1, "shapeTool")) {
        return shapes->front();
    }
#endif
    return Occt::offsetFaces(solid, faces);
}

TopoDS_Shape Part::offsetWire(const TopoDS_Wire& wire, double distance)
{
#ifdef FC_USE_OCCT_WORKER
    if (auto shapes
        = tool(OcctWorker::Operation::Offset, "offsetWire", {wire, distance}, 1, "shapeTool")) {
        return shapes->front();
    }
#endif
    return Occt::offsetWire(wire, distance);
}

TopoDS_Shape Part::repairFace(const TopoDS_Face& face)
{
#ifdef FC_USE_OCCT_WORKER
    if (auto shapes = tool(OcctWorker::Operation::Repair, "repairFace", {face}, 1, "shapeTool")) {
        return shapes->front();
    }
#endif
    return Occt::repairFace(face);
}

TopoDS_Wire Part::connectWire(const TopoDS_Wire& wire, double precision, const TopoDS_Face& face, bool sort)
{
    probe(
        "shapeTool",
        [&] { return Occt::Calls {{"connectWire", {wire, precision, face, sort}}}; },
        false
    );
    return Occt::connectWire(wire, precision, face, sort);
}

TopoDS_Wire Part::joinWire(const TopoDS_Wire& wire, double tolerance)
{
    probe("shapeTool", [&] { return Occt::Calls {{"joinWire", {wire, tolerance}}}; }, false);
    return Occt::joinWire(wire, tolerance);
}

void Part::meshShape(const TopoDS_Shape& shape, const IMeshTools_Parameters& parameters)
{
    if (shape.IsNull()) {
        return;
    }
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Mesh)) {
        if (Occt::isMeshed(shape, parameters)) {
            return;
        }
        const auto reply = toolReply([&] {
            auto client = OcctWorker::applicationClient();
            // A cancelled recompute still has to show the shapes that it finished.
            client.cancelRequested = nullptr;
            client.largeCancelRequested = nullptr;
            return send(client, "mesh", Occt::describeMesh(shape, parameters), "mesh", {}, true);
        });
        if (reply) {
            Occt::applyMesh(shape, reply->document);
            return;
        }
    }
#endif
    BRepMesh_IncrementalMesh(shape, parameters);
}

void Part::meshShape(const TopoDS_Shape& shape, double deflection, bool relative, double angle, bool parallel)
{
    IMeshTools_Parameters parameters;
    parameters.Deflection = deflection;
    parameters.Relative = relative;
    parameters.Angle = angle;
    parameters.InParallel = parallel;
    meshShape(shape, parameters);
}

void Part::probe(
    [[maybe_unused]] const char* algorithm,
    [[maybe_unused]] const std::function<Occt::Calls()>& calls,
    [[maybe_unused]] bool script
)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(script ? OcctWorker::Operation::Script : OcctWorker::Operation::Repair)) {
        std::optional<Occt::Reply> reply;
        if (script) {
            const LongRequest request("Computing shape...");
            reply = send(request.client, algorithm, calls(), algorithm);
        }
        else {
            reply = send(OcctWorker::applicationClient(), algorithm, calls(), algorithm);
        }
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
        // A previous Perform may have run only in the worker. Replay the whole
        // 2D operation locally on a size limit, including its recorded inputs.
        if (algorithm.ends_with("2d")) {
            auto reply = Occt::replay(algorithm, request);
            checkModel(reply);
            return reply;
        }
        // Too large. The Python object computes from now on.
        enabled = false;
    }
#endif
    return {};
}
