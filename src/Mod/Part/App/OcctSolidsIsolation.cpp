// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctSolids.h"
#include "OcctIsolation.h"

#include <algorithm>
#include <cmath>
#include <Precision.hxx>
#include <Base/Console.h>
#include <Base/Sequencer.h>

#ifdef FC_USE_OCCT_WORKER
# include <TopExp_Explorer.hxx>
# include <Mod/Part/Worker/PartBridge.h>

namespace
{
// Return false if the model exceeds the limits of the worker protocol. No worker failed on it, so
// the caller can build it in this process.
template<class Call>
bool isolated(const char* caller, Call&& call, bool warn = true)
{
    try {
        const auto client = OcctWorker::applicationClient();
        call(client);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        Base::Console().log("OCCT worker: {} completed\n", caller);
        return true;
    }
    catch (const OcctWorker::ModelError& error) {
        // The callers handle the exceptions of OCCT, as from the same algorithm in this process.
        OcctWorker::rethrow(error);
    }
    catch (const OcctWorker::Error& error) {
        if (error.code == OcctWorker::Failure::Limit) {
            if (warn) {
                Base::Console().warning("The model is too large for the OCCT worker: {}\n", caller);
            }
            return false;
        }
        OcctWorker::raise(error);
    }
}

bool isolates(OcctWorker::Operation operation, const TopoDS_Shape& shape, TopAbs_ShapeEnum simple)
{
    return OcctWorker::enabled(operation) && !shape.IsNull() && shape.ShapeType() < simple;
}
}  // namespace
#endif

bool Part::changesGeometry(const gp_Trsf& trsf)
{
    // OCCT checks the ScaleFactor against gp::Resolution() which is DBL_MIN!!!
    return trsf.ScaleFactor() * trsf.HVectorialPart().Determinant() < 0.
        || std::abs(std::abs(trsf.ScaleFactor()) - 1) > Precision::Confusion();
}

TopoDS_Shape Part::makePrimitive(const PrimitiveSpec& params)
{
#ifdef FC_USE_OCCT_WORKER
    TopoDS_Shape result;
    if (OcctWorker::enabled(OcctWorker::Operation::Primitive)
        && isolated("primitive", [&](const auto& client) { result = client.primitive(params); })) {
        return result;
    }
#endif
    return Occt::primitive(params);
}

TopoDS_Shape Part::transformed(const TopoDS_Shape& shape, const gp_Trsf& trsf, bool copy)
{
    return transformed(shape, std::vector {trsf}, copy).front();
}

std::vector<TopoDS_Shape> Part::transformed(
    const TopoDS_Shape& shape,
    const std::vector<gp_Trsf>& trsfs,
    bool copy
)
{
    std::vector<TopoDS_Shape> results;
    results.reserve(trsfs.size());
    const auto rest = [&] { return trsfs.begin() + std::ptrdiff_t(results.size()); };
#ifdef FC_USE_OCCT_WORKER
    // Reading a face or a wire of an object can need a moved copy. That is as simple as a placement.
    const bool computes = std::ranges::any_of(trsfs, changesGeometry)
        || (copy && !shape.IsNull() && TopExp_Explorer(shape, TopAbs_SHELL).More());
    if (computes && isolates(OcctWorker::Operation::Transform, shape, TopAbs_EDGE)) {
        // A request that is too large can fit in parts.
        for (auto count = trsfs.size(); count > 0 && rest() != trsfs.end();) {
            count = std::min(count, trsfs.size() - results.size());
            const auto send = [&](const auto& client) {
                const auto part = client.transform(shape, {rest(), rest() + std::ptrdiff_t(count)}, copy);
                results.insert(results.end(), part.begin(), part.end());
            };
            if (!isolated("transform", send, count == 1)) {
                count /= 2;
            }
        }
    }
#endif
    while (rest() != trsfs.end() && (results.empty() || !Base::Sequencer().wasCanceled())) {
        results.push_back(Occt::transformed(shape, {*rest()}, copy).front());
    }
    return results;
}

TopoDS_Shape Part::transformed(
    const TopoDS_Shape& shape,
    const gp_GTrsf& trsf,
    bool copySource,
    bool copy
)
{
#ifdef FC_USE_OCCT_WORKER
    TopoDS_Shape result;
    if (isolates(OcctWorker::Operation::Transform, shape, TopAbs_EDGE)
        && isolated("transform", [&](const auto& client) {
               result = client.transform(shape, trsf, copySource, copy);
           })) {
        return result;
    }
#endif
    return Occt::transformed(shape, trsf, copySource, copy);
}

bool Part::isolatedSweep(
    [[maybe_unused]] TopoShape& result,
    [[maybe_unused]] const TopoShape& base,
    [[maybe_unused]] const SweepSpec& params,
    [[maybe_unused]] const char* op
)
{
#ifdef FC_USE_OCCT_WORKER
    using OcctWorker::Operation;
    const bool transform = params.kind == SweepSpec::Transform;
    const auto operation = transform             ? Operation::Transform
        : params.kind == SweepSpec::Prism ? Operation::Extrusion
                                      : Operation::Revolution;
    const auto simple = transform ? TopAbs_EDGE : TopAbs_VERTEX;
    const char* caller = transform      ? "named transform"
        : params.kind == SweepSpec::Prism ? "prism"
                                      : "revolution";
    return isolates(operation, base.getShape(), simple) && isolated(caller, [&](const auto& client) {
        const auto reply = client.sweep(base.getShape(), params);
        TopoShape source(base);
        source.setShape(reply.source, /*resetElementMap=*/false);
        const OcctWorker::HistoryMapper history(reply.history);
        TopoShape candidate(result.Tag, result.Hasher);
        candidate.makeShapeWithElementMap(reply.shape, history, {source}, op);
        if (!transform) {
            // A sweep contains its base. Later operations find it there only by its identity.
            OcctWorker::share(candidate, reply.source, base.getShape());
        }
        client.checkCancellation();
        result = candidate;
    });
#else
    return false;
#endif
}

void Part::updateNow(const std::function<void()>& recompute)
{
    try {
        recompute();
    }
    catch (const OcctWorkerError& error) {
        Base::Console().log("Update after a property change failed: {}\n", error.what());
    }
    catch (const Base::AbortException&) {
        Base::Console().log("Update after a property change was cancelled\n");
    }
}
