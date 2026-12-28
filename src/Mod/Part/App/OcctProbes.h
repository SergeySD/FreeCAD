// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <Geom_Curve.hxx>
#include <Geom_Surface.hxx>
#include <ShapeFix_Root.hxx>
#include <TopLoc_Location.hxx>
#include "OcctCalls.h"

class GeomPlate_CurveConstraint;
class GeomPlate_PointConstraint;

/// Algorithms that change their input or give an object that the worker cannot send. The worker
/// runs them first as a test. If it survives, FreeCAD repeats them, so that the result stays
/// exactly the same.
namespace Part
{
/// Test the calls in the OCCT worker if its policy allows scripts, or repairs for the operations of
/// the features. A failure of the worker is an
/// OcctWorkerError. An error of the model is not, because the caller gets it from its own run.
PartExport void probe(
    const char* algorithm,
    const std::function<Occt::Calls()>& calls,
    bool script = true
);
/// Test an action of a ShapeFix tool with its present shape and modes. The settings are the ones that
/// OCCT cannot read back from the tool. A handle here could delete the tool of a Python object.
PartExport void probeFix(
    ShapeFix_Root* tool,
    const char* action,
    const std::vector<Occt::Arg>& args = {},
    const Occt::Calls& settings = {}
);
/// The same for a ShapeFix class without modes.
PartExport void probeFix(
    const char* kind,
    const char* action,
    const std::vector<Occt::Arg>& args = {},
    const Occt::Calls& inputs = {}
);

namespace Occt
{
/// The carrier of a surface or curve in a call.
TopoDS_Shape faceFrom(const Handle(Geom_Surface) & surface, const TopLoc_Location& location = {});
TopoDS_Shape edgeFrom(const Handle(Geom_Curve) & curve);
Calls describeTool(ShapeFix_Root& tool);
Call pointConstraint(const GeomPlate_PointConstraint& constraint);
Call curveConstraint(const GeomPlate_CurveConstraint& constraint);
/// A projector takes 14 arguments.
void addProjector(std::vector<Arg>& args, const HLRAlgo_Projector& projector);
HLRAlgo_Projector projectorFrom(const std::vector<Arg>& args, std::size_t first);

Reply replayFix(const Calls& calls);
Reply replayChamfer2d(const Calls& calls);
Reply replayFillet2d(const Calls& calls);
Reply replayFilletAlgo2d(const Calls& calls);
Reply replayAnaFillet2d(const Calls& calls);
Reply replayPlate(const Calls& calls);
Reply replayPolyLines(const Calls& calls);
Reply replayReshape(const Calls& calls);
}  // namespace Occt
}  // namespace Part
