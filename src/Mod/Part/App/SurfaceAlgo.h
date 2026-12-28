// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <memory>
#include <string>
#include <vector>
#include <Bnd_Box.hxx>
#include <Geom_Surface.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS_Wire.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <gp_Pln.hxx>
#include <Mod/Part/PartGlobal.h>
#include "WireJoinerCore.h"

/// Algorithms for faces, wires and surfaces. They have no FreeCAD types, so the worker compiles them too.
namespace Part
{
enum class SurfaceOp
{
    // Face makers. Shapes: the named sources, then the wires and faces of each group.
    // Integers: the size of each group. Reals: the plane of the first group, or nothing.
    SimpleFaces,
    CheeseFaces,
    CheeseShape,
    BullseyeFaces,
    /// Results after the groups: the source edges, their final edges and the wire for each step.
    RingFaces,
    BuildFaces,
    UnifiedFaces,
    /// Repair the invalid result of a face maker. Shapes: the result.
    FixFaces,
    /// Shapes: a support face or null, the wires. Integers: 0 to add to the
    /// support, 1 for a face with the first wire on its surface, 2 for its whole surface with wires.
    FaceFromWires,
    /// Shapes: the edges. Integers: split, merge, outline, tight bound. Reals: both tolerances.
    /// Step: the wires. Results: the open wires or null, the edges with their final vertices.
    JoinWires,
    /// Shapes: the named sources, the initial face or null, then a constraint and its support or null
    /// for each constraint. Integers: number of sources, degree, points, iterations, anisotropy,
    /// maximum degree, maximum segments, then order and bound for each constraint.
    /// Reals: 2D, 3D, G1 and G2 tolerance.
    FilledFace,
    /// The same with a check of the edge order and the messages of the Surface workbench.
    Filling,
    /// Shapes: two edges or two wires.
    RuledSurface,
    /// Shapes: two to four edges, or one closed edge. Integers: style, keep Bezier curves.
    /// Results: the face, the four parts of a single edge.
    BSplineFace,
    /// Shapes: the spine, the profile, the named sources. Integers: join, global axes, solid, on spine.
    /// Reals: tolerance.
    Evolved,
    /// Shapes: the wire, the target. Integers: 1 for a perspective. Reals: direction or eye.
    Projection,
    /// Test if a profile needs an up to face without limits. Shapes: the face, the profile, the outer
    /// wires of the profile, the wires of the face. Integers: number of outer wires. Reals: direction.
    /// Results: one list, with the face if its limits must go.
    ProjectedLimits,
    /// Shapes: the support face, then the shapes. Integers: 1 to make faces.
    /// Reals: direction, height of the solids. Results: three lists for each shape, that is the
    /// projected wires or edges, the face and the solid.
    ProjectOnSurface,
    /// Shapes: two to four edges. Integers: style, use Bezier curves, a reversed flag for each edge.
    GeomFill,
    /// Shapes: the edges. Results: the face or null.
    Sections,
    /// Shapes: the face. Integers: samples in U and V. Reals: extensions -U, +U, -V, +V, tolerance.
    ExtendedFace,
    Count
};

struct SurfaceCall
{
    SurfaceOp op;
    std::vector<TopoDS_Shape> shapes;
    std::vector<int> integers;
    std::vector<double> reals;
};

/// A shape and the history of the vertices, edges and faces that it comes from.
struct SurfaceStep
{
    struct Row
    {
        TopoDS_Shape source;
        std::vector<TopoDS_Shape> modified;
        std::vector<TopoDS_Shape> generated;
        bool deleted = false;
    };
    TopoDS_Shape shape;
    std::vector<Row> rows;
};

struct SurfaceReply
{
    /// The shapes of the call. After a run in the worker they are copies, which share their elements
    /// with the results.
    std::vector<TopoDS_Shape> shapes;
    std::vector<std::vector<TopoDS_Shape>> results;
    std::vector<SurfaceStep> steps;
    std::string warnings;
    std::string errors;
};

/// Run a call in the OCCT worker, or in this process if the policy or the size excludes the worker.
/// A failure of the model is the same Standard_Failure in both. The wire joiner can show its shapes in
/// the document, from the given iteration. This needs a local run.
PartExport SurfaceReply surface(const SurfaceCall& call, const char* caller, int firstIteration = 0);

namespace Occt
{
SurfaceReply surface(const SurfaceCall& call, JoinObserver& observer);

/// BRepBuilderAPI_MakeFace for planes that accepts each orientation of the wires.
class PartExport FaceDriller
{
public:
    struct Hole
    {
        TopoDS_Wire wire;
        Bnd_Box bound;
    };

    struct JoinedHole
    {
        TopoDS_Wire wire;
        std::vector<TopoDS_Edge> edges;
        JoinedWires result;
    };

    FaceDriller(const gp_Pln& plane, TopoDS_Wire outerWire);

    enum class HitTest
    {
        /// Not hitting
        HitNone = 0,
        /// Hit inside face
        Hit = 1,
        /// Hit inside the outer wire bound
        HitOuter = 2,
    };

    HitTest hitTest(const TopoDS_Shape& shape) const;

    void addHole(TopoDS_Wire wire);
    /// Join the hole with the holes that it touches. If this changes its wire, append the joined wires.
    void addHole(const Hole& hole, JoinObserver& observer, std::vector<JoinedHole>& joined);

    const TopoDS_Face& Face() const
    {
        return myFace;
    }

    /// Return 1 for a counterclockwise wire (suits as outer wire), -1 for a clockwise one (as hole).
    static int getWireDirection(const gp_Pln& plane, const TopoDS_Wire& wire);

private:
    void copyFaceBound(TopoDS_Face& target, const TopoDS_Face& source) const;

    gp_Pln myPlane;
    Handle(Geom_Surface) mySurface;
    TopoDS_Face myFace;
    TopoDS_Face myFaceBound;
    std::vector<Hole> myHoles;
};
}  // namespace Occt
}  // namespace Part
