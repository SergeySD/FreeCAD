// SPDX-License-Identifier: LGPL-2.1-or-later
#include "SurfaceAlgoImpl.h"
#include "ShapeAnalysis_FreeBoundsFix.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepExtrema_DistShapeShape.hxx>
#include <BRepFill.hxx>
#include <BRepLProp_SLProps.hxx>
#include <BRepOffsetAPI_MakeEvolved.hxx>
#include <BRepOffsetAPI_MakeFilling.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepProj_Projection.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GeomAPI_PointsToBSplineSurface.hxx>
#include <GeomConvert.hxx>
#include <GeomFill_BSplineCurves.hxx>
#include <GeomFill_BezierCurves.hxx>
#include <GeomFill_NSections.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_BSplineSurface.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_BezierSurface.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <Precision.hxx>
#include <ShapeAnalysis.hxx>
#include <ShapeConstruct_Curve.hxx>
#include <ShapeExtend_WireData.hxx>
#include <ShapeFix_Face.hxx>
#include <ShapeFix_Wire.hxx>
#include <ShapeFix_Wireframe.hxx>
#include <Standard_ProgramError.hxx>
#include <StdFail_NotDone.hxx>
#include <TColGeom_SequenceOfCurve.hxx>
#include <TColgp_Array2OfPnt.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_HSequenceOfShape.hxx>
#include <TopoDS.hxx>

namespace Part::Occt
{
namespace
{
using Shapes = std::vector<TopoDS_Shape>;

TopTools_IndexedMapOfShape elements(const Shapes& shapes)
{
    TopTools_IndexedMapOfShape map;
    for (const auto& shape : shapes) {
        if (shape.IsNull()) {
            continue;
        }
        for (auto type : {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE}) {
            TopExp::MapShapes(shape, type, map);
        }
    }
    return map;
}

void needType(const TopoDS_Shape& shape, TopAbs_ShapeEnum type)
{
    need(!shape.IsNull() && shape.ShapeType() == type);
}

gp_Dir directionOf(const SurfaceCall& call)
{
    need(call.reals.size() >= 3);
    return {call.reals[0], call.reals[1], call.reals[2]};
}

// ---- Surfaces between curves ----

template<class Builder, class Curve>
Handle(Geom_BoundedSurface) fillCurves(const std::vector<Curve>& curves, int style)
{
    need(style >= GeomFill_StretchStyle && style <= GeomFill_CurvedStyle);
    const auto filling = static_cast<GeomFill_FillingStyle>(style);
    Builder builder;
    if (curves.size() == 2) {
        builder.Init(curves[0], curves[1], filling);
    }
    else if (curves.size() == 3) {
        builder.Init(curves[0], curves[1], curves[2], filling);
    }
    else if (curves.size() == 4) {
        builder.Init(curves[0], curves[1], curves[2], curves[3], filling);
    }
    return builder.Surface();
}

TopoDS_Face faceOf(const Handle(Geom_Surface) & surface)
{
    BRepBuilderAPI_MakeFace builder;
    Standard_Real u1, u2, v1, v2;
    // transfer surface bounds to face
    surface->Bounds(u1, u2, v1, v2);
    builder.Init(surface, u1, u2, v1, v2, Precision::Confusion());
    const TopoDS_Face face = builder.Face();
    if (!builder.IsDone()) {
        throw Standard_ProgramError("Face unable to be constructed\n");
    }
    if (face.IsNull()) {
        throw Standard_ProgramError("Resulting Face is null\n");
    }
    return face;
}

Handle(Geom_BSplineCurve) convertToBSpline(const Handle(Geom_Curve) & curve, double first, double last)
{
    ShapeConstruct_Curve scc;
    const auto spline = scc.ConvertToBSpline(curve, first, last, Precision::Confusion());
    if (spline.IsNull()) {
        throw Standard_Failure("A curve was not a B-spline and could not be converted into one.");
    }
    return spline;
}

void splitClosedEdge(const TopoDS_Edge& edge, Shapes& parts)
{
    Standard_Real first, last;
    Handle(Geom_Curve) curve = BRep_Tool::Curve(edge, first, last);
    Handle(Geom_BSplineCurve) bspline = Handle(Geom_BSplineCurve)::DownCast(curve);
    if (bspline.IsNull()) {
        ShapeConstruct_Curve scc;
        bspline = scc.ConvertToBSpline(curve, first, last, Precision::Confusion());
        if (bspline.IsNull()) {
            throw Standard_ProgramError("Failed to convert edge to bspline");
        }
        first = bspline->FirstParameter();
        last = bspline->LastParameter();
    }
    const auto step = (last - first) * 0.25;
    const auto m1 = first + step;
    const auto m2 = m1 + step;
    const auto m3 = m2 + step;
    const std::array<double, 5> limits {first, m1, m2, m3, last};
    for (int i = 0; i < 4; ++i) {
        BRepBuilderAPI_MakeEdge maker(
            GeomConvert::SplitBSplineCurve(bspline, limits[i], limits[i + 1], Precision::Confusion())
        );
        if (!maker.IsDone()) {
            throw Standard_ProgramError("Failed to split edge");
        }
        parts.push_back(maker.Edge());
    }
}

// Integers: style, keep Bezier curves. The second result is the parts of a single closed edge.
void bsplineFace(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.integers.size() == 2);
    Shapes edges = call.shapes;
    for (const auto& edge : edges) {
        needType(edge, TopAbs_EDGE);
    }
    Shapes parts;
    if (edges.size() == 1) {
        splitClosedEdge(TopoDS::Edge(edges[0]), parts);
        edges = parts;
    }
    need(edges.size() >= 2 && edges.size() <= 4);

