// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Application side only. Never link the standalone worker to FreeCAD or Qt.
#include "Client.h"
#include <App/Application.h>
#include <Base/Console.h>
#include <Base/Exception.h>
#include <Base/Sequencer.h>
#include <Mod/Part/App/OcctIsolation.h>
#include <Mod/Part/App/TopoShape.h>
#include <Mod/Part/App/TopoShapeOpCode.h>
#include <QCoreApplication>
#include <QDir>
#include <QThread>
#include <algorithm>
#include <cstring>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <BRepTools_ReShape.hxx>
#include <Geom2d_Curve.hxx>
#include <Geom_Surface.hxx>
#include <NCollection_IndexedMap.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopTools_ShapeMapHasher.hxx>

namespace OcctWorker
{
enum class Operation { Fillet, Chamfer, Boolean, Offset, Extrusion, Loft, Pipe, Thickness,
                       Projection, Draft, Defeaturing, UpTo, Refine, Repair, Primitive, Transform, Revolution,
                       Face, Surface, Import, Export, Script, TechDraw, Mesh };

// One policy for both Part and PartDesign, fixed when Part is loaded.
PartExport bool enabled(Operation operation);

PartExport Session* applicationSession();

// The Part::FollowUp scope of this thread: the steps for the next request, and where its answers go.
PartExport int followUpSteps();
PartExport void remember(const Result& reply);
// Take the joined refinement of this shape or request it. The source becomes the decoded copy.
PartExport std::optional<Refined> refine(Part::TopoShape& source);

// Work in the background does not block the user, and TechDraw expects long runs there.
constexpr int backgroundTimeoutMs = 600000;

// The progress bar delivers the Escape key during a long request.
inline bool askCancel()
{
    // Without a progress bar nothing blocks the user input, which could then start other commands.
    if (!Base::Sequencer().isRunning()) {
        return false;
    }
    Base::Sequencer().checkAbort();
    if (Base::Sequencer().wasCanceled()) {
        // The first call received the key. This one asks the user.
        Base::Sequencer().checkAbort();
    }
    return Base::Sequencer().wasCanceled();
}

inline Client applicationClient()
{
    const QDir home(QString::fromStdString(App::Application::getHomePath()));
    Client client {home.filePath(QStringLiteral("bin/FreeCADOcctWorker"))};
    client.session = applicationSession();
    client.steps = followUpSteps();
    if (client.steps & (Part::FollowUpStep::Refine | Part::FollowUpStep::RefineSolid)) {
        // Two requests would have 30 s each. The watchdog of the worker ends one after 60 s.
        client.timeoutMs = 55000;
    }
    const auto* app = QCoreApplication::instance();
    if (app && QThread::currentThread() != app->thread()) {
        // The progress bar belongs to another operation.
        client.timeoutMs = backgroundTimeoutMs;
    }
    else {
        client.cancelRequested = [] { return Base::Sequencer().wasCanceled(); };
        client.largeTimeoutMs = backgroundTimeoutMs;
        client.largeCancelRequested = askCancel;
    }
    return client;
}

class HistoryMapper final: public Part::TopoShape::Mapper
{
public:
    explicit HistoryMapper(const std::vector<OcctWorker::History>& history)
        : rows(history)
    {
        for (const auto& row : rows) {
            indices.Add(row.source);
        }
        OcctWorker::require(static_cast<std::size_t>(indices.Extent()) == rows.size());
    }

    const OcctWorker::Shapes& modified(const TopoDS_Shape& source) const override
    {
        return lookup(source).modified;
    }

    const OcctWorker::Shapes& generated(const TopoDS_Shape& source) const override
    {
        return lookup(source).generated;
    }

private:
    const OcctWorker::History& lookup(const TopoDS_Shape& source) const
    {
        const int index = indices.FindIndex(source);
        OcctWorker::require(index > 0);
        return rows[index - 1];
    }

    const std::vector<OcctWorker::History>& rows;
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> indices;
};

// MapperSewing and MapperFill define only one of the two functions. The other one repeats the last
// result, and the element names of saved documents depend on that.
class RebuildMapper final: public Part::TopoShape::Mapper
{
public:
    explicit RebuildMapper(const std::vector<OcctWorker::History>& history)
        : rows(history)
        , fill(std::ranges::any_of(history, [](const auto& row) { return !row.generated.empty(); }))
    {}

    const OcctWorker::Shapes& modified(const TopoDS_Shape& source) const override
    {
        if (!fill) {
            _res = rows.modified(source);
        }
        return _res;
    }

