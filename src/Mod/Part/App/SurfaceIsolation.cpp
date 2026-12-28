// SPDX-License-Identifier: LGPL-2.1-or-later
#include "SurfaceAlgo.h"

#include <App/Application.h>
#include <Base/Console.h>
#include <Base/Exception.h>
#include <Base/Parameter.h>
#include <Base/Sequencer.h>
#include "PartFeature.h"
#include "ProgressIndicator.h"
#include "SurfaceMapper.h"

#ifdef FC_USE_OCCT_WORKER
# include <Mod/Part/Worker/PartBridge.h>
# include <ShapeFix_ShapeTolerance.hxx>
#endif

FC_LOG_LEVEL_INIT("WireJoiner", true, true)

using namespace Part;

namespace
{
class ConsoleObserver final: public Occt::JoinObserver
{
public:
    ConsoleObserver()
    {
        const auto group = App::GetApplication().GetParameterGroupByPath(
            "User parameter:BaseApp/Preferences/WireJoiner"
        );
        catchObject = group->GetASCII("ObjectName");
        trace = FC_LOG_INSTANCE.level() > FC_LOGLEVEL_TRACE;
        traceHistory = FC_LOG_INSTANCE.level() > FC_LOGLEVEL_TRACE + 1;
    }

    void start(const char* text, std::size_t steps) override
    {
        sequencers.push_back(std::make_unique<Base::SequencerLauncher>(text, steps));
    }
    void next() override
    {
        sequencers.back()->next(true);
    }
    void stop() override
    {
        sequencers.pop_back();
    }
    Message_ProgressRange range() override
    {
        indicator = std::make_unique<ProgressIndicator>();
        return indicator->Start();
    }
    void checkAbort() override
    {
        Base::SequencerBase::Instance().checkAbort();
    }
    void log(const std::string& text) override
    {
        if (FC_LOG_INSTANCE.isEnabled(FC_LOGLEVEL_LOG)) {
            FC_WARN(text);
        }
    }
    void message(const std::string& text) override
    {
        FC_MSG(text);
    }
    void show(const TopoDS_Shape& shape, const std::string& name) override
    {
        auto obj = Feature::create(shape, name.c_str());
        FC_MSG(obj->getNameInDocument() << " " << ShapeHasher()(shape));
        if (catchObject == obj->getNameInDocument()) {
            FC_MSG("found");
        }
    }

private:
    std::string catchObject;
    std::vector<std::unique_ptr<Base::SequencerLauncher>> sequencers;
    std::unique_ptr<ProgressIndicator> indicator;
};

void report(const std::string& warnings, const std::string& errors)
{
    if (!warnings.empty()) {
        Base::Console().warning("{}", warnings);
    }
    if (!errors.empty()) {
        Base::Console().error("{}", errors);
    }
}

#ifdef FC_USE_OCCT_WORKER
OcctWorker::Operation operationOf(SurfaceOp op)
{
    using OcctWorker::Operation;
    switch (op) {
        case SurfaceOp::SimpleFaces:
        case SurfaceOp::CheeseFaces:
        case SurfaceOp::CheeseShape:
        case SurfaceOp::BullseyeFaces:
        case SurfaceOp::RingFaces:
        case SurfaceOp::BuildFaces:
        case SurfaceOp::UnifiedFaces:
        case SurfaceOp::FixFaces:
        case SurfaceOp::FaceFromWires:
        case SurfaceOp::JoinWires:
            return Operation::Face;
        case SurfaceOp::Projection:
        case SurfaceOp::ProjectedLimits:
        case SurfaceOp::ProjectOnSurface:
            return Operation::Projection;
        default:
            return Operation::Surface;
    }
}

bool isolatedSurface(const SurfaceCall& call, const char* caller, SurfaceReply& reply)
{
    // JSON has no NaN or infinity. A local run reports them with the usual error.
    if (!OcctWorker::enabled(operationOf(call.op))
        || !std::ranges::all_of(call.reals, [](double value) { return std::isfinite(value); })) {
        return false;
    }
    try {
        const auto client = OcctWorker::applicationClient();
        reply = client.surface(call);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        Base::Console().log("OCCT worker: {} completed\n", caller);
        return true;
    }
    catch (const OcctWorker::ModelError& error) {
        report(error.warnings, error.errors);
        OcctWorker::rethrow(error);
    }
    catch (const OcctWorker::Error& error) {
        if (error.code == OcctWorker::Failure::Limit) {
            Base::Console().warning("The model is too large for the OCCT worker: {}\n", caller);
            return false;
        }
        OcctWorker::raise(error);
    }
}
#endif
}  // namespace