    Handle(Geom_Surface) surface;
    Standard_Real u1, u2;
    if (call.integers[1]) {
        std::vector<Handle(Geom_BezierCurve)> curves;
        for (const auto& edge : edges) {
            TopLoc_Location heloc;  // this will be output
            const auto curve = Handle(Geom_BezierCurve)::DownCast(
                BRep_Tool::Curve(TopoDS::Edge(edge), heloc, u1, u2)
            );
            if (curve.IsNull()) {
                break;
            }
            // apply original transformation to control points, but do not move the source edge
            curves.push_back(Handle(Geom_BezierCurve)::DownCast(curve->Transformed(heloc.Transformation())));
        }
        if (curves.size() == edges.size()) {
            surface = fillCurves<GeomFill_BezierCurves>(curves, call.integers[0]);
        }
    }

    if (surface.IsNull()) {
        std::vector<Handle(Geom_BSplineCurve)> curves;
        for (const auto& shape : edges) {
            const TopoDS_Edge& edge = TopoDS::Edge(shape);
            TopLoc_Location heloc;  // this will be output
            Handle(Geom_Curve) c_geom = BRep_Tool::Curve(edge, heloc, u1, u2);
            Handle(Geom_BSplineCurve) bspline = Handle(Geom_BSplineCurve)::DownCast(c_geom);
            if (bspline.IsNull()) {
                // try to convert it into a B-spline
                BRepBuilderAPI_NurbsConvert mkNurbs(edge);
                TopoDS_Edge nurbs = TopoDS::Edge(mkNurbs.Shape());
                // avoid copying
                Handle(Geom_Curve) c_geom2 = BRep_Tool::Curve(nurbs, heloc, u1, u2);
                bspline = Handle(Geom_BSplineCurve)::DownCast(c_geom2);
                if (bspline.IsNull()) {
                    // BRepBuilderAPI_NurbsConvert failed, try ShapeConstruct_Curve now
                    bspline = convertToBSpline(c_geom, u1, u2);
                }
            }
            curves.push_back(
                Handle(Geom_BSplineCurve)::DownCast(bspline->Transformed(heloc.Transformation()))
            );
        }
        surface = fillCurves<GeomFill_BSplineCurves>(curves, call.integers[0]);
    }
    reply.results = {{faceOf(surface)}, std::move(parts)};
}

// Integers: style, use Bezier curves, reversed flags.
void geomFill(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() >= 2 && call.shapes.size() <= 4 && call.integers.size() >= 2);
    Handle(ShapeFix_Wire) aShFW = new ShapeFix_Wire;
    Handle(ShapeExtend_WireData) aWD = new ShapeExtend_WireData;
    for (const auto& edge : call.shapes) {
        needType(edge, TopAbs_EDGE);
        // make a copy of the shape and the underlying geometry to avoid to affect the input shapes
        aWD->Add(TopoDS::Edge(BRepBuilderAPI_Copy(edge).Shape()));
    }

    // Reorder the curves and fix the wire if required

    aShFW->Load(aWD);                         // Load in the wire
    aShFW->FixReorder();                      // Fix the order of the edges if required
    aShFW->ClosedWireMode() = Standard_True;  // Enables closed wire mode
    aShFW->FixConnected();                    // Fix connection between wires
    aShFW->FixSelfIntersection();             // Fix Self Intersection
    aShFW->Perform();                         // Perform the fixes