    const OcctWorker::Shapes& generated(const TopoDS_Shape& source) const override
    {
        if (fill) {
            _res = rows.generated(source);
        }
        return _res;
    }

private:
    HistoryMapper rows;
    bool fill;
};

// Do not repeat an operation that may have killed the child in FreeCAD.
[[noreturn]] inline void raise(const Error& error)
{
    if (error.code == Failure::Cancelled) {
        throw Part::OcctWorkerAborted("User aborted");
    }
    if (error.code == Failure::Model) {
        throw Base::CADKernelError(error.what());
    }
    throw Part::OcctWorkerError(error.what());
}

// Write the named shape to result only after a valid reply. Rebind source to the
// decoded copy that shares topology with it. The caller's name goes to the log.
inline void dressUp(
    Part::TopoShape& result,
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    const Sizes& sizes,
    const Chamfer* chamfer,
    const char* caller,
    const char* op
)
{
    if (edges.empty()) {
        throw Base::CADKernelError("There are no suitable edges for chamfer or fillet");
    }
    Shapes selection;
    selection.reserve(edges.size());
    for (const auto& edge : edges) {
        selection.push_back(edge.getShape());
    }

    try {
        const auto client = applicationClient();
        const auto reply = chamfer ? client.chamfer(source.getShape(), selection, sizes, *chamfer)
                                   : client.fillet(source.getShape(), selection, sizes);
        // The decoder validated the indexed source table. Preserve FreeCAD's
        // original names, tag and string hasher on the decoded copy.
        source.setShape(reply.source, /*resetElementMap=*/false);
        const HistoryMapper history(reply.history);
        Part::TopoShape candidate(result.Tag, result.Hasher);
        candidate.makeShapeWithElementMap(reply.shape, history, {source}, op);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        remember(reply);
        result = candidate;
    }
    catch (const Error& error) {
        raise(error);
    }
}

inline BooleanOp booleanOp(const char* code)
{
    if (std::strcmp(code, Part::OpCodes::Cut) == 0) {
        return BooleanOp::Cut;
    }
    if (std::strcmp(code, Part::OpCodes::Fuse) == 0) {
        return BooleanOp::Fuse;
    }
    if (std::strcmp(code, Part::OpCodes::Common) == 0) {
        return BooleanOp::Common;
    }
    if (std::strcmp(code, Part::OpCodes::Section) == 0) {
        return BooleanOp::Section;
    }
    throw Base::CADKernelError("Unknown boolean operation");
}

// The operands of a request can continue after the named inputs.
inline void rebind(std::vector<Part::TopoShape>& inputs, const Result& reply)
{
    TopoDS_Iterator it(reply.source);
    for (auto& input : inputs) {
        require(it.More() && input.shapeType() == it.Value().ShapeType());
        input.setShape(it.Value(), /*resetElementMap=*/false);
        it.Next();
    }
}

// Rebind each input to its decoded copy, then write the named shape to result.
template<class Mapper = HistoryMapper>
inline void publish(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    const Client& client,
    const Result& reply,
    const char* caller,
    const char* op,
    Part::ElementMapPolicy policy = Part::ElementMapPolicy::Propagate
)
{
    rebind(inputs, reply);
    const Mapper history(reply.history);
    Part::TopoShape candidate(result.Tag, result.Hasher);
    candidate.makeShapeWithElementMap(reply.shape, history, inputs, op, policy);
    Base::Console().log("OCCT worker: {} reply received\n", caller);
    client.checkCancellation();
    remember(reply);
    result = candidate;
}

inline Shapes plainShapes(const std::vector<Part::TopoShape>& inputs)
{
    Shapes shapes;
    shapes.reserve(inputs.size());
    for (const auto& input : inputs) {
        shapes.push_back(input.getShape());
    }
    return shapes;
}

// Return the reply for callers that need its history. The unnamed tools follow the inputs.
inline Result boolean(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    BooleanOp operation,
    double fuzzy,
    bool approximation,
    const char* caller,
    const char* op,
    Part::ElementMapPolicy policy = Part::ElementMapPolicy::Propagate,
    const Shapes& unnamed = {}
)
{
    try {
        const auto client = applicationClient();
        auto operands = plainShapes(inputs);
        operands.insert(operands.end(), unnamed.begin(), unnamed.end());
        auto reply = client.booleanOperation(operands, operation, fuzzy, approximation);
        publish(result, inputs, client, reply, caller, op, policy);
        return reply;
    }
    catch (const Error& error) {
        raise(error);
    }
}

// Leave result null if OCCT finds no offset. The callers have their own messages for that.
inline void wireOffset(
    Part::TopoShape& result,
    const Part::TopoShape& source,
    const std::vector<Part::TopoShape>& wires,
    const WireOffset& params,
    const char* caller,
    const char* op
)
{
    try {
        const auto client = applicationClient();
        const auto reply = client.wireOffset(source.getShape(), plainShapes(wires), params);
        std::vector<Part::TopoShape> inputs {source};
        publish(result, inputs, client, reply, caller, op);
    }
    catch (const Error& error) {
        if (error.code != Failure::Model) {
            raise(error);
        }
    }
}

// The same without element names.
inline TopoDS_Shape wireOffset(
    const Shapes& wires,
    const WireOffset& params,
    const char* caller,
    int timeoutMs = 0
)
{
    try {
        auto client = applicationClient();
        if (timeoutMs > 0) {
            client.timeoutMs = timeoutMs;
        }
        const auto reply = client.wireOffset({}, wires, params);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        return reply.shape;
    }
    catch (const Error& error) {
        if (error.code != Failure::Model) {
            raise(error);
        }
        return {};
    }
}

// Without profiles the loft goes through the sections.
inline void loft(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& sections,
    const Shapes& profiles,
    const Loft& params,
    const char* caller,
    const char* op = nullptr
)
{
    try {
        const auto client = applicationClient();
        const auto shapes = plainShapes(sections);
        const auto reply = profiles.empty() ? client.loft({}, shapes, params)
                                            : client.loft(shapes, profiles, params);
        publish(result, sections, client, reply, caller, op);
    }
    catch (const Error& error) {
        raise(error);
    }
}

// The same without element names.
inline Result pipeShell(
    const TopoDS_Shape& spine,
    const Shapes& profiles,
    const PipeShell& params,
    const char* caller
)
{
    try {
        const auto client = applicationClient();
        auto reply = client.pipeShell({}, spine, profiles, params);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        return reply;
    }
    catch (const Error& error) {
        raise(error);
    }
}

// Return the reply for callers that need the end sections.
inline Result pipeShell(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    const TopoDS_Shape& spine,
    const Shapes& profiles,
    const PipeShell& params,
    const char* caller,
    const char* op
)
{
    try {
        const auto client = applicationClient();
        auto reply = client.pipeShell(plainShapes(inputs), spine, profiles, params);
        publish(result, inputs, client, reply, caller, op);
        return reply;
    }
    catch (const Error& error) {
        raise(error);
    }
}

// With a tolerance the result is ready for a Boolean, as Occt::finishHelix() leaves it.
inline TopoDS_Shape pipe(
    const TopoDS_Shape& spine,
    const TopoDS_Shape& profile,
    const char* caller,
    std::optional<double> finish = {}
)
{
    try {
        const auto client = applicationClient();
        const auto reply = client.pipe(spine, profile, finish);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        return reply.shape;
    }
    catch (const Error& error) {
        raise(error);
    }
}

// The named inputs contain the elements of the pieces.
inline bool rebuild(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    const Shapes& pieces,
    Part::Rebuild kind,
    const std::vector<double>& values,
    const char* caller,
    const char* op,
    Part::ElementMapPolicy policy = Part::ElementMapPolicy::Propagate
)
{
    try {
        const auto client = applicationClient();
        const auto reply = client.rebuild(plainShapes(inputs), pieces, kind, values);
        publish<RebuildMapper>(result, inputs, client, reply, caller, op, policy);
        return true;
    }
    catch (const ModelError& error) {
        rethrow(error);
    }
    catch (const Error& error) {
        if (error.code == Failure::Limit) {
            Base::Console().warning("The model is too large for the OCCT worker: {}\n", caller);
            return false;
        }
        raise(error);
    }
}

// Replace the elements that target shares with original by those of its copy. Each reply has its own
// copy, but a later fuse or sewing gives other names if two shapes do not share their elements.
inline void share(Part::TopoShape& target, const TopoDS_Shape& original, const TopoDS_Shape& copy)
{
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> used, from, to;
    TopExp::MapShapes(target.getShape(), used);
    for (auto type : {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE}) {
        TopExp::MapShapes(original, type, from);
        TopExp::MapShapes(copy, type, to);
    }
    require(from.Extent() == to.Extent());

    // The copied edges have no curves on the other faces of target.
    BRep_Builder builder;
    for (TopExp_Explorer face(target.getShape(), TopAbs_FACE); face.More(); face.Next()) {
        if (from.Contains(face.Current())) {
            continue;
        }
        TopLoc_Location location;
        const auto& current = TopoDS::Face(face.Current());
        const auto surface = BRep_Tool::Surface(current, location);
        for (TopExp_Explorer it(current.Oriented(TopAbs_FORWARD), TopAbs_EDGE); it.More(); it.Next()) {
            const int index = from.FindIndex(it.Current());
            if (index == 0) {
                continue;
            }
            const auto edge = TopoDS::Edge(it.Current().Oriented(TopAbs_FORWARD));
            const auto other = TopoDS::Edge(to(index).Oriented(TopAbs_FORWARD));
            double first, last;
            bool stored = false;
            const auto curve
                = BRep_Tool::CurveOnSurface(edge, surface, location, first, last, &stored);
            if (curve.IsNull() || !stored) {
                continue;
            }
            const double tolerance = BRep_Tool::Tolerance(edge);
            if (BRep_Tool::IsClosed(edge, surface, location)) {
                const auto second = BRep_Tool::CurveOnSurface(
                    TopoDS::Edge(edge.Reversed()), surface, location, first, last);
                builder.UpdateEdge(other, curve, second, surface, location, tolerance);
            }
            else {
                builder.UpdateEdge(other, curve, surface, location, tolerance);
            }
            builder.Range(other, surface, location, first, last);
            // The seam of a full revolution.
            if (BRep_Tool::HasContinuity(edge, surface, surface, location, location)) {
                builder.Continuity(other, surface, surface, location, location,
                                   BRep_Tool::Continuity(edge, surface, surface, location, location));
            }
        }
    }

    BRepTools_ReShape shaper;
    for (int i = 1; i <= from.Extent(); ++i) {
        if (used.Contains(from(i))) {
            shaper.Replace(from(i).Oriented(TopAbs_FORWARD), to(i).Oriented(TopAbs_FORWARD));
        }
    }
    target.setShape(shaper.Apply(target.getShape()), /*resetElementMap=*/false);
}

// Run an operation on one named shape.
template<class Call>
void single(
    Part::TopoShape& result,
    Part::TopoShape& source,
    Call&& call,
    const char* caller,
    const char* op,
    Part::ElementMapPolicy policy = Part::ElementMapPolicy::Propagate
)
{
    try {
        const auto client = applicationClient();
        const auto reply = call(client);
        source.setShape(reply.source, /*resetElementMap=*/false);
        const HistoryMapper history(reply.history);
        Part::TopoShape candidate(result.Tag, result.Hasher);
        candidate.makeShapeWithElementMap(reply.shape, history, {source}, op, policy);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        if (!reply.message.empty()) {
            Base::Console().error("{}\n", reply.message);
        }
        remember(reply);
        result = candidate;
    }
    catch (const Error& error) {
        raise(error);
    }
}

inline void thickness(
    Part::TopoShape& result,
    Part::TopoShape& source,
    const Shapes& faces,
    const Offset& params,
    const char* caller,
    const char* op
)
{
    single(
        result,
        source,
        [&](const Client& client) { return client.thickness(source.getShape(), faces, params); },
        caller,
        op
    );
}

using Mapper = Part::TopoShape::Mapper;

// The prism has its own rules for the names of the extruded elements.
template<class Call, class MakeMapper>
void prismUntil(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    Call&& call,
    MakeMapper&& makeMapper,
    const char* op
)
{
    try {
        const auto client = applicationClient();
        const auto reply = call(client);
        rebind(inputs, reply);
        const HistoryMapper history(reply.history);
        const auto mapper = makeMapper(history, reply);
        Part::TopoShape candidate(result.Tag, result.Hasher);
        candidate.makeShapeWithElementMap(reply.shape, mapper, inputs, op);
        Base::Console().log("OCCT worker: extrusion up to reply received\n");
        client.checkCancellation();
        Base::Console().log("OCCT worker: extrusion up to completed\n");
        result = candidate;
    }
    catch (const Error& error) {
        raise(error);
    }
}

inline TopoDS_Shape revolutionUntil(const Part::RevolutionUntil& params)
{
    try {
        const auto client = applicationClient();
        auto shape = client.revolutionUntil(params);
        Base::Console().log("OCCT worker: revolution up to reply received\n");
        client.checkCancellation();
        return shape;
    }
    catch (const Error& error) {
        raise(error);
    }
}

// Return the images of each input.
inline std::vector<Shapes> generalFuse(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    double fuzzy,
    const char* caller,
    const char* op
)
{
    try {
        const auto client = applicationClient();
        const auto reply = client.generalFuse(plainShapes(inputs), fuzzy);
        publish(result, inputs, client, reply, caller, op);
        return reply.extra;
    }
    catch (const Error& error) {
        raise(error);
    }
}

}  // namespace OcctWorker
