// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <memory>
#include <vector>
#include <BRepBuilderAPI_MakeShape.hxx>
#include <gp_Ax1.hxx>
#include <gp_GTrsf.hxx>
#include <gp_Trsf.hxx>
#include <gp_Vec.hxx>
#include <TopoDS_Shape.hxx>
#include <Mod/Part/PartGlobal.h>

/// Basic solids and transforms without element names.
namespace Part
{
class TopoShape;

/// The values of each kind, in their order. "axis" is an optional point and direction (6 values).
struct PrimitiveSpec
{
    enum Kind
    {
        Box,              ///< length, width, height, axis
        Wedge,            ///< xmin, ymin, zmin, z2min, x2min, xmax, ymax, zmax, z2max, x2max, axis
        Cylinder,         ///< radius, height, angle, axis
        ObliqueCylinder,  ///< radius, height, angle, direction of the prism
        Cone,             ///< radius 1, radius 2, height, angle, axis
        Sphere,           ///< radius, angle 1, angle 2, angle 3, axis
        Ellipsoid,        ///< radius 1, radius 2, radius 3 or 0, angle 1, angle 2, angle 3
        Torus,            ///< radius 1, radius 2, angle 1, angle 2, angle 3, axis
        RevolvedTorus,    ///< radius 1, radius 2, angle 1, angle 2, angle 3, close with the center
        Prism,            ///< direction, points of the closed polygon
        Helix,            ///< pitch, height, radius, angle in degrees, left-handed, new style
        LongHelix,        ///< pitch, height, radius, angle in degrees, left-handed
        SpiralHelix,      ///< bottom radius, top radius, height, turns, break period, left-handed
        Thread,           ///< pitch, depth, height, radius
        Tube,             ///< radius, tolerance, continuity, maximum degree, maximum segments
        Revolution,       ///< first and last parameter, angle, RevolutionPart, axis
    };
    enum RevolutionPart
    {
        Solid,
        Shell,
        Face,
        Any
    };
    Kind kind;
    /// Angles are in radians if the kind does not say otherwise.
    std::vector<double> values;
    /// The path of a tube, or an edge with the curve of a revolution.
    TopoDS_Shape shape = {};
};

/// An operation on a shape that keeps the element names.
struct SweepSpec
{
    enum Kind
    {
        Prism,       ///< vector
        Revolution,  ///< axis, angle
        Transform,   ///< transform, copy
    };
    Kind kind;
    gp_Vec vector = {};
    gp_Ax1 axis = {};
    double angle = 0.0;
    gp_Trsf transform = {};
    bool copy = false;
};

/// True if a transform changes the geometry and not only the location.
PartExport bool changesGeometry(const gp_Trsf& trsf);

// These run in the OCCT worker if its policy allows it. A modelling failure is a Standard_Failure, as
// from OCCT in this process. A failure of the worker is an OcctWorkerError.
PartExport TopoDS_Shape makePrimitive(const PrimitiveSpec& params);
PartExport TopoDS_Shape transformed(const TopoDS_Shape& shape, const gp_Trsf& trsf, bool copy);
/// Transform one shape several times, with one request if its size allows it. The result is shorter if
/// the user cancels between two instances in this process.
PartExport std::vector<TopoDS_Shape> transformed(
    const TopoDS_Shape& shape,
    const std::vector<gp_Trsf>& trsfs,
    bool copy
);
PartExport TopoDS_Shape transformed(
    const TopoDS_Shape& shape,
    const gp_GTrsf& trsf,
    bool copySource,
    bool copy
);

/// Write the named shape to result. Return false if the caller must build it in this process.
bool isolatedSweep(TopoShape& result, const TopoShape& base, const SweepSpec& params, const char* op);

/// The algorithms themselves. The worker compiles them too, so that both sides do the same.
namespace Occt
{
TopoDS_Shape primitive(const PrimitiveSpec& params);
std::vector<TopoDS_Shape> transformed(
    const TopoDS_Shape& shape,
    const std::vector<gp_Trsf>& trsfs,
    bool copy
);
TopoDS_Shape transformed(
    const TopoDS_Shape& shape,
    const gp_GTrsf& trsf,
    bool copySource,
    bool copy
);
std::unique_ptr<BRepBuilderAPI_MakeShape> sweep(const TopoDS_Shape& base, const SweepSpec& params);
}  // namespace Occt
}  // namespace Part