    const TopoDS_Wire wire = aShFW->Wire();  // Healed Wire
    if (wire.IsNull()) {
        throw Standard_Failure("Wire unable to be constructed\n");
    }

    const auto reverse = [&](auto& curves) {
        if (curves.size() == call.integers.size() - 2) {
            for (std::size_t i = 0; i < curves.size(); i++) {
                if (call.integers[i + 2]) {
                    curves[i]->Reverse();
                }
            }
        }
    };

    Standard_Real u1, u2;   // contains output
    TopLoc_Location heloc;  // this will be output
    Handle(Geom_Surface) surface;
    if (call.integers[1]) {
        std::vector<Handle(Geom_BezierCurve)> curves;
        for (TopExp_Explorer anExp(wire, TopAbs_EDGE); anExp.More(); anExp.Next()) {
            const auto bezier = Handle(Geom_BezierCurve)::DownCast(
                BRep_Tool::Curve(TopoDS::Edge(anExp.Current()), heloc, u1, u2)
            );
            if (bezier.IsNull()) {
                throw Standard_Failure("Curve not a Bezier Curve");
            }
            bezier->Segment(u1, u2);  // DownCast(c_geom) will not trim bezier, so DIY
            bezier->Transform(heloc.Transformation());  // apply original transformation to control points
            curves.push_back(bezier);
        }
        reverse(curves);
        surface = fillCurves<GeomFill_BezierCurves>(curves, call.integers[0]);
    }
    else {
        std::vector<Handle(Geom_BSplineCurve)> curves;
        for (TopExp_Explorer anExp(wire, TopAbs_EDGE); anExp.More(); anExp.Next()) {
            Handle(Geom_Curve)
                c_geom = BRep_Tool::Curve(TopoDS::Edge(anExp.Current()), heloc, u1, u2);
            Handle(Geom_BSplineCurve) bspline = Handle(Geom_BSplineCurve)::DownCast(c_geom);
            if (!bspline.IsNull()) {
                bspline->Segment(u1, u2);  // DownCast(c_geom) will not trim spline, so DIY
            }
            else {
                // try to convert it into a B-spline
                // Approximate the curve to non-rational polynomial BSpline
                // to avoid C0 continuity in output surface
                bspline = GeomConvert::CurveToBSplineCurve(
                    new Geom_TrimmedCurve(c_geom, u1, u2),
                    Convert_Polynomial
                );
                if (bspline.IsNull()) {
                    // GeomConvert failed, try ShapeConstruct_Curve now
                    bspline = convertToBSpline(c_geom, u1, u2);
                }
            }
            bspline->Transform(heloc.Transformation());  // apply original transformation to control points
            curves.push_back(bspline);
        }
        reverse(curves);
        surface = fillCurves<GeomFill_BSplineCurves>(curves, call.integers[0]);
    }
    reply.results = {{faceOf(surface)}};
}

void sections(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() >= 2);
    TColGeom_SequenceOfCurve curveSeq;
    for (const auto& edge : call.shapes) {
        needType(edge, TopAbs_EDGE);
        BRepAdaptor_Curve curve_adapt(TopoDS::Edge(edge));
        const TopLoc_Location& loc = edge.Location();
        Handle(Geom_TrimmedCurve) hCurve = new Geom_TrimmedCurve(
            curve_adapt.Curve().Curve(),
            curve_adapt.FirstParameter(),
            curve_adapt.LastParameter()
        );
        if (!loc.IsIdentity()) {
            hCurve->Transform(loc.Transformation());
        }
        curveSeq.Append(hCurve);
    }
    GeomFill_NSections fillOp(curveSeq);
    fillOp.ComputeSurface();
    Handle(Geom_BSplineSurface) aSurf = fillOp.BSplineSurface();
    if (aSurf.IsNull()) {
        reply.results = {{TopoDS_Shape()}};
        return;
    }
    reply.results = {{BRepBuilderAPI_MakeFace(aSurf, Precision::Confusion()).Face()}};
}

