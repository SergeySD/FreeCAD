// SPDX-License-Identifier: LGPL-2.1-or-later
#include "IsolatedFillet.h"

#include <BRep_Tool.hxx>
#include <TopoDS.hxx>
#include <Base/Exception.h>
#include <Base/Tools.h>
#include <Mod/Part/App/TopoShapeOpCode.h>
#include <Mod/Part/Worker/PartBridge.h>

namespace PartDesign
{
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
    const OcctWorker::Sizes sizes(edges.size(), {radius, radius});
    Part::TopoShape result;
    OcctWorker::dressUp(result, source, edges, sizes, nullptr, "fillet", Part::OpCodes::Fillet);
    return result;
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
    const OcctWorker::Sizes sizes(edges.size(), {size, byAngle ? Base::toRadians(second) : second});
    OcctWorker::Chamfer params {{}, byAngle};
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
    Part::TopoShape result;
    OcctWorker::dressUp(result, source, edges, sizes, &params, "chamfer", Part::OpCodes::Chamfer);
    return result;
}
}  // namespace PartDesign