SurfaceReply Part::surface(
    const SurfaceCall& call,
    [[maybe_unused]] const char* caller,
    int firstIteration
)
{
    SurfaceReply reply;
    if (call.op == SurfaceOp::RingFaces) {
        firstIteration = static_cast<int>(
            App::GetApplication()
                .GetParameterGroupByPath("User parameter:BaseApp/Preferences/WireJoiner")
                ->GetInt("Iteration", 0)
        );
    }
#ifdef FC_USE_OCCT_WORKER
    // The shapes for developers need the document.
    const bool trace = firstIteration != 0
        || ((call.op == SurfaceOp::JoinWires || call.op == SurfaceOp::RingFaces)
            && FC_LOG_INSTANCE.level() > FC_LOGLEVEL_TRACE);
    if (trace || !isolatedSurface(call, caller, reply))
#endif
    {
        ConsoleObserver observer;
        observer.firstIteration = firstIteration;
        try {
            reply = Occt::surface(call, observer);
        }
        catch (...) {
            report(observer.warnings, observer.errors);
            throw;
        }
    }
    report(reply.warnings, reply.errors);
    return reply;
}

#ifdef FC_USE_OCCT_WORKER
namespace
{
// Some OCCT algorithms change the tolerance of their operands in place. Do the same here.
void copyTolerances(const TopoDS_Shape& from, const TopoDS_Shape& to)
{
    const auto tolerance = [](const TopoDS_Shape& shape) {
        switch (shape.ShapeType()) {
            case TopAbs_VERTEX:
                return BRep_Tool::Tolerance(TopoDS::Vertex(shape));
            case TopAbs_EDGE:
                return BRep_Tool::Tolerance(TopoDS::Edge(shape));
            default:
                return BRep_Tool::Tolerance(TopoDS::Face(shape));
        }
    };
    for (const auto type : {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE}) {
        TopTools_IndexedMapOfShape sources, targets;
        TopExp::MapShapes(from, type, sources);
        TopExp::MapShapes(to, type, targets);
        for (int i = 1; i <= std::min(sources.Extent(), targets.Extent()); ++i) {
            if (tolerance(sources(i)) != tolerance(targets(i))) {
                ShapeFix_ShapeTolerance().SetTolerance(targets(i), tolerance(sources(i)), type);
            }
        }
    }
}
}  // namespace
#endif

void Part::restoreElements(
    [[maybe_unused]] TopoShape& result,
    [[maybe_unused]] const SurfaceCall& call,
    [[maybe_unused]] const SurfaceReply& reply
)
{
#ifdef FC_USE_OCCT_WORKER
    BRep_Builder builder;
    TopoDS_Compound originals, copies;
    builder.MakeCompound(originals);
    builder.MakeCompound(copies);
    for (std::size_t i = 0; i < call.shapes.size(); ++i) {
        if (!call.shapes[i].IsNull() && !call.shapes[i].IsSame(reply.shapes[i])) {
            builder.Add(originals, call.shapes[i]);
            builder.Add(copies, reply.shapes[i]);
        }
    }
    if (!result.isNull() && copies.NbChildren() > 0) {
        copyTolerances(copies, originals);
        OcctWorker::share(result, copies, originals);
    }
#endif
}