// Integers: samples in U and V. Reals: the extensions as factors (-U, +U, -V, +V), tolerance.
void extendedFace(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() == 1 && call.integers.size() == 2 && call.reals.size() == 5);
    needType(call.shapes[0], TopAbs_FACE);
    const int numU = call.integers[0];
    const int numV = call.integers[1];
    need(numU >= 2 && numV >= 2);

    BRepAdaptor_Surface adapt(TopoDS::Face(call.shapes[0]));
    double u1 = adapt.FirstUParameter();
    double u2 = adapt.LastUParameter();
    double v1 = adapt.FirstVParameter();
    double v2 = adapt.LastVParameter();

    double ur = u2 - u1;
    double vr = v2 - v1;
    double eu1 = u1 - ur * call.reals[0];
    double eu2 = u2 + ur * call.reals[1];
    double ev1 = v1 - vr * call.reals[2];
    double ev2 = v2 + vr * call.reals[3];
    double eur = eu2 - eu1;
    double evr = ev2 - ev1;

    TColgp_Array2OfPnt approxPoints(1, numU, 1, numV);
    for (int u = 0; u < numU; u++) {
        double uu = eu1 + u * eur / (numU - 1);
        for (int v = 0; v < numV; v++) {
            double vv = ev1 + v * evr / (numV - 1);
            BRepLProp_SLProps prop(adapt, uu, vv, 0, Precision::Confusion());
            approxPoints(u + 1, v + 1) = prop.Value();
        }
    }

    GeomAPI_PointsToBSplineSurface approx;
    approx.Init(approxPoints, Approx_ChordLength, 3, 5, GeomAbs_C2, call.reals[4]);

    Handle(Geom_BSplineSurface) surface(approx.Surface());
    reply.results = {{BRepBuilderAPI_MakeFace(surface, Precision::Confusion()).Face()}};
}

void filledFace(const SurfaceCall& call, JoinObserver& observer, SurfaceReply& reply)
{
    constexpr std::size_t fixed = 7;
    const auto& n = call.integers;
    need(n.size() >= fixed && n.size() % 2 == 1 && call.reals.size() == 4);
    const std::size_t count = (n.size() - fixed) / 2;
    need(n[0] >= 0 && call.shapes.size() == n[0] + 1 + 2 * count);
    const bool checked = call.op == SurfaceOp::Filling;

    BRepOffsetAPI_MakeFilling maker(
        n[1],
        n[2],
        n[3],
        n[4] != 0,
        call.reals[0],
        call.reals[1],
        call.reals[2],
        call.reals[3],
        n[5],
        n[6]
    );
    if (const auto& initial = call.shapes[n[0]]; !initial.IsNull()) {
        needType(initial, TopAbs_FACE);
        maker.LoadInitSurface(TopoDS::Face(initial));
    }

    // BRepFill_Filling crashes if the boundary edges are not added in a consecutive order.
    BRepBuilderAPI_MakeWire testWire;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& shape = call.shapes[n[0] + 1 + 2 * i];
        const auto& support = call.shapes[n[0] + 2 + 2 * i];
        const auto order = static_cast<GeomAbs_Shape>(n[fixed + 2 * i]);
        const bool bound = n[fixed + 1 + 2 * i] != 0;
        need(!shape.IsNull());
        switch (shape.ShapeType()) {
            case TopAbs_EDGE:
                if (bound && checked) {
                    testWire.Add(TopoDS::Edge(shape));
                    if (!testWire.IsDone()) {
                        throw Standard_Failure("Boundary edges must be added in a consecutive order");
                    }
                }
                if (!support.IsNull()) {
                    needType(support, TopAbs_FACE);
                }
                maker.Add(
                    TopoDS::Edge(shape),
                    support.IsNull() ? TopoDS_Face() : TopoDS::Face(support),
                    order,
                    bound
                );
                break;
            case TopAbs_FACE:
                maker.Add(TopoDS::Face(shape), order);
                break;
            case TopAbs_VERTEX:
                maker.Add(BRep_Tool::Pnt(TopoDS::Vertex(shape)));
                break;
            default:
                need(false);
        }
    }
    maker.Build(checked ? Message_ProgressRange() : observer.range());
    if (!maker.IsDone()) {
        if (checked) {
            throw Standard_Failure("Failed to create a face from constraints");
        }
        throw Standard_ProgramError("Failed to created face by filling edges");
    }
    const Shapes sources(call.shapes.begin(), call.shapes.begin() + n[0]);
    reply.steps.push_back({maker.Shape(), makerRows(maker, sources)});
}

const char* faceErrorText(BRepBuilderAPI_FaceError error)
{
    switch (error) {
        case BRepBuilderAPI_NoFace:
            return "No face";
        case BRepBuilderAPI_NotPlanar:
            return "Not planar";
        case BRepBuilderAPI_CurveProjectionFailed:
            return "Curve projection failed";
        case BRepBuilderAPI_ParametersOutOfRange:
            return "Parameters out of range";
        default:
            return "Unknown failure";
    }
}

