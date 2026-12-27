// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctAlgo.h"
#include "OcctIsolation.h"

#include <algorithm>
#include <Standard_ConstructionError.hxx>

#ifdef FC_USE_OCCT_WORKER
# include <Mod/Part/Worker/PartBridge.h>

namespace
{
// Return false if the model exceeds the limits of the worker protocol. No worker failed on it, so
// the caller can build it in this process.
template<class Call>
bool isolated(const char* caller, Call&& call)
{
    try {
        const auto client = OcctWorker::applicationClient();
        call(client);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        Base::Console().log("OCCT worker: {} completed\n", caller);
        return true;
    }
    catch (const OcctWorker::Error& error) {
        if (error.code == OcctWorker::Failure::Limit) {
            Base::Console().warning("The model is too large for the OCCT worker: {}\n", caller);
            return false;
        }
        // The callers handle OCCT failures, as from the same algorithm in this process.
        if (error.code == OcctWorker::Failure::Cancelled) {
            throw Standard_ConstructionError("User aborted");
        }
        throw Standard_Failure(error.what());
    }
}
}  // namespace
#endif

bool Part::isolatedBoolean(
    [[maybe_unused]] const TopTools_ListOfShape& arguments,
    [[maybe_unused]] const TopTools_ListOfShape& tools,
    [[maybe_unused]] BOPAlgo_Operation operation,
    [[maybe_unused]] double fuzzy,
    [[maybe_unused]] bool approximation,
    [[maybe_unused]] TopoDS_Shape& result
)
{
#ifdef FC_USE_OCCT_WORKER
    using OcctWorker::BooleanOp;
    if (!OcctWorker::enabled(OcctWorker::Operation::Boolean) || arguments.Size() != 1
        || tools.IsEmpty()) {
        return false;
    }
    OcctWorker::Shapes operands {arguments.First()};
    operands.insert(operands.end(), tools.begin(), tools.end());
    if (std::ranges::any_of(operands, [](const auto& shape) { return shape.IsNull(); })) {
        return false;
    }
    BooleanOp op;
    switch (operation) {
        case BOPAlgo_CUT:
            op = BooleanOp::Cut;
            break;
        case BOPAlgo_FUSE:
            op = BooleanOp::Fuse;
            break;
        case BOPAlgo_COMMON:
            op = BooleanOp::Common;
            break;
        case BOPAlgo_SECTION:
            op = BooleanOp::Section;
            break;
        default:
            return false;
    }
    return isolated("plain boolean", [&](const auto& client) {
        try {
            result = client.booleanOperation(operands, op, fuzzy, approximation).shape;
        }
        catch (const OcctWorker::Error& error) {
            if (error.code != OcctWorker::Failure::Model) {
                throw;
            }
            result.Nullify();
        }
    });
#else
    return false;
#endif
}

Part::HiddenLines Part::hiddenLines(
    const TopoDS_Shape& shape,
    const HLRAlgo_Projector& projector,
    const HiddenLineOptions& options
)
{
#ifdef FC_USE_OCCT_WORKER
    HiddenLines lines;
    if (OcctWorker::enabled(OcctWorker::Operation::Projection)
        && isolated("projection", [&](auto client) {
               // Projections of large models are slow. TechDraw runs them in the background.
               client.timeoutMs = OcctWorker::backgroundTimeoutMs;
               lines = client.hiddenLines(shape, projector, options);
           })) {
        return lines;
    }
#endif
    return Occt::hiddenLines(shape, projector, options);
}

TopoDS_Shape Part::splitFlat(
    const std::vector<TopoDS_Shape>& shapes,
    double fuzzy,
    bool keepInputs,
    std::string& warnings
)
{
#ifdef FC_USE_OCCT_WORKER
    TopoDS_Shape result;
    if (OcctWorker::enabled(OcctWorker::Operation::Boolean)
        && isolated("flat split", [&](const auto& client) {
               result = client.splitFlat(shapes, fuzzy, keepInputs, warnings);
           })) {
        return result;
    }
#endif
    return Occt::splitFlat(shapes, fuzzy, keepInputs, warnings);
}
