// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <array>
#include <string>
#include <vector>
#include <HLRAlgo_Projector.hxx>
#include <TopoDS_Shape.hxx>
#include <Mod/Part/PartGlobal.h>

/// OCCT algorithms without element names, as used by TechDraw, Sketcher, CAM and Import.
namespace Part
{
struct HiddenLineOptions
{
    int isoCount = 0;
    /// Use the approximation on a mesh. It has no iso lines.
    bool polygon = false;
    /// Add 3D curves to the projected edges.
    bool curves = true;
};

/// The projected edges by kind. A kind without edges is a null shape.
struct HiddenLines
{
    enum Kind { Sharp, Smooth, Seam, Outline, Iso };
    std::array<TopoDS_Shape, 5> visible;
    std::array<TopoDS_Shape, 5> hidden;
};

struct RevolutionUntil
{
    TopoDS_Shape base;
    std::vector<TopoDS_Shape> faces;
    TopoDS_Shape support;
    TopoDS_Shape upTo;
    std::array<double, 3> location;
    std::array<double, 3> direction;
    int mode;
    bool modify;
};

// These run in the OCCT worker if its policy allows it. A failure is a Standard_Failure.
PartExport HiddenLines hiddenLines(
    const TopoDS_Shape& shape,
    const HLRAlgo_Projector& projector,
    const HiddenLineOptions& options = {}
);
/// Split edges and faces in one plane at their intersections. Without keepInputs OCCT can change them.
PartExport TopoDS_Shape splitFlat(
    const std::vector<TopoDS_Shape>& shapes,
    double fuzzy,
    bool keepInputs,
    std::string& warnings
);

/// The algorithms themselves. The worker compiles them too, so that both sides do the same.
namespace Occt
{
HiddenLines hiddenLines(
    const TopoDS_Shape& shape,
    const HLRAlgo_Projector& projector,
    const HiddenLineOptions& options
);
TopoDS_Shape splitFlat(
    const std::vector<TopoDS_Shape>& shapes,
    double fuzzy,
    bool keepInputs,
    std::string& warnings
);
TopoDS_Shape revolutionUntil(const RevolutionUntil& params);
}  // namespace Occt
}  // namespace Part