void faceFromWires(const SurfaceCall& call, SurfaceReply& reply)
{
    need(!call.shapes.empty() && call.integers.size() == 1);
    const auto& support = call.shapes[0];
    if (!support.IsNull()) {
        needType(support, TopAbs_FACE);
    }
    for (auto it = call.shapes.begin() + 1; it != call.shapes.end(); ++it) {
        needType(*it, TopAbs_WIRE);
    }
    const auto wire = [&](std::size_t i) -> const TopoDS_Wire& {
        need(i < call.shapes.size());
        return TopoDS::Wire(call.shapes[i]);
    };
    std::size_t next = 2;
    BRepBuilderAPI_MakeFace maker;
    if (support.IsNull()) {
        maker = BRepBuilderAPI_MakeFace(wire(1));
    }
    else if (call.integers[0] == 0) {
        maker = BRepBuilderAPI_MakeFace(TopoDS::Face(support), wire(1));
    }
    else if (call.integers[0] == 1) {
        maker = BRepBuilderAPI_MakeFace(BRep_Tool::Surface(TopoDS::Face(support)), wire(1));
    }
    else {
        maker = BRepBuilderAPI_MakeFace(BRep_Tool::Surface(TopoDS::Face(support)), Precision::Confusion());
        next = 1;
    }
    if (!maker.IsDone()) {
        throw StdFail_NotDone(faceErrorText(maker.Error()));
    }
    for (; next < call.shapes.size(); ++next) {
        maker.Add(wire(next));
    }
    reply.results = {{maker.Face()}};
}

void ruledSurface(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() == 2 && !call.shapes[0].IsNull());
    const auto type = call.shapes[0].ShapeType();
    needType(call.shapes[1], type);
    need(type == TopAbs_EDGE || type == TopAbs_WIRE);
    if (type == TopAbs_EDGE) {
        reply.results = {
            {BRepFill::Face(TopoDS::Edge(call.shapes[0]), TopoDS::Edge(call.shapes[1]))}
        };
    }
    else {
        reply.results = {
            {BRepFill::Shell(TopoDS::Wire(call.shapes[0]), TopoDS::Wire(call.shapes[1]))}
        };
    }
}

void evolved(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() >= 2 && call.integers.size() == 4 && call.reals.size() == 1);
    const auto& spine = call.shapes[0];
    needType(call.shapes[1], TopAbs_WIRE);
    const auto& profile = TopoDS::Wire(call.shapes[1]);
    const auto join = static_cast<GeomAbs_JoinType>(call.integers[0]);
    const bool global = call.integers[1] != 0;
    const bool solid = call.integers[2] != 0;
    const bool onSpine = call.integers[3] != 0;
    const Shapes sources(call.shapes.begin() + 2, call.shapes.end());
    const auto run = [&](const auto& path) {
        BRepOffsetAPI_MakeEvolved maker(path, profile, join, global, solid, onSpine, call.reals[0]);
        reply.steps.push_back({maker.Shape(), makerRows(maker, sources)});
    };
    if (!spine.IsNull() && spine.ShapeType() == TopAbs_FACE) {
        run(TopoDS::Face(spine));
    }
    else {
        needType(spine, TopAbs_WIRE);
        run(TopoDS::Wire(spine));
    }
}

// ---- Projections ----

void projection(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() == 2 && call.integers.size() == 1 && call.reals.size() == 3);
    const auto& r = call.reals;
    if (call.integers[0]) {
        reply.results = {
            {BRepProj_Projection(call.shapes[0], call.shapes[1], gp_Pnt(r[0], r[1], r[2])).Shape()}
        };
    }
    else {
        reply.results = {
            {BRepProj_Projection(call.shapes[0], call.shapes[1], gp_Dir(r[0], r[1], r[2])).Shape()}
        };
    }
}

