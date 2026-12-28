// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <Geom_Curve.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>
#include <gp_Pln.hxx>

/// Curve checks without FreeCAD types. The worker compiles them too.
namespace Part::Occt
{
bool isLinear(const Handle(Geom_Curve) & curve);

/// The trimmed curve of an edge with its location, or null for an unknown curve type.
Handle(Geom_Curve) edgeCurve(const TopoDS_Edge& edge);

/// Compare the definition of two curves. Only a line or a B-spline accepts another curve type.
bool sameCurve(const Handle(Geom_Curve) & first, const Handle(Geom_Curve) & second, double tol, double atol);

/// Find the plane of the edges in a shape.
bool findEdgePlane(const TopoDS_Shape& shape, double tol, gp_Pln& plane);
}  // namespace Part::Occt
