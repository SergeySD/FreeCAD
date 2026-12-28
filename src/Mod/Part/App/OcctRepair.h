// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <memory>
#include <vector>
#include <BRepBuilderAPI_MakeShape.hxx>
#include <TopoDS_Shape.hxx>
#include <Mod/Part/PartGlobal.h>
#include "modelRefine.h"

/// Repair and assembly algorithms of OCCT. The worker compiles them too, so that both sides do the same.
namespace Part
{
struct Sewing
{
    double tolerance = 1.0e-6;
    bool sew = true;
    bool analysis = true;
    bool cutting = true;
    bool nonManifold = false;
    /// Pass one shape as a whole. It then keeps its structure.
    bool load = false;
    /// Turn a closed shell into a solid.
    bool solid = false;
};

/// The numbers in a comment are the values of the operation.
enum class Repair
{
    Classify,             // The state of the infinite point for each solid
    RemoveSplitter,
    Sew,                  // sewingValues()
    SewSolid,             // The same, but the result must be one solid
    SewShell,             // Sew an invalid shell. No states: the shell is valid
    Fix,                  // Precision, minimum and maximum tolerance
    RemoveInternalWires,  // Minimum area
    RemoveSmallEdges,     // Tolerance
    ToNurbs,
    FindFixable,  // A state per shape: 1 if TopoShape::fix() changes it to a valid shape
};

struct RepairResult
{
    TopoDS_Shape shape;
    std::vector<int> states;
};

/// What a caller does with a named result. One worker request then does all of it.
struct FollowUpStep
{
    enum
    {
        None = 0,
        Refine = 1,           // Refine the result
        RefineSolid = 2,      // Refine its first solid, turned outward
        Orient = 4,           // Find the orientation of its solids
        Check = 8,            // Check its validity
        LimitTolerance = 16,  // Occt::limitInvalid()
        All = 31
    };
};

enum class Rebuild
{
    Sew,             // sewingValues()
    ShellFromWires,
};

namespace Occt
{
PartExport std::vector<double> sewingValues(const Sewing& params);

/// A failure is a Standard_Failure.
RepairResult repair(
    Repair kind,
    const std::vector<TopoDS_Shape>& shapes,
    const std::vector<double>& values
);

/// The same for callers that need the history.
std::unique_ptr<BRepBuilderAPI_MakeShape> rebuild(
    Rebuild kind,
    const std::vector<TopoDS_Shape>& shapes,
    const std::vector<double>& values
);

class RefineMaker: public BRepBuilderAPI_RefineModel
{
public:
    using BRepBuilderAPI_RefineModel::BRepBuilderAPI_RefineModel;

    /// Some keys are intermediate shapes. They are not in the source.
    const TopTools_DataMapOfShapeListOfShape& images() const
    {
        return myModified;
    }
};

/// The solids of a shape, or its shells if it has no solid.
std::vector<TopoDS_Shape> bodies(const TopoDS_Shape& shape);
/// A TopAbs_State per solid. A shell counts as the solid that it bounds.
std::vector<int> infiniteStates(const std::vector<TopoDS_Shape>& solids);
TopoDS_Shape solidFromClosedShell(const TopoDS_Shape& shape);
/// Reduce the tolerances of a dress-up that OCCT does not accept.
PartExport void limitInvalid(const TopoDS_Shape& source, const TopoDS_Shape& result);
/// Close the gaps of a helical sweep, so that a Boolean accepts it.
PartExport TopoDS_Shape finishHelix(const TopoDS_Shape& sweep, double tolerance);
}  // namespace Occt
}  // namespace Part