bool exceedsLimits(const SurfaceCall& call)
{
    need(call.shapes.size() >= 2 && call.integers.size() == 1);
    needType(call.shapes[0], TopAbs_FACE);
    const auto& face = TopoDS::Face(call.shapes[0]);
    const auto& profile = call.shapes[1];
    const gp_Dir direction = directionOf(call);
    const auto outer = call.shapes.begin() + 2;
    need(call.integers[0] >= 0 && call.integers[0] <= call.shapes.end() - outer);
    const auto inner = outer + call.integers[0];
    for (auto wire = outer; wire != inner; ++wire) {
        BRepProj_Projection proj(TopoDS::Wire(*wire), face, direction);
        if (!proj.More() || !proj.Current().Closed()) {
            return true;
        }
    }
    // It must also be checked that all projected inner wires of the upToFace
    // lie outside the sketch shape. If this is not the case then the sketch
    // shape is not completely covered by the upToFace. See #0003141
    return std::any_of(inner, call.shapes.end(), [&](const TopoDS_Shape& wire) {
        return BRepProj_Projection(TopoDS::Wire(wire), profile, -direction).More();
    });
}

TopoDS_Wire fixWire(const std::vector<TopoDS_Edge>& edges, const TopoDS_Face& supportFace)
{
    // try to sort and heal all wires
    // if the wires are not clean making a face will fail!
    Handle(TopTools_HSequenceOfShape) shapeList = new TopTools_HSequenceOfShape;
    Handle(TopTools_HSequenceOfShape) aWireHandle;
    Handle(TopTools_HSequenceOfShape) aWireWireHandle;

    for (const auto& it : edges) {
        shapeList->Append(it);
    }

    const double tolerance = 0.0001;
    Fix_ShapeAnalysis_FreeBounds_ConnectEdgesToWires(shapeList, tolerance, false, aWireHandle);
    Fix_ShapeAnalysis_FreeBounds_ConnectWiresToWires(aWireHandle, tolerance, false, aWireWireHandle);
    if (!aWireWireHandle || aWireWireHandle->IsEmpty()) {
        return {};
    }
    auto aShape = TopoDS::Wire(aWireWireHandle->Value(1));
    ShapeFix_Wire aWireRepair(aShape, supportFace, tolerance);
    aWireRepair.FixAddCurve3dMode() = 1;
    aWireRepair.FixAddPCurveMode() = 1;
    aWireRepair.Perform();

    ShapeFix_Wireframe aWireFramFix(aWireRepair.Wire());
    aWireFramFix.FixWireGaps();
    aWireFramFix.FixSmallEdges();
    return TopoDS::Wire(aWireFramFix.Shape());
}

TopoDS_Wire nearestProjection(
    const TopoDS_Shape& wire,
    const TopoDS_Face& supportFace,
    const gp_Dir& dir,
    const TopoDS_Shape& reference
)
{
    double minDistance = std::numeric_limits<double>::max();
    TopoDS_Wire wireToTake;
    for (BRepProj_Projection projection(wire, supportFace, dir); projection.More(); projection.Next()) {
        auto it = projection.Current();
        BRepExtrema_DistShapeShape distanceMeasure(it, reference);
        distanceMeasure.Perform();
        auto currentDistance = distanceMeasure.Value();
        if (currentDistance > minDistance) {
            continue;
        }
        wireToTake = it;
        minDistance = currentDistance;
    }

    return wireToTake;
}

std::vector<TopoDS_Edge> edgesOf(const TopoDS_Shape& shape)
{
    std::vector<TopoDS_Edge> edges;
    for (TopExp_Explorer xp(shape, TopAbs_EDGE); xp.More(); xp.Next()) {
        edges.push_back(TopoDS::Edge(xp.Current()));
    }
    return edges;
}

Shapes projectFace(const TopoDS_Face& face, const TopoDS_Face& supportFace, const gp_Dir& dir)
{
    Shapes shapes;
    for (const auto& wire : faceWires(face)) {
        shapes.push_back(
            fixWire(edgesOf(nearestProjection(wire, supportFace, dir, face)), supportFace)
        );
    }
    return shapes;
}

