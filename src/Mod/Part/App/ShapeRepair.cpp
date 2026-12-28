// SPDX-License-Identifier: LGPL-2.1-or-later
#include "ShapeRepair.h"

#include <algorithm>
#include <cfloat>
#include <iterator>
#include <optional>
#include <utility>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS_Iterator.hxx>

#ifdef FC_USE_OCCT_WORKER
# include <Mod/Part/Worker/PartBridge.h>
#endif

using namespace Part;

struct Part::FollowUpState
{
    int steps = FollowUp::None;
    bool active = false;
#ifdef FC_USE_OCCT_WORKER
    TopoDS_Shape result;
    OcctWorker::Followed followed;
    // Solids and shells with the state of their infinite point.
    std::vector<std::pair<TopoDS_Shape, int>> states;
#endif
};

namespace
{
// A value, because a fault can skip the destructor of an inner scope. The outer scope then restores it.
thread_local FollowUpState current;

#ifdef FC_USE_OCCT_WORKER
void addStates(const std::vector<TopoDS_Shape>& bodies, const std::vector<int>& states)
{
    OcctWorker::require(bodies.size() == states.size());
    if (current.active) {
        for (std::size_t i = 0; i < bodies.size(); ++i) {
            current.states.emplace_back(bodies[i], states[i]);
        }
    }
}

int knownState(const TopoDS_Shape& solid)
{
    TopoDS_Shape shell;
    if (solid.NbChildren() == 1) {
        shell = TopoDS_Iterator(solid).Value();
    }
    for (const auto& [body, state] : current.states) {
        const auto& match = body.ShapeType() == TopAbs_SHELL ? shell : solid;
        if (match.IsNull() || !match.IsSame(body)) {
            continue;
        }
        if (match.Orientation() == body.Orientation()) {
            return state;
        }
        return state == TopAbs_IN ? TopAbs_OUT : state == TopAbs_OUT ? TopAbs_IN : state;
    }
    return -1;
}
#endif
}  // namespace

FollowUp::FollowUp(int steps)
    : outer(std::make_unique<FollowUpState>(current))
{
    current.active = true;
#ifdef FC_USE_OCCT_WORKER
    if (!OcctWorker::enabled(OcctWorker::Operation::Refine)) {
        steps &= ~(Refine | RefineSolid);
    }
    if (!OcctWorker::enabled(OcctWorker::Operation::Repair)) {
        steps &= ~(Orient | Check | LimitTolerance);
    }
    current.steps = steps;
#else
    (void)steps;
#endif
}

FollowUp::~FollowUp()
{
#ifdef FC_USE_OCCT_WORKER
    if (outer->active) {
        // The caller of this scope can still ask for the orientation of the result.
        outer->states = std::move(current.states);
    }
#endif
    current = std::move(*outer);
}

bool FollowUp::includes(int step) const
{
    return (current.steps & step) != 0;
}

#ifdef FC_USE_OCCT_WORKER
int OcctWorker::followUpSteps()
{
    return current.steps;
}

void OcctWorker::remember(const Result& reply)
{
    if (!current.active) {
        return;
    }
    current.result = reply.shape;
    current.followed = reply.followed;
    if (reply.followed.states) {
        addStates(Occt::bodies(reply.shape), *reply.followed.states);
    }
}

std::optional<OcctWorker::Refined> OcctWorker::refine(TopoShape& source)
{
    if (!enabled(Operation::Refine)) {
        return {};
    }
    Refined refined;
    if (current.followed.refined && current.followed.refined->source.IsEqual(source.getShape())) {
        refined = std::move(*current.followed.refined);
        current.followed.refined.reset();
        Base::Console().log("OCCT worker: joined refine completed\n");
    }
    else {
        try {
            const auto client = applicationClient();
            auto reply = client.refine(source.getShape());
            source.setShape(reply.source, /*resetElementMap=*/false);
            refined = std::move(*reply.followed.refined);
            Base::Console().log("OCCT worker: refine reply received\n");
            client.checkCancellation();
            Base::Console().log("OCCT worker: refine completed\n");
        }
        catch (const Error& error) {
            if (error.code != Failure::Limit) {
                raise(error);
            }
            Base::Console().warning("The model is too large for the OCCT worker: refine\n");
            return {};
        }
    }
    if (refined.shape.IsNull()) {
        throw Standard_Failure(refined.error.c_str());
    }
    if (!refined.states.empty()) {
        addStates(Occt::bodies(refined.shape), refined.states);
    }
    return refined;
}
#endif

