// SPDX-License-Identifier: LGPL-2.1-or-later
#include "CurveAlgo.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <BRepAdaptor_Curve.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepLib_FindSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_Circle.hxx>
#include <Geom_Conic.hxx>
#include <Geom_Ellipse.hxx>
#include <Geom_Hyperbola.hxx>
#include <Geom_Line.hxx>
#include <Geom_OffsetCurve.hxx>
#include <Geom_Parabola.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <GeomAdaptor_Curve.hxx>
#include <GeomAdaptor_Surface.hxx>
#include <gp_Lin.hxx>

namespace Part::Occt
{
namespace
{
// Copied from OCC BRepBndLib_1.cxx
bool isLinear(const Adaptor3d_Curve& curve)
{
    const GeomAbs_CurveType type = curve.GetType();
    if (type == GeomAbs_OffsetCurve) {
        return isLinear(GeomAdaptor_Curve(curve.OffsetCurve()->BasisCurve()));
    }
    if (type == GeomAbs_BSplineCurve || type == GeomAbs_BezierCurve) {
        // Curves with C0-continuity and degree==1 can have bends.
        return curve.Degree() == 1 && curve.Continuity() != GeomAbs_C0;
    }
    return type == GeomAbs_Line;
}

Handle(Geom_Curve) trimmed(const Handle(Geom_Curve) & curve, double first, double last)
{
    if (const auto bezier = Handle(Geom_BezierCurve)::DownCast(curve); !bezier.IsNull()) {
        const auto segment = Handle(Geom_BezierCurve)::DownCast(bezier->Copy());
        segment->Segment(first, last);
        return segment;
    }
    if (const auto spline = Handle(Geom_BSplineCurve)::DownCast(curve); !spline.IsNull()) {
        const auto segment = Handle(Geom_BSplineCurve)::DownCast(spline->Copy());
        segment->Segment(first, last);
        return segment;
    }
    if (const auto offset = Handle(Geom_OffsetCurve)::DownCast(curve); !offset.IsNull()) {
        return new Geom_OffsetCurve(
            trimmed(offset->BasisCurve(), first, last),
            offset->Offset(),
            offset->Direction()
        );
    }
    if (const auto trim = Handle(Geom_TrimmedCurve)::DownCast(curve); !trim.IsNull()) {
        return trimmed(trim->BasisCurve(), first, last);
    }
    return new Geom_TrimmedCurve(curve, first, last);
}

bool sameConic(const Handle(Geom_Conic) & a, const Handle(Geom_Conic) & b, double tol, double atol)
{
    return a->Position().XDirection().Angle(b->Position().XDirection()) <= atol
        && a->Position().YDirection().Angle(b->Position().YDirection()) <= atol
        && a->Location().SquareDistance(b->Location()) <= tol * tol;
}

bool sameLine(const gp_Lin& a, const gp_Lin& b, double tol, double atol)
{
    // gp_Dir::Angle() is more exact for small angles and would reject lines that this accepts.
    const double dot = std::clamp(a.Direction().Dot(b.Direction()), -1.0, 1.0);
    return std::acos(dot) <= atol && a.Location().SquareDistance(b.Location()) <= tol * tol;
}

template<class Curve>
bool samePoles(const Curve& a, const Curve& b, double tol)
{
    if (a->NbPoles() != b->NbPoles()) {
        return false;
    }
    for (int i = 1; i <= a->NbPoles(); ++i) {
        if (a->Pole(i).SquareDistance(b->Pole(i)) > tol * tol
            || std::fabs(a->Weight(i) - b->Weight(i)) > tol) {
            return false;
        }
    }
    return true;
}

bool sameBasis(
    const Handle(Geom_Curve) & first,
    const Handle(Geom_Curve) & second,
    double tol,
    double atol
)
{
    return !first.IsNull() && !second.IsNull() && first->DynamicType() == second->DynamicType()
        && sameCurve(first, second, tol, atol);
}
}  // namespace

bool isLinear(const Handle(Geom_Curve) & curve)
{
    return isLinear(GeomAdaptor_Curve(curve));
}

Handle(Geom_Curve) edgeCurve(const TopoDS_Edge& edge)
{
    const BRepAdaptor_Curve adapt(edge);
    Handle(Geom_Curve) curve;
    switch (adapt.GetType()) {
        case GeomAbs_Line:
            curve = new Geom_Line(adapt.Line());
            break;
        case GeomAbs_Circle:
            curve = new Geom_Circle(adapt.Circle());
            break;
        case GeomAbs_Ellipse:
            curve = new Geom_Ellipse(adapt.Ellipse());
            break;
        case GeomAbs_Hyperbola:
            curve = new Geom_Hyperbola(adapt.Hyperbola());
            break;
        case GeomAbs_Parabola:
            curve = new Geom_Parabola(adapt.Parabola());
            break;
        case GeomAbs_BezierCurve:
            curve = adapt.Bezier();
            break;
        case GeomAbs_BSplineCurve:
            curve = adapt.BSpline();
            break;
        case GeomAbs_OffsetCurve:
            curve = adapt.OffsetCurve();
            break;
        default:
            return {};
    }
    const double first = adapt.FirstParameter();
    const double last = adapt.LastParameter();
    if (curve->FirstParameter() != first || curve->LastParameter() != last) {
        return trimmed(curve, first, last);
    }
    return curve;
}

bool sameCurve(const Handle(Geom_Curve) & first, const Handle(Geom_Curve) & second, double tol, double atol)
{
    const bool sameType = first->DynamicType() == second->DynamicType();
    if (const auto line = Handle(Geom_Line)::DownCast(first); !line.IsNull()) {
        if (sameType) {
            return sameLine(line->Lin(), Handle(Geom_Line)::DownCast(second)->Lin(), tol, atol);
        }
        if (!isLinear(second)) {
            return false;
        }
        const gp_Pnt start = second->Value(second->FirstParameter());
        const gp_Pnt end = second->Value(second->LastParameter());
        return sameLine(line->Lin(), gp_Lin(start, gp_Vec(start, end)), tol, atol);
    }
    if (const auto a = Handle(Geom_BSplineCurve)::DownCast(first); !a.IsNull()) {
        if (!sameType) {
            if (!isLinear(first)) {
                return false;
            }
            const gp_Pnt start = a->StartPoint();
            const gp_Pnt end = a->EndPoint();
            const Handle(Geom_Line) line = new Geom_Line(start, gp_Vec(start, end));
            return sameCurve(new Geom_TrimmedCurve(line, 0.0, start.Distance(end)), second, tol, atol);
        }
        const auto b = Handle(Geom_BSplineCurve)::DownCast(second);
        if (a->NbKnots() != b->NbKnots() || a->Degree() != b->Degree()
            || a->IsPeriodic() != b->IsPeriodic() || !samePoles(a, b, tol)) {
            return false;
        }
        for (int i = 1; i <= a->NbKnots(); ++i) {
            if (std::fabs(a->Knot(i) - b->Knot(i)) > tol) {
                return false;
            }
        }
        return true;
    }
    if (!sameType) {
        return false;
    }
    if (const auto a = Handle(Geom_BezierCurve)::DownCast(first); !a.IsNull()) {
        return samePoles(a, Handle(Geom_BezierCurve)::DownCast(second), tol);
    }
    if (const auto a = Handle(Geom_TrimmedCurve)::DownCast(first); !a.IsNull()) {
        const auto b = Handle(Geom_TrimmedCurve)::DownCast(second);
        return std::fabs(a->FirstParameter() - b->FirstParameter()) <= tol
            && std::fabs(a->LastParameter() - b->LastParameter()) <= tol
            && sameBasis(a->BasisCurve(), b->BasisCurve(), tol, atol);
    }
    if (const auto a = Handle(Geom_OffsetCurve)::DownCast(first); !a.IsNull()) {
        const auto b = Handle(Geom_OffsetCurve)::DownCast(second);
        return a->Direction().Angle(b->Direction()) <= atol
            && std::fabs(a->Offset() - b->Offset()) <= tol
            && sameBasis(a->BasisCurve(), b->BasisCurve(), tol, atol);
    }
    const auto conic = Handle(Geom_Conic)::DownCast(first);
    if (conic.IsNull() || !sameConic(conic, Handle(Geom_Conic)::DownCast(second), tol, atol)) {
        return false;
    }
    if (const auto a = Handle(Geom_Circle)::DownCast(first); !a.IsNull()) {
        return std::fabs(a->Radius() - Handle(Geom_Circle)::DownCast(second)->Radius()) <= tol;
    }
    if (const auto a = Handle(Geom_Ellipse)::DownCast(first); !a.IsNull()) {
        const auto b = Handle(Geom_Ellipse)::DownCast(second);
        return std::fabs(a->MajorRadius() - b->MajorRadius()) <= tol
            && std::fabs(a->MinorRadius() - b->MinorRadius()) <= tol;
    }
    if (const auto a = Handle(Geom_Hyperbola)::DownCast(first); !a.IsNull()) {
        const auto b = Handle(Geom_Hyperbola)::DownCast(second);
        return std::fabs(a->MajorRadius() - b->MajorRadius()) <= tol
            && std::fabs(a->MinorRadius() - b->MinorRadius()) <= tol;
    }
    const auto a = Handle(Geom_Parabola)::DownCast(first);
    return !a.IsNull() && std::fabs(a->Focal() - Handle(Geom_Parabola)::DownCast(second)->Focal()) < tol;
}

bool findEdgePlane(const TopoDS_Shape& shape, double tol, gp_Pln& plane)
{
    // If only the edge or only its geometry has a transformation, BRepLib_FindSurface returns a
    // plane with the wrong transformation.
    const BRepLib_FindSurface finder(BRepBuilderAPI_Copy(shape).Shape(), tol, Standard_True);
    if (!finder.Found()) {
        return false;
    }
    plane = GeomAdaptor_Surface(finder.Surface()).Plane();
    return true;
}
}  // namespace Part::Occt