TopoDS_Face createFace(const Shapes& wires, const TopoDS_Face& supportFace)
{
    if (wires.empty()) {
        return {};
    }
    auto surface = BRep_Tool::Surface(supportFace);

    // create a wire of all edges in parametric space on the surface of the face to
    // projected
    //  --> otherwise BRepBuilderAPI_MakeFace can not make a face from the wire!
    std::vector<TopoDS_Wire> wiresInParametricSpace;
    for (const auto& wire : wires) {
        const auto edges = edgesOf(wire);
        if (edges.empty()) {
            continue;
        }

        std::vector<TopoDS_Edge> edgesInParametricSpace;
        for (const auto& edge : edges) {
            Standard_Real first {};
            Standard_Real last {};
            auto currentCurve = BRep_Tool::CurveOnSurface(edge, supportFace, first, last);
            if (!currentCurve) {
                continue;
            }
            edgesInParametricSpace.push_back(
                BRepBuilderAPI_MakeEdge(currentCurve, surface, first, last).Edge()
            );
        }
        wiresInParametricSpace.push_back(fixWire(edgesInParametricSpace, supportFace));
    }

    // try to create a face from the wires
    // the first wire is the otherwise
    // the following wires are the inside wires
    BRepBuilderAPI_MakeFace faceMaker;
    const auto isValid = [&] {
        ShapeFix_Face fix(faceMaker.Face());
        fix.Perform();
        return BRepCheck_Analyzer(fix.Face()).IsValid();
    };
    bool first = true;
    for (const auto& wire : wiresInParametricSpace) {
        if (first) {
            first = false;
            // change the wire direction, otherwise no face is created
            auto currentWire = TopoDS::Wire(wire.Reversed());
            if (supportFace.Orientation() == TopAbs_REVERSED) {
                currentWire = wire;
            }
            faceMaker = BRepBuilderAPI_MakeFace(surface, currentWire);
            if (!isValid()) {
                faceMaker = BRepBuilderAPI_MakeFace(surface, TopoDS::Wire(currentWire.Reversed()));
            }
        }
        else {
            // make a copy of the current face maker
            // if the face fails just try again with the copy
            TopoDS_Face tempCopy = BRepBuilderAPI_MakeFace(faceMaker.Face()).Face();
            faceMaker.Add(TopoDS::Wire(wire.Reversed()));
            if (!isValid()) {
                faceMaker = BRepBuilderAPI_MakeFace(tempCopy);
                faceMaker.Add(TopoDS::Wire(wire));
            }
        }
    }
    return faceMaker.Face();
}

void projectOnSurface(const SurfaceCall& call, SurfaceReply& reply)
{
    need(!call.shapes.empty() && call.integers.size() == 1 && call.reals.size() == 4);
    needType(call.shapes[0], TopAbs_FACE);
    const auto& support = TopoDS::Face(call.shapes[0]);
    const gp_Dir direction = directionOf(call);
    const double height = call.reals[3];
    for (std::size_t i = 1; i < call.shapes.size(); ++i) {
        const auto& shape = call.shapes[i];
        Shapes projected, faces, solids;
        const auto type = shape.IsNull() ? TopAbs_SHAPE : shape.ShapeType();
        if (type == TopAbs_FACE) {
            projected = projectFace(TopoDS::Face(shape), support, direction);
            if (call.integers[0]) {
                faces.push_back(createFace(projected, support));
                if (!faces[0].IsNull() && height >= Precision::Confusion()) {
                    gp_Vec extrusion(call.reals[0], call.reals[1], call.reals[2]);
                    extrusion.Reverse();
                    extrusion.Multiply(height);
                    solids.push_back(BRepPrimAPI_MakePrism(faces[0], extrusion).Shape());
                }
            }
        }
        else if (type == TopAbs_WIRE || type == TopAbs_EDGE) {
            const auto edges = edgesOf(nearestProjection(shape, support, direction, shape));
            projected.assign(edges.begin(), edges.end());
        }
        reply.results.push_back(std::move(projected));
        reply.results.push_back(std::move(faces));
        reply.results.push_back(std::move(solids));
    }
}

void joinCall(const SurfaceCall& call, JoinObserver& observer, SurfaceReply& reply)
{
    need(call.integers.size() == 4 && call.reals.size() == 2);
    std::vector<TopoDS_Edge> edges;
    for (const auto& edge : call.shapes) {
        needType(edge, TopAbs_EDGE);
        edges.push_back(TopoDS::Edge(edge));
    }
    const auto joined = joinWires(
        edges,
        {call.reals[0],
         call.reals[1],
         call.integers[0] != 0,
         call.integers[1] != 0,
         call.integers[2] != 0,
         call.integers[3] != 0},
        observer
    );
    // The history has entries for the source edges and for the edges that replace them.
    Shapes sources = call.shapes;
    sources.insert(sources.end(), joined.edges.begin(), joined.edges.end());
    reply.steps.push_back({joined.wires, historyRows(*joined.history, sources)});
    reply.results = {{joined.openWires}, joined.edges};
}
}  // namespace

const char* failureText(const Standard_Failure& failure)
{
    const char* text = failure.GetMessageString();
    return text ? text : "";
}

