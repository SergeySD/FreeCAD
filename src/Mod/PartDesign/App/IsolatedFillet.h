// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <Mod/Part/App/TopoShape.h>

namespace PartDesign
{
bool isolatedFilletEnabled();
bool isolatedChamferEnabled();

Part::TopoShape isolatedChamfer(
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    Part::ChamferType type,
    double size,
    double second,
    bool flip
);

// Rebind the local source to the copy sharing topology with the returned result.
Part::TopoShape isolatedFillet(
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    double radius
);
}  // namespace PartDesign