RepairResult Part::repair(
    Repair kind,
    const std::vector<TopoDS_Shape>& shapes,
    const std::vector<double>& values
)
{
#ifdef FC_USE_OCCT_WORKER
    // Without a shape OCCT only reports its usual error.
    if (!shapes.empty() && std::ranges::none_of(shapes, &TopoDS_Shape::IsNull)
        && OcctWorker::enabled(kind == Repair::RemoveSplitter ? OcctWorker::Operation::Refine
                                                              : OcctWorker::Operation::Repair)) {
        try {
            // JSON has no infinity, but it is a usual maximum.
            std::vector<double> finite;
            std::ranges::transform(values, std::back_inserter(finite), [](double value) {
                return std::clamp(value, -DBL_MAX, DBL_MAX);
            });
            const auto client = OcctWorker::applicationClient();
            auto result = client.repair(kind, shapes, finite);
            Base::Console().log("OCCT worker: repair reply received\n");
            client.checkCancellation();
            Base::Console().log("OCCT worker: repair completed\n");
            return result;
        }
        catch (const OcctWorker::Error& error) {
            if (error.code == OcctWorker::Failure::Model) {
                throw Standard_Failure(error.what());
            }
            if (error.code != OcctWorker::Failure::Limit) {
                OcctWorker::raise(error);
            }
            // No worker failed on this model.
            Base::Console().warning("The model is too large for the OCCT worker: repair\n");
        }
    }
#endif
    return Occt::repair(kind, shapes, values);
}

TopoDS_Shape Part::sew(const std::vector<TopoDS_Shape>& shapes, const Sewing& params)
{
    return repair(Repair::Sew, shapes, Occt::sewingValues(params)).shape;
}

TopoDS_Shape Part::sewInvalidShell(const TopoDS_Shape& shell)
{
    const auto result = repair(Repair::SewShell, {shell});
    return result.states.empty() ? shell : result.shape;
}

std::vector<int> Part::infiniteStates(const std::vector<TopoDS_Shape>& solids)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Repair)) {
        std::vector<int> states;
        std::vector<TopoDS_Shape> missing;
        for (const auto& solid : solids) {
            states.push_back(knownState(solid));
            if (states.back() < 0) {
                missing.push_back(solid);
            }
        }
        if (!missing.empty()) {
            const auto found = repair(Repair::Classify, missing).states;
            addStates(missing, found);
            auto next = found.begin();
            for (auto& state : states) {
                if (state < 0) {
                    state = *next++;
                }
            }
        }
        return states;
    }
#endif
    return Occt::infiniteStates(solids);
}

bool Part::isInsideOut(const TopoDS_Shape& solid)
{
    return infiniteStates({solid}).front() == TopAbs_IN;
}

bool Part::isValidResult(const TopoDS_Shape& shape)
{
#ifdef FC_USE_OCCT_WORKER
    if (current.followed.valid && current.result.IsEqual(shape)) {
        return *current.followed.valid;
    }
#endif
    return BRepCheck_Analyzer(shape).IsValid();
}

void Part::sewNamed(
    TopoShape& result,
    const std::vector<TopoShape>& named,
    const std::vector<TopoDS_Shape>& pieces,
    const Sewing& params,
    const char* op
)
{
#ifdef FC_USE_OCCT_WORKER
    if (OcctWorker::enabled(OcctWorker::Operation::Repair)) {
        auto inputs = named;
        if (OcctWorker::rebuild(
                result, inputs, pieces, Rebuild::Sew, Occt::sewingValues(params), "sewing", op)) {
            Base::Console().log("OCCT worker: sewing completed\n");
            return;
        }
    }
#endif
    BRepBuilderAPI_Sewing
        sewer(params.tolerance, params.sew, params.analysis, params.cutting, params.nonManifold);
    for (const auto& piece : pieces) {
        sewer.Add(piece);
    }
    sewer.Perform();
    auto shape = sewer.SewedShape();
    if (params.solid) {
        shape = Occt::solidFromClosedShell(shape);
    }
    result.makeShapeWithElementMap(shape, MapperSewing(sewer), named, op);
}