SurfaceRows historyRows(const BRepTools_History& history, const Shapes& sources)
{
    SurfaceRows rows;
    for (const auto& source : elements(sources)) {
        const auto& modified = history.Modified(source);
        const auto& generated = history.Generated(source);
        const bool deleted = history.IsRemoved(source);
        if (!modified.IsEmpty() || !generated.IsEmpty() || deleted) {
            rows.push_back(
                {source, {modified.begin(), modified.end()}, {generated.begin(), generated.end()}, deleted}
            );
        }
    }
    return rows;
}

SurfaceRows makerRows(BRepBuilderAPI_MakeShape& maker, const Shapes& sources)
{
    SurfaceRows rows;
    for (const auto& source : elements(sources)) {
        SurfaceStep::Row row {source, {}, {}};
        try {
            const auto& images = maker.Modified(source);
            row.modified.assign(images.begin(), images.end());
        }
        catch (const Standard_Failure&) {
        }
        try {
            const auto& images = maker.Generated(source);
            row.generated.assign(images.begin(), images.end());
        }
        catch (const Standard_Failure&) {
        }
        if (!row.modified.empty() || !row.generated.empty()) {
            rows.push_back(std::move(row));
        }
    }
    return rows;
}

void writePlane(const gp_Pln& plane, std::vector<double>& reals)
{
    const auto& position = plane.Position();
    for (const auto& vector :
         {position.Location().XYZ(), position.Direction().XYZ(), position.XDirection().XYZ()}) {
        reals.insert(reals.end(), {vector.X(), vector.Y(), vector.Z()});
    }
    reals.push_back(position.Direct() ? 1.0 : -1.0);
}

gp_Pln readPlane(const SurfaceCall& call)
{
    const auto& r = call.reals;
    need(r.size() == 10);
    gp_Ax3 position(gp_Pnt(r[0], r[1], r[2]), gp_Dir(r[3], r[4], r[5]), gp_Dir(r[6], r[7], r[8]));
    if (r[9] < 0) {
        position.YReverse();
    }
    return {position};
}

std::vector<TopoDS_Wire> faceWires(const TopoDS_Face& face)
{
    auto outerWire = ShapeAnalysis::OuterWire(face);
    std::vector<TopoDS_Wire> wires {outerWire};
    for (TopExp_Explorer xp(face, TopAbs_WIRE); xp.More(); xp.Next()) {
        auto currentWire = TopoDS::Wire(xp.Current());
        if (!currentWire.IsSame(outerWire)) {
            wires.push_back(currentWire);
        }
    }
    return wires;
}

SurfaceReply surface(const SurfaceCall& call, JoinObserver& observer)
{
    SurfaceReply reply;
    switch (call.op) {
        case SurfaceOp::SimpleFaces:
        case SurfaceOp::CheeseFaces:
        case SurfaceOp::CheeseShape:
        case SurfaceOp::BullseyeFaces:
        case SurfaceOp::RingFaces:
        case SurfaceOp::BuildFaces:
        case SurfaceOp::UnifiedFaces:
            makeFaces(call, observer, reply);
            break;
        case SurfaceOp::FixFaces:
            fixFaces(call, reply);
            break;
        case SurfaceOp::FaceFromWires:
            faceFromWires(call, reply);
            break;
        case SurfaceOp::JoinWires:
            joinCall(call, observer, reply);
            break;
        case SurfaceOp::FilledFace:
        case SurfaceOp::Filling:
            filledFace(call, observer, reply);
            break;
        case SurfaceOp::RuledSurface:
            ruledSurface(call, reply);
            break;
        case SurfaceOp::BSplineFace:
            bsplineFace(call, reply);
            break;
        case SurfaceOp::Evolved:
            evolved(call, reply);
            break;
        case SurfaceOp::Projection:
            projection(call, reply);
            break;
        case SurfaceOp::ProjectedLimits:
            reply.results.emplace_back();
            if (exceedsLimits(call)) {
                reply.results.back().push_back(call.shapes[0]);
            }
            break;
        case SurfaceOp::ProjectOnSurface:
            projectOnSurface(call, reply);
            break;
        case SurfaceOp::GeomFill:
            geomFill(call, reply);
            break;
        case SurfaceOp::Sections:
            sections(call, reply);
            break;
        case SurfaceOp::ExtendedFace:
            extendedFace(call, reply);
            break;
        default:
            need(false);
    }
    reply.shapes = call.shapes;
    reply.warnings = observer.warnings;
    reply.errors = observer.errors;
    return reply;
}
}  // namespace Part::Occt
