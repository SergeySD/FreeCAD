// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctSolids.h"

#include <cmath>
#include <numbers>
#include <BRep_Tool.hxx>
#include <BRepAdaptor_Curve.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_GTransform.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_MakeVertex.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepLib.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepPrim_Cylinder.hxx>
#include <BRepPrim_Wedge.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepPrimAPI_MakeRevolution.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <GCE2d_MakeSegment.hxx>
#include <Geom2d_Ellipse.hxx>
#include <Geom2d_Line.hxx>
#include <Geom2d_TrimmedCurve.hxx>
#include <Geom_BezierCurve.hxx>
#include <Geom_Circle.hxx>
#include <Geom_ConicalSurface.hxx>
#include <Geom_CylindricalSurface.hxx>
#include <Geom_SurfaceOfRevolution.hxx>
#include <GeomFill_CorrectedFrenet.hxx>
#include <GeomFill_CurveAndTrihedron.hxx>
#include <GeomFill_EvolvedSection.hxx>
#include <GeomFill_Sweep.hxx>
#include <Law_Constant.hxx>
#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TColgp_Array1OfPnt.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Ax2.hxx>
#include <gp_Circ.hxx>

// Header only. The worker does not link to FreeCAD.
#include <Base/Tools.h>

namespace Part::Occt
{
namespace
{
static Handle(Law_Function) CreateBsFunction(
    const Standard_Real theFirst,
    const Standard_Real theLast,
    const Standard_Real theRadius
)
{
    (void)theRadius;
    // Handle(Law_BSpline) aBs;
    // Handle(Law_BSpFunc) aFunc = new Law_BSpFunc (aBs, theFirst, theLast);
    Handle(Law_Constant) aFunc = new Law_Constant();
    aFunc->Set(1, theFirst, theLast);
    return aFunc;
}

TopoDS_Shape makeTube(
    const TopoDS_Shape& path,
    double radius,
    double tol,
    int cont,
    int maxdegree,
    int maxsegm
)
{
    // http://opencascade.blogspot.com/2009/11/surface-modeling-part3.html
    Standard_Real theTol = tol;
    Standard_Real theRadius = radius;
    // Standard_Boolean theIsPolynomial = Standard_True;
    Standard_Boolean myIsElem = Standard_True;
    GeomAbs_Shape theContinuity = GeomAbs_Shape(cont);
    Standard_Integer theMaxDegree = maxdegree;
    Standard_Integer theMaxSegment = maxsegm;

    if (path.IsNull()) {
        throw Standard_Failure("Cannot sweep along empty spine");
    }

    Handle(Adaptor3d_Curve) myPath;

    if (path.ShapeType() == TopAbs_EDGE) {
        const TopoDS_Edge& path_edge = TopoDS::Edge(path);
        myPath = new BRepAdaptor_Curve(path_edge);
    }
    else {
        throw Standard_Failure("Spine shape is not an edge");
    }

    // circular profile
    Handle(Geom_Circle) aCirc = new Geom_Circle(gp::XOY(), theRadius);
    aCirc->Rotate(gp::OZ(), std::numbers::pi / 2.);

    // perpendicular section
    Handle(Law_Function)
        myEvol = CreateBsFunction(myPath->FirstParameter(), myPath->LastParameter(), theRadius);
    Handle(GeomFill_SectionLaw) aSec = new GeomFill_EvolvedSection(aCirc, myEvol);
    Handle(GeomFill_LocationLaw) aLoc = new GeomFill_CurveAndTrihedron(new GeomFill_CorrectedFrenet);
    aLoc->SetCurve(myPath);

    GeomFill_Sweep mkSweep(aLoc, myIsElem);
    mkSweep.SetTolerance(theTol);
    mkSweep.Build(aSec, GeomFill_Location, theContinuity, theMaxDegree, theMaxSegment);
    if (mkSweep.IsDone()) {
        Handle(Geom_Surface) mySurface = mkSweep.Surface();
        // Standard_Real myError = mkSweep.ErrorOnSurface();

        Standard_Real u1, u2, v1, v2;
        mySurface->Bounds(u1, u2, v1, v2);
        BRepBuilderAPI_MakeFace mkBuilder(mySurface, u1, u2, v1, v2, Precision::Confusion());
        return mkBuilder.Shape();
    }

    return {};
}

TopoDS_Shape makeTorus(
    Standard_Real radius1,
    Standard_Real radius2,
    Standard_Real angle1,
    Standard_Real angle2,
    Standard_Real angle3,
    Standard_Boolean closeWithCenter
)
{
    // https://forum.freecad.org/viewtopic.php?f=3&t=1445
    // https://forum.freecad.org/viewtopic.php?f=3&t=52719
    // Build a torus
    gp_Circ circle;
    circle.SetRadius(radius2);
    gp_Pnt pos(radius1, 0, 0);
    gp_Dir dir(0, 1, 0);
    circle.SetAxis(gp_Ax1(pos, dir));

    BRepBuilderAPI_MakeEdge mkEdge(
        circle,
        angle1,
        angle2
    );
    BRepBuilderAPI_MakeWire mkWire;
    mkWire.Add(mkEdge.Edge());

    if (closeWithCenter) {
        BRepBuilderAPI_MakeVertex mkVertex(pos);
        BRepBuilderAPI_MakeEdge mkEdge1(mkVertex.Vertex(), mkEdge.Vertex1());
        BRepBuilderAPI_MakeEdge mkEdge2(mkVertex.Vertex(), mkEdge.Vertex2());
        mkWire.Add(mkEdge1.Edge());
        mkWire.Add(mkEdge2.Edge());
    }

    BRepBuilderAPI_MakeFace mkFace(mkWire.Wire());
    BRepPrimAPI_MakeRevol mkRevol(
        mkFace.Face(),
        gp_Ax1(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)),
        angle3,
        Standard_True
    );
    return mkRevol.Shape();
}

TopoDS_Shape makeHelix(
    Standard_Real pitch,
    Standard_Real height,
    Standard_Real radius,
    Standard_Real angle,
    Standard_Boolean leftHanded,
    Standard_Boolean newStyle
)
{
    using std::numbers::pi;

    if (fabs(pitch) < Precision::Confusion()) {
        throw Standard_Failure("Pitch of helix too small");
    }

    if (fabs(height) < Precision::Confusion()) {
        throw Standard_Failure("Height of helix too small");
    }

    if ((height > 0 && pitch < 0) || (height < 0 && pitch > 0)) {
        throw Standard_Failure("Pitch and height of helix not compatible");
    }

    gp_Ax2 cylAx2(gp_Pnt(0.0, 0.0, 0.0), gp::DZ());
    Handle(Geom_Surface) surf;
    if (angle < Precision::Confusion()) {
        if (radius < Precision::Confusion()) {
            throw Standard_Failure("Radius of helix too small");
        }
        surf = new Geom_CylindricalSurface(cylAx2, radius);
    }
    else {
        angle = Base::toRadians(angle);
        if (angle < Precision::Confusion()) {
            throw Standard_Failure("Angle of helix too small");
        }
        surf = new Geom_ConicalSurface(gp_Ax3(cylAx2), angle, radius);
    }

    gp_Pnt2d aPnt(0, 0);
    gp_Dir2d aDir(2. * pi, pitch);
    Standard_Real coneDir = 1.0;
    if (leftHanded) {
        aDir.SetCoord(-2. * pi, pitch);
        coneDir = -1.0;
    }
    gp_Ax2d aAx2d(aPnt, aDir);

    Handle(Geom2d_Line) line = new Geom2d_Line(aAx2d);
    gp_Pnt2d beg = line->Value(0);
    gp_Pnt2d end = line->Value(sqrt(4.0 * pi * pi + pitch * pitch) * (height / pitch));

    if (newStyle) {
        // See discussion at 0001247: Part Conical Helix Height/Pitch Incorrect
        if (angle >= Precision::Confusion()) {
            // calculate end point for conical helix
            Standard_Real v = height / cos(angle);
            Standard_Real u = coneDir * (height / pitch) * 2.0 * pi;
            gp_Pnt2d cend(u, v);
            end = cend;
        }
    }

    Handle(Geom2d_TrimmedCurve) segm = GCE2d_MakeSegment(beg, end);

    TopoDS_Edge edgeOnSurf = BRepBuilderAPI_MakeEdge(segm, surf);
    TopoDS_Wire wire = BRepBuilderAPI_MakeWire(edgeOnSurf);
    BRepLib::BuildCurves3d(wire);
    return TopoDS_Shape(std::move(wire));
}

// A workaround for an OCC problem found in helices with more than
// some magic number of turns.  See Mantis #0954.
TopoDS_Shape makeLongHelix(
    Standard_Real pitch,
    Standard_Real height,
    Standard_Real radius,
    Standard_Real angle,
    Standard_Boolean leftHanded
)
{
    using std::numbers::pi;

    if (pitch < Precision::Confusion()) {
        throw Standard_Failure("Pitch of helix too small");
    }

    if (height < Precision::Confusion()) {
        throw Standard_Failure("Height of helix too small");
    }

    gp_Ax2 cylAx2(gp_Pnt(0.0, 0.0, 0.0), gp::DZ());
    Handle(Geom_Surface) surf;
    Standard_Boolean isCylinder;

    if (std::fabs(angle) < Precision::Confusion()) {  // Cylindrical helix
        if (radius < Precision::Confusion()) {
            throw Standard_Failure("Radius of helix too small");
        }
        surf = new Geom_CylindricalSurface(cylAx2, radius);
        isCylinder = true;
    }
    else {  // Conical helix
        angle = Base::toRadians(angle);
        surf = new Geom_ConicalSurface(gp_Ax3(cylAx2), angle, radius);
        isCylinder = false;
    }

    Standard_Real turns = height / pitch;
    unsigned long wholeTurns = floor(turns);
    Standard_Real partTurn = turns - wholeTurns;

    gp_Pnt2d aPnt(0, 0);
    gp_Dir2d aDir(2. * pi, pitch);
    Standard_Real coneDir = 1.0;
    if (leftHanded) {
        aDir.SetCoord(-2. * pi, pitch);
        coneDir = -1.0;
    }
    gp_Ax2d aAx2d(aPnt, aDir);
    Handle(Geom2d_Line) line = new Geom2d_Line(aAx2d);
    gp_Pnt2d beg = line->Value(0);
    gp_Pnt2d end;
    Standard_Real u, v;
    BRepBuilderAPI_MakeWire mkWire;
    Handle(Geom2d_TrimmedCurve) segm;
    TopoDS_Edge edgeOnSurf;

    for (unsigned long i = 0; i < wholeTurns; i++) {
        if (isCylinder) {
            end = line->Value(sqrt(4.0 * pi * pi + pitch * pitch) * (i + 1));
        }
        else {
            u = coneDir * (i + 1) * 2.0 * pi;
            v = ((i + 1) * pitch) / cos(angle);
            end = gp_Pnt2d(u, v);
        }
        segm = GCE2d_MakeSegment(beg, end);
        edgeOnSurf = BRepBuilderAPI_MakeEdge(segm, surf);
        mkWire.Add(edgeOnSurf);
        beg = end;
    }

    if (partTurn > Precision::Confusion()) {
        if (isCylinder) {
            end = line->Value(sqrt(4.0 * pi * pi + pitch * pitch) * turns);
        }
        else {
            u = coneDir * turns * 2.0 * pi;
            v = height / cos(angle);
            end = gp_Pnt2d(u, v);
        }
        segm = GCE2d_MakeSegment(beg, end);
        edgeOnSurf = BRepBuilderAPI_MakeEdge(segm, surf);
        mkWire.Add(edgeOnSurf);
    }

    TopoDS_Wire wire = mkWire.Wire();
    BRepLib::BuildCurves3d(wire);
    return TopoDS_Shape(std::move(wire));
}

TopoDS_Shape makeSpiralHelix(
    Standard_Real radiusbottom,
    Standard_Real radiustop,
    Standard_Real height,
    Standard_Real nbturns,
    Standard_Real breakperiod,
    Standard_Boolean leftHanded
)
{
    // 1000 periods is an OCCT limit. The 3D curve gets truncated
    // if the 2D curve spans beyond this limit.
    if ((breakperiod < 0) || (breakperiod > 1000)) {
        throw Standard_Failure("Break period must be in [0, 1000]");
    }
    if (breakperiod == 0) {
        breakperiod = 1000;
    }
    if (nbturns <= 0) {
        throw Standard_Failure("Number of turns must be greater than 0");
    }

    Standard_Real nbPeriods = nbturns / breakperiod;
    Standard_Real nbFullPeriods = floor(nbPeriods);
    Standard_Real partPeriod = nbPeriods - nbFullPeriods;

    // A Bezier curve is used below, to get a periodic surface also for spirals.
    TColgp_Array1OfPnt poles(1, 2);
    poles(1) = gp_Pnt(radiusbottom, 0, 0);
    poles(2) = gp_Pnt(radiustop, 0, height);
    Handle(Geom_BezierCurve) meridian = new Geom_BezierCurve(poles);

    gp_Ax1 axis(gp_Pnt(0.0, 0.0, 0.0), gp::DZ());
    Handle(Geom_Surface) surf = new Geom_SurfaceOfRevolution(meridian, axis);

    gp_Pnt2d beg(0, 0);
    gp_Pnt2d end(0, 0);
    gp_Vec2d dir(breakperiod * 2.0 * std::numbers::pi, 1 / nbPeriods);
    if (leftHanded == Standard_True) {
        dir = gp_Vec2d(-breakperiod * 2.0 * std::numbers::pi, 1 / nbPeriods);
    }
    Handle(Geom2d_TrimmedCurve) segm;
    TopoDS_Edge edgeOnSurf;
    BRepBuilderAPI_MakeWire mkWire;
    for (unsigned long i = 0; i < nbFullPeriods; i++) {
        end = beg.Translated(dir);
        segm = GCE2d_MakeSegment(beg, end);
        edgeOnSurf = BRepBuilderAPI_MakeEdge(segm, surf);
        mkWire.Add(edgeOnSurf);
        beg = end;
    }
    if (partPeriod > Precision::Confusion()) {
        dir.Scale(partPeriod);
        end = beg.Translated(dir);
        segm = GCE2d_MakeSegment(beg, end);
        edgeOnSurf = BRepBuilderAPI_MakeEdge(segm, surf);
        mkWire.Add(edgeOnSurf);
    }

    TopoDS_Wire wire = mkWire.Wire();
    BRepLib::BuildCurves3d(
        wire,
        Precision::Confusion() * 1e-6 * (radiusbottom + radiustop),
        GeomAbs_Shape::GeomAbs_C1,
        14,
        10000
    );  // precision must be reduced for very large parts to avoid #17113
    return TopoDS_Shape(std::move(wire));
}

TopoDS_Shape makeThread(
    Standard_Real pitch,
    Standard_Real depth,
    Standard_Real height,
    Standard_Real radius
)
{
    using std::numbers::pi;
    if (pitch < Precision::Confusion()) {
        throw Standard_Failure("Pitch of thread too small");
    }

    if (depth < Precision::Confusion()) {
        throw Standard_Failure("Depth of thread too small");
    }

    if (height < Precision::Confusion()) {
        throw Standard_Failure("Height of thread too small");
    }

    if (radius < Precision::Confusion()) {
        throw Standard_Failure("Radius of thread too small");
    }

    // Threading : Create Surfaces
    gp_Ax2 cylAx2(gp_Pnt(0.0, 0.0, 0.0), gp::DZ());
    Handle(Geom_CylindricalSurface) aCyl1 = new Geom_CylindricalSurface(cylAx2, radius);
    Handle(Geom_CylindricalSurface) aCyl2 = new Geom_CylindricalSurface(cylAx2, radius + depth);

    // Threading : Define 2D Curves
    gp_Pnt2d aPnt(2. * pi, height / 2.);
    gp_Dir2d aDir(2. * pi, height / 4.);
    gp_Ax2d aAx2d(aPnt, aDir);

    Standard_Real aMajor = 2. * pi;
    Standard_Real aMinor = pitch;

    Handle(Geom2d_Ellipse) anEllipse1 = new Geom2d_Ellipse(aAx2d, aMajor, aMinor);
    Handle(Geom2d_Ellipse) anEllipse2 = new Geom2d_Ellipse(aAx2d, aMajor, aMinor / 4);

    Handle(Geom2d_TrimmedCurve) aArc1 = new Geom2d_TrimmedCurve(anEllipse1, 0, pi);
    Handle(Geom2d_TrimmedCurve) aArc2 = new Geom2d_TrimmedCurve(anEllipse2, 0, pi);

    gp_Pnt2d anEllipsePnt1 = anEllipse1->Value(0);
    gp_Pnt2d anEllipsePnt2 = anEllipse1->Value(pi);

    Handle(Geom2d_TrimmedCurve) aSegment = GCE2d_MakeSegment(anEllipsePnt1, anEllipsePnt2);

    // Threading : Build Edges and Wires
    TopoDS_Edge aEdge1OnSurf1 = BRepBuilderAPI_MakeEdge(aArc1, aCyl1);
    TopoDS_Edge aEdge2OnSurf1 = BRepBuilderAPI_MakeEdge(aSegment, aCyl1);
    TopoDS_Edge aEdge1OnSurf2 = BRepBuilderAPI_MakeEdge(aArc2, aCyl2);
    TopoDS_Edge aEdge2OnSurf2 = BRepBuilderAPI_MakeEdge(aSegment, aCyl2);

    TopoDS_Wire threadingWire1 = BRepBuilderAPI_MakeWire(aEdge1OnSurf1, aEdge2OnSurf1);
    TopoDS_Wire threadingWire2 = BRepBuilderAPI_MakeWire(aEdge1OnSurf2, aEdge2OnSurf2);

    BRepLib::BuildCurves3d(threadingWire1);
    BRepLib::BuildCurves3d(threadingWire2);

    BRepOffsetAPI_ThruSections aTool(Standard_True);

    aTool.AddWire(threadingWire1);
    aTool.AddWire(threadingWire2);
    aTool.CheckCompatibility(Standard_False);

    return aTool.Shape();
}

TopoDS_Shape makeEllipsoid(
    double radius1,
    double radius2,
    double radius3,
    double angle1,
    double angle2,
    double angle3
)
{
    BRepPrimAPI_MakeSphere mkSphere(gp::XOY(), radius2, angle1, angle2, angle3);
    // issue #1798: A third radius has been introduced. To be backward
    // compatible if radius3 is 0.0 (default) it's handled to be the same
    // as radius2
    const double scaleY = radius3 >= Precision::Confusion() ? radius3 / radius2 : 1.0;
    gp_GTrsf mat;
    mat.SetValue(2, 2, scaleY);
    mat.SetValue(3, 3, radius1 / radius2);
    BRepBuilderAPI_GTransform mkTrsf(mkSphere.Shape(), mat);
    return mkTrsf.Shape();
}
}  // namespace

