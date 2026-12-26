// SPDX-License-Identifier: LGPL-2.1-or-later
#include "IsolatedFillet.h"

#include <BRep_Tool.hxx>
#include <TopoDS.hxx>
#include <Base/Console.h>
#include <Base/Exception.h>
#include <Base/Tools.h>
#include <Mod/Part/App/TopoShapeOpCode.h>
#include <Mod/Part/Worker/PartBridge.h>

namespace PartDesign
{
namespace
{
Part::TopoShape isolatedDressUp(
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    double size,
    const OcctWorker::Chamfer* chamfer
)
{
    const auto client = OcctWorker::applicationClient();
    OcctWorker::Shapes selection;
    selection.reserve(edges.size());
    for (const auto& edge : edges) {
        selection.push_back(edge.getShape());
    }

    try {
        const auto reply = chamfer ? client.chamfer(source.getShape(), selection, *chamfer)
                                   : client.fillet(source.getShape(), selection, size);
        // The decoder validated the indexed source table. Preserve FreeCAD's
        // original names, tag and string hasher on the decoded copy.
        source.setShape(reply.source, /*resetElementMap=*/false);
        const OcctWorker::HistoryMapper history(reply.history);
        Part::TopoShape result;
        const auto op = chamfer ? Part::OpCodes::Chamfer : Part::OpCodes::Fillet;
        result.makeShapeWithElementMap(reply.shape, history, {source}, op);
        Base::Console().log("OCCT worker: {} reply received\n", chamfer ? "chamfer" : "fillet");
        return result;
    }
    catch (const OcctWorker::Error& error) {
        if (error.code == OcctWorker::Failure::Cancelled) {
            throw Base::AbortException("User aborted");
        }
        // Do not repeat an operation that may have killed the child in FreeCAD.
        throw Base::RuntimeError(error.what());
    }
}
}  // namespace

bool isolatedFilletEnabled()
{
    return OcctWorker::enabled(OcctWorker::Operation::Fillet);
}

bool isolatedChamferEnabled()
{
    return OcctWorker::enabled(OcctWorker::Operation::Chamfer);
}

Part::TopoShape isolatedFillet(
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    double radius
)
{
    return isolatedDressUp(source, edges, radius, nullptr);
}

Part::TopoShape isolatedChamfer(
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    Part::ChamferType type,
    double size,
    double second,
    bool flip
)
{
    const bool byAngle = type == Part::ChamferType::distanceAngle;
    if (type == Part::ChamferType::equalDistance) {
        second = size;
    }
    OcctWorker::Chamfer params {{}, size, byAngle ? Base::toRadians(second) : second, byAngle};
    for (const auto& edge : edges) {
        // Match TopoShape::makeElementChamfer before crossing the process boundary.
        if (BRep_Tool::Degenerated(TopoDS::Edge(edge.getShape()))) {
            throw Base::CADKernelError("chamfer edge is degenerated");
        }
        if (flip) {
            const auto faces = source.findAncestorsShapes(edge.getShape(), TopAbs_FACE);
            if (faces.empty()) {
                throw Base::CADKernelError("chamfer edge has no adjacent face");
            }
            params.faces.push_back(faces.back());
        }
        else {
            params.faces.push_back(source.findAncestorShape(edge.getShape(), TopAbs_FACE));
        }
        if (params.faces.back().IsNull()) {
            throw Base::CADKernelError("chamfer edge has no adjacent face");
        }
    }
    return isolatedDressUp(source, edges, size, &params);
}
}  // namespace PartDesign