TopoDS_Shape primitive(const PrimitiveSpec& params)
{
    const auto& v = params.values;
    const auto vector = [&v](std::size_t i) { return gp_Vec(v.at(i), v.at(i + 1), v.at(i + 2)); };
    const auto axis = [&](std::size_t i) {
        return v.size() == i ? gp::XOY()
                             : gp_Ax2(gp_Pnt(vector(i).XYZ()), gp_Dir(vector(i + 3).XYZ()));
    };
    switch (params.kind) {
        case PrimitiveSpec::Box:
            return BRepPrimAPI_MakeBox(axis(3), v.at(0), v.at(1), v.at(2)).Shape();
        case PrimitiveSpec::Wedge: {
            BRepPrim_Wedge mkWedge(
                axis(10), v.at(0), v.at(1), v.at(2), v.at(3), v.at(4), v.at(5), v.at(6), v.at(7),
                v.at(8), v.at(9));
            BRepBuilderAPI_MakeSolid mkSolid;
            mkSolid.Add(mkWedge.Shell());
            return mkSolid.Solid();
        }
        case PrimitiveSpec::Cylinder:
            return BRepPrimAPI_MakeCylinder(axis(3), v.at(0), v.at(1), v.at(2)).Shape();
        case PrimitiveSpec::ObliqueCylinder: {
            BRepPrimAPI_MakeCylinder mkCylr(v.at(0), v.at(1), v.at(2));
            BRepPrim_Cylinder prim = mkCylr.Cylinder();
            return BRepPrimAPI_MakePrism(prim.BottomFace(), vector(3)).Shape();
        }
        case PrimitiveSpec::Cone:
            return BRepPrimAPI_MakeCone(axis(4), v.at(0), v.at(1), v.at(2), v.at(3)).Shape();
        case PrimitiveSpec::Sphere:
            return BRepPrimAPI_MakeSphere(axis(4), v.at(0), v.at(1), v.at(2), v.at(3)).Shape();
        case PrimitiveSpec::Ellipsoid:
            return makeEllipsoid(v.at(0), v.at(1), v.at(2), v.at(3), v.at(4), v.at(5));
        case PrimitiveSpec::Torus:
            return BRepPrimAPI_MakeTorus(axis(5), v.at(0), v.at(1), v.at(2), v.at(3), v.at(4)).Shape();
        case PrimitiveSpec::RevolvedTorus:
            return makeTorus(v.at(0), v.at(1), v.at(2), v.at(3), v.at(4), v.at(5) != 0);
        case PrimitiveSpec::Prism: {
            BRepBuilderAPI_MakePolygon mkPoly;
            for (std::size_t i = 3; i < v.size(); i += 3) {
                mkPoly.Add(gp_Pnt(vector(i).XYZ()));
            }
            BRepBuilderAPI_MakeFace mkFace(mkPoly.Wire());
            return BRepPrimAPI_MakePrism(mkFace.Face(), vector(0)).Shape();
        }
        case PrimitiveSpec::Helix:
            return makeHelix(v.at(0), v.at(1), v.at(2), v.at(3), v.at(4) != 0, v.at(5) != 0);
        case PrimitiveSpec::LongHelix:
            return makeLongHelix(v.at(0), v.at(1), v.at(2), v.at(3), v.at(4) != 0);
        case PrimitiveSpec::SpiralHelix:
            return makeSpiralHelix(v.at(0), v.at(1), v.at(2), v.at(3), v.at(4), v.at(5) != 0);
        case PrimitiveSpec::Thread:
            return makeThread(v.at(0), v.at(1), v.at(2), v.at(3));
        case PrimitiveSpec::Tube:
            return makeTube(params.shape, v.at(0), v.at(1), int(v.at(2)), int(v.at(3)), int(v.at(4)));
        case PrimitiveSpec::Revolution: {
            double first, last;
            const auto curve = BRep_Tool::Curve(TopoDS::Edge(params.shape), first, last);
            BRepPrimAPI_MakeRevolution mkRev(axis(4), curve, v.at(0), v.at(1), v.at(2));
            switch (int(v.at(3))) {
                case PrimitiveSpec::Solid:
                    return mkRev.Solid();
                case PrimitiveSpec::Shell:
                    return mkRev.Shell();
                case PrimitiveSpec::Face:
                    return mkRev.Face();
                default:
                    return mkRev.Shape();
            }
        }
    }
    throw Standard_Failure("Unknown primitive");
}

std::vector<TopoDS_Shape> transformed(
    const TopoDS_Shape& shape,
    const std::vector<gp_Trsf>& trsfs,
    bool copy
)
{
    std::vector<TopoDS_Shape> shapes;
    shapes.reserve(trsfs.size());
    for (const auto& trsf : trsfs) {
        BRepBuilderAPI_Transform mkTrf(shape, trsf, copy);
        shapes.push_back(mkTrf.Shape());
    }
    return shapes;
}

TopoDS_Shape transformed(const TopoDS_Shape& shape, const gp_GTrsf& trsf, bool copySource, bool copy)
{
    TopoDS_Shape source = shape;
    if (copySource) {
        // this copy step seems to eliminate Part.OCCError: gp_GTrsf::Trsf() - non-orthogonal GTrsf
        // which may to be related to the tessellation of the input shape.  See Github issue #9651
        // for more detail.
        source = BRepBuilderAPI_Copy(shape).Shape();
    }
    BRepBuilderAPI_GTransform mkTrf(source, trsf, copy);
    return mkTrf.Shape();
}

std::unique_ptr<BRepBuilderAPI_MakeShape> sweep(const TopoDS_Shape& base, const SweepSpec& params)
{
    switch (params.kind) {
        case SweepSpec::Prism:
            return std::make_unique<BRepPrimAPI_MakePrism>(base, params.vector);
        case SweepSpec::Revolution:
            return std::make_unique<BRepPrimAPI_MakeRevol>(base, params.axis, params.angle);
        case SweepSpec::Transform:
            return std::make_unique<BRepBuilderAPI_Transform>(base, params.transform, params.copy);
    }
    throw Standard_Failure("Unknown sweep");
}
}  // namespace Part::Occt
