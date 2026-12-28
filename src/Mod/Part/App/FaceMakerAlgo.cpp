// SPDX-License-Identifier: LGPL-2.1-or-later
#include "SurfaceAlgoImpl.h"

#include <algorithm>
#include <cmath>
#include <list>
#include <numeric>
#include <set>

#include <BOPAlgo_BuilderFace.hxx>
#include <BOPTools_AlgoTools3D.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_BuilderAlgo.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepFill_Filling.hxx>
#include <BRepGProp.hxx>
#include <BRepLib.hxx>
#include <BRepLib_FindSurface.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <Geom2dAPI_InterCurveCurve.hxx>
#include <Geom2dAPI_ProjectPointOnCurve.hxx>
#include <GeomAPI.hxx>
#include <GeomAPI_ProjectPointOnSurf.hxx>
#include <GeomAdaptor_Surface.hxx>
#include <Geom_Conic.hxx>
#include <Geom_Line.hxx>
#include <Geom_Plane.hxx>
#include <IntTools_Context.hxx>
#include <IntTools_FClass2d.hxx>
#include <Precision.hxx>
#include <ShapeAnalysis.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <ShapeExtend_Explorer.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Wire.hxx>
#include <Standard_DomainError.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_HSequenceOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>

namespace Part::Occt
{
namespace
{
using Shapes = std::vector<TopoDS_Shape>;
using Wires = std::vector<TopoDS_Wire>;
using Plane = std::optional<gp_Pln>;

// ---- Cheese ----

TopoDS_Shape cheese(std::list<TopoDS_Wire>& wires)
{
    BRepBuilderAPI_MakeFace mkFace(wires.front());
    const TopoDS_Face& face = mkFace.Face();
    if (face.IsNull()) {
        return face;
    }
    gp_Dir axis(0, 0, 1);
    BRepAdaptor_Surface adapt(face);
    if (adapt.GetType() == GeomAbs_Plane) {
        axis = adapt.Plane().Axis().Direction();
    }

    wires.pop_front();
    for (auto wire : wires) {
        BRepBuilderAPI_MakeFace mkInnerFace(wire);
        const TopoDS_Face& inner_face = mkInnerFace.Face();
        if (inner_face.IsNull()) {
            return inner_face;  // failure
        }
        gp_Dir inner_axis(0, 0, 1);
        BRepAdaptor_Surface adapt(inner_face);
        if (adapt.GetType() == GeomAbs_Plane) {
            inner_axis = adapt.Plane().Axis().Direction();
        }
        // It seems that orientation is always 'Forward' and we only have to reverse
        // if the underlying plane have opposite normals.
        if (axis.Dot(inner_axis) < 0) {
            wire.Reverse();
        }
        mkFace.Add(wire);
    }
    return validateFace(mkFace.Face());
}

double diagonal(const TopoDS_Wire& wire)
{
    Bnd_Box box;
    if (!wire.IsNull()) {
        BRepBndLib::Add(wire, box);
        box.SetGap(0.0);
    }
    return box.SquareExtent();
}

TopoDS_Shape cheese(Wires wires)
{
    if (wires.empty()) {
        return {};
    }

    // FIXME: Need a safe method to sort wire that the outermost one comes last
    //  Currently it's done with the diagonal lengths of the bounding boxes
    std::sort(wires.begin(), wires.end(), [](const TopoDS_Wire& w1, const TopoDS_Wire& w2) {
        return diagonal(w1) < diagonal(w2);
    });
    std::list<TopoDS_Wire> wire_list;
    wire_list.insert(wire_list.begin(), wires.rbegin(), wires.rend());

    // separate the wires into several independent faces
    std::list<std::list<TopoDS_Wire>> sep_wire_list;
    while (!wire_list.empty()) {
        std::list<TopoDS_Wire> sep_list;
        TopoDS_Wire wire = wire_list.front();
        wire_list.pop_front();
        sep_list.push_back(wire);

        std::list<TopoDS_Wire>::iterator it = wire_list.begin();
        while (it != wire_list.end()) {
            if (isInside(wire, *it)) {
                sep_list.push_back(*it);
                it = wire_list.erase(it);
            }
            else {
                ++it;
            }
        }

        sep_wire_list.push_back(sep_list);
    }

    if (sep_wire_list.size() == 1) {
        return cheese(sep_wire_list.front());
    }
    TopoDS_Compound comp;
    BRep_Builder builder;
    builder.MakeCompound(comp);
    for (auto& it : sep_wire_list) {
        TopoDS_Shape aFace = cheese(it);
        if (!aFace.IsNull()) {
            builder.Add(comp, aFace);
        }
    }
    return TopoDS_Shape(std::move(comp));
}

// ---- Bullseye and Ring ----

struct WireInfo: FaceDriller::Hole
{
    double extent;

    bool operator<(const WireInfo& other) const
    {
        return extent - other.extent > Precision::Confusion();
    }
};

bool contains(const TopoDS_Shape& shape, const TopoDS_Shape& element)
{
    TopTools_IndexedMapOfShape elements;
    TopExp::MapShapes(shape, element.ShapeType(), elements);
    return elements.Contains(element);
}

void bullseye(
    const Wires& wires,
    const Plane& supplied,
    bool ring,
    JoinObserver& observer,
    Shapes& faces,
    std::vector<FaceDriller::JoinedHole>& joined
)
{
    if (wires.empty()) {
        return;
    }

    // validity check
    for (const auto& w : wires) {
        if (!BRep_Tool::IsClosed(w)) {
            throw Standard_DomainError("Wire is not closed.");
        }
    }

    // find plane (at the same time, test that all wires are on the same plane)
    gp_Pln plane;
    if (supplied) {
        plane = *supplied;
    }
    else {
        BRep_Builder builder;
        TopoDS_Compound comp;
        builder.MakeCompound(comp);
        for (const auto& w : wires) {
            builder.Add(comp, BRepBuilderAPI_Copy(w).Shape());
        }
        BRepLib_FindSurface planeFinder(comp, -1, /*OnlyPlane=*/Standard_True);
        if (!planeFinder.Found()) {
            throw Standard_DomainError("Wires are not coplanar");
        }
        plane = GeomAdaptor_Surface(planeFinder.Surface()).Plane();
    }

    std::vector<WireInfo> wireInfos;
    for (const auto& w : wires) {
        Bnd_Box box;
        BRepBndLib::AddOptimal(w, box, Standard_False);
        if (box.IsVoid()) {
            continue;
        }
        wireInfos.push_back({{w, box}, box.SquareExtent()});
    }

    // Sort wires by length of diagonal of bounding box.
    std::stable_sort(wireInfos.begin(), wireInfos.end());

    for (int i = 0; i < (ring ? 2 : 1); ++i) {
        // add wires one by one to current set of faces.
        std::vector<FaceDriller> drillers;
        for (auto it = wireInfos.begin(); it != wireInfos.end();) {

            // test if this wire is on any of existing faces (if yes, it's a hole;
            //  if no, it's a beginning of a new face).
            FaceDriller* foundFace = nullptr;
            bool hitted = false;
            for (auto rit = drillers.rbegin(); rit != drillers.rend(); ++rit) {
                switch (rit->hitTest(it->wire)) {
                    case FaceDriller::HitTest::Hit:
                        foundFace = &*rit;
                        hitted = true;
                        break;
                    case FaceDriller::HitTest::HitOuter:
                        // Shape in outer wire but not on face, which means it is
                        // within a hole. So it's a hit and we shall make a new face
                        // with the wire.
                        hitted = true;
                        break;
                    default:
                        break;
                }
            }

            if (foundFace) {
                // wire is on a face.
                if (ring) {
                    foundFace->addHole(*it, observer, joined);
                }
                else {
                    foundFace->addHole(it->wire);
                }
            }
            else {
                // wire is not on a face. Start a new face.
                drillers.emplace_back(plane, it->wire);
            }

            if (i == 0 && ring && !hitted) {
                // Discard the outer-most wire, and retry so that the previous hole (and
                // nested hole) wires can become outer wire for new faces.
                it = wireInfos.erase(it);
            }
            else {
                ++it;
            }
        }

        // and we are done!
        for (const auto& driller : drillers) {
            faces.push_back(driller.Face());
        }
    }
}

// ---- BuildFace and Unified ----

class Splitter
{
public:
    Splitter(const Wires& wires, const Plane& supplied, JoinObserver& observer, std::vector<SurfaceStep>& steps)
        : wires(wires)
        , supplied(supplied)
        , observer(observer)
        , steps(steps)
    {}

    void buildFaces(Shapes& result)
    {
        auto edges = collectEdgesFromWires();
        if (edges.IsEmpty()) {
            return;
        }
        if (!findPlane(edges)) {
            observer.log("FaceMakerBuildFace: cannot determine plane from edges");
            return;
        }
        for (const auto& face : boundedFaces(edges)) {
            result.push_back(face);
        }
    }

    void unifiedFaces(Shapes& result);

private:
    // Split self-intersecting edges (e.g., figure-8 BSplines) at their crossing
    // points.  BuilderAlgo only finds inter-edge intersections, so a single edge
    // that crosses itself must be handled here.
    // The step records original -> fragments, so that the element names can follow it.
    TopTools_ListOfShape splitSelfIntersecting(const TopTools_ListOfShape& edges);
    TopTools_ListOfShape splitAtIntersections(const TopTools_ListOfShape& edges);
    std::vector<TopoDS_Face> collectBoundedFaces(const TopTools_ListOfShape& edges);

    std::vector<TopoDS_Face> boundedFaces(const TopTools_ListOfShape& edges)
    {
        return collectBoundedFaces(splitAtIntersections(splitSelfIntersecting(edges)));
    }

    TopTools_ListOfShape collectEdgesFromWires() const
    {
        TopTools_ListOfShape edges;
        for (const TopoDS_Wire& w : wires) {
            for (TopExp_Explorer exp(w, TopAbs_EDGE); exp.More(); exp.Next()) {
                edges.Append(exp.Current());
            }
        }
        return edges;
    }

    bool findPlane(const TopTools_ListOfShape& edges)
    {
        if (supplied) {
            plane = *supplied;
            return true;
        }
        // Copy edges to strip cached surface info that can mislead FindSurface.
        BRep_Builder builder;
        TopoDS_Compound comp;
        builder.MakeCompound(comp);
        for (const auto& edge : edges) {
            builder.Add(comp, BRepBuilderAPI_Copy(edge).Shape());
        }
        BRepLib_FindSurface planeFinder(comp, -1, Standard_True);
        if (!planeFinder.Found()) {
            return false;
        }
        plane = GeomAdaptor_Surface(planeFinder.Surface()).Plane();
        return true;
    }

    const Wires& wires;
    const Plane& supplied;
    JoinObserver& observer;
    std::vector<SurfaceStep>& steps;
    gp_Pln plane;
};

TopTools_ListOfShape Splitter::splitSelfIntersecting(const TopTools_ListOfShape& edges)
{
    const Standard_Real tol = Precision::Confusion();
    TopTools_ListOfShape result;
    Handle(BRepTools_History) history;

    for (const auto& shape : edges) {
        const TopoDS_Edge& edge = TopoDS::Edge(shape);
        try {
            Standard_Real first {}, last {};
            Handle(Geom_Curve) curve = BRep_Tool::Curve(edge, first, last);
            if (curve.IsNull() || curve->IsKind(STANDARD_TYPE(Geom_Line))
                || curve->IsKind(STANDARD_TYPE(Geom_Conic))) {
                result.Append(edge);
                continue;
            }
            Handle(Geom2d_Curve) curve2d = GeomAPI::To2d(curve, plane);
            if (curve2d.IsNull()) {
                result.Append(edge);
                continue;
            }
            Geom2dAPI_InterCurveCurve selfInt(curve2d, tol);
            if (selfInt.NbPoints() == 0) {
                result.Append(edge);
                continue;
            }
            std::vector<Standard_Real> params;
            for (int i = 1; i <= selfInt.NbPoints(); i++) {
                Geom2dAPI_ProjectPointOnCurve proj(selfInt.Point(i), curve2d, first, last);
                for (int j = 1; j <= proj.NbPoints(); j++) {
                    Standard_Real p = proj.Parameter(j);
                    if (p - first > tol && last - p > tol) {
                        params.push_back(p);
                    }
                }
            }
            if (params.empty()) {
                result.Append(edge);
                continue;
            }
            std::sort(params.begin(), params.end());
            params.erase(
                std::unique(
                    params.begin(),
                    params.end(),
                    [tol](double a, double b) { return b - a < tol; }
                ),
                params.end()
            );
            Standard_Real prev = first;
            TopTools_ListOfShape fragments;
            for (Standard_Real p : params) {
                if (p - prev > tol) {
                    BRepBuilderAPI_MakeEdge me(curve, prev, p);
                    if (me.IsDone()) {
                        fragments.Append(me.Edge());
                    }
                    prev = p;
                }
            }
            if (last - prev > tol) {
                BRepBuilderAPI_MakeEdge me(curve, prev, last);
                if (me.IsDone()) {
                    fragments.Append(me.Edge());
                }
            }
            if (fragments.Size() > 0) {
                if (history.IsNull()) {
                    history = new BRepTools_History();
                }
                for (const auto& fragment : fragments) {
                    history->AddModified(edge, fragment);
                    result.Append(fragment);
                }
            }
            else {
                result.Append(edge);
            }
        }
        catch (const Standard_Failure& e) {
            observer.log(std::string("splitSelfIntersecting: ") + failureText(e));
            result.Append(edge);
        }
        catch (...) {
            observer.warn("splitSelfIntersecting: unknown exception");
            result.Append(edge);
        }
    }
    if (!history.IsNull()) {
        BRep_Builder builder;
        TopoDS_Compound compound;
        builder.MakeCompound(compound);
        for (const auto& edge : result) {
            builder.Add(compound, edge);
        }
        steps.push_back({compound, historyRows(*history, {edges.begin(), edges.end()})});
    }
    return result;
}

TopTools_ListOfShape Splitter::splitAtIntersections(const TopTools_ListOfShape& edges)
{
    if (edges.Size() <= 1) {
        steps.clear();
        return edges;
    }
    BRepAlgoAPI_BuilderAlgo splitter;
    splitter.SetArguments(edges);
    splitter.SetRunParallel(true);
    splitter.SetNonDestructive(Standard_True);
    splitter.Build();
    if (!splitter.IsDone()) {
        observer.warn("FaceMakerBuildFace: failed to split edges at intersections");
        steps.clear();
        return edges;
    }
    steps.push_back({splitter.Shape(), makerRows(splitter, {edges.begin(), edges.end()})});
    TopTools_ListOfShape result;
    for (TopExp_Explorer exp(splitter.Shape(), TopAbs_EDGE); exp.More(); exp.Next()) {
        result.Append(exp.Current());
    }
    return result;
}

std::vector<TopoDS_Face> Splitter::collectBoundedFaces(const TopTools_ListOfShape& edges)
{
    std::vector<TopoDS_Face> faces;
    if (edges.IsEmpty()) {
        return faces;
    }

    // Build base face larger than all geometry so BuilderFace can
    // distinguish bounded regions from the unbounded exterior.
    Bnd_Box geomBox;
    for (const auto& edge : edges) {
        BRepBndLib::Add(edge, geomBox);
    }
    const Standard_Real aMax = std::max(1.0e8, 10.0 * std::sqrt(geomBox.SquareExtent()));
    TopoDS_Face baseFace = BRepBuilderAPI_MakeFace(plane, -aMax, aMax, -aMax, aMax).Face();
    // BuilderFace requires FORWARD orientation on the base face
    baseFace.Orientation(TopAbs_FORWARD);

    TopTools_ListOfShape faceEdges;
    for (const auto& edge : edges) {
        faceEdges.Append(edge.Oriented(TopAbs_FORWARD));
        faceEdges.Append(edge.Oriented(TopAbs_REVERSED));
    }
    BRepLib::BuildPCurveForEdgesOnPlane(faceEdges, baseFace);

    // SetAvoidInternalShapes prevents dangling edges from becoming
    // internal wires that create degenerate geometry when extruded.
    BOPAlgo_BuilderFace faceBuilder;
    faceBuilder.SetFace(baseFace);
    faceBuilder.SetShapes(faceEdges);
    faceBuilder.SetAvoidInternalShapes(Standard_True);
    faceBuilder.Perform();
    if (faceBuilder.HasErrors()) {
        observer.warn("FaceMakerBuildFace: BOPAlgo_BuilderFace failed");
        return faces;
    }

    const double outerThreshold = aMax * aMax;
    for (const auto& area : faceBuilder.Areas()) {
        Bnd_Box box;
        BRepBndLib::Add(area, box);
        if (box.SquareExtent() > outerThreshold) {
            continue;
        }
        GProp_GProps props;
        BRepGProp::SurfaceProperties(area, props);
        if (props.Mass() < Precision::Confusion()) {
            continue;
        }
        faces.push_back(TopoDS::Face(area));
    }
    return faces;
}

TopoDS_Face makeFaceFromWire(const TopoDS_Wire& w, const gp_Pln& plane)
{
    if (!BRep_Tool::IsClosed(w)) {
        return {};
    }
    BRepBuilderAPI_MakeFace mf(plane, w);
    return mf.IsDone() ? mf.Face() : TopoDS_Face();
}

double shapeArea(const TopoDS_Shape& s)
{
    GProp_GProps props;
    BRepGProp::SurfaceProperties(s, props);
    return props.Mass();
}

int findRoot(std::vector<int>& parent, int i)
{
    while (parent[i] != i) {
        parent[i] = parent[parent[i]];
        i = parent[i];
    }
    return i;
}

// Detect partially overlapping wire groups using union-find.
// Returns a group ID per wire AND the per-wire faces built along the way
// (null for non-closed wires), so callers can reuse them.
// Wires that partially overlap share a group; full containment (hole-in-outer)
// is NOT grouped — even-odd handles that.
struct OverlapResult
{
    std::vector<int> groups;
    std::vector<TopoDS_Face> wireFaces;
};

OverlapResult findOverlapGroups(const std::vector<TopoDS_Wire>& wires, const gp_Pln& plane)
{
    int n = static_cast<int>(wires.size());
    OverlapResult out;
    out.groups.resize(n);
    out.wireFaces.resize(n);
    std::iota(out.groups.begin(), out.groups.end(), 0);

    std::vector<Bnd_Box> boxes(n);
    std::vector<double> areas(n, 0.0);

    int closedCount = 0;
    for (int i = 0; i < n; ++i) {
        if (!BRep_Tool::IsClosed(wires[i])) {
            continue;
        }
        out.wireFaces[i] = makeFaceFromWire(wires[i], plane);
        if (!out.wireFaces[i].IsNull()) {
            BRepBndLib::AddOptimal(wires[i], boxes[i], Standard_False);
            areas[i] = shapeArea(out.wireFaces[i]);
            ++closedCount;
        }
    }
    if (closedCount < 2) {
        return out;
    }

    const double tol = Precision::Confusion();
    for (int i = 0; i < n; ++i) {
        if (out.wireFaces[i].IsNull()) {
            continue;
        }
        for (int j = i + 1; j < n; ++j) {
            if (out.wireFaces[j].IsNull() || boxes[i].IsOut(boxes[j])) {
                continue;
            }
            BRepAlgoAPI_Common common(out.wireFaces[i], out.wireFaces[j]);
            if (!common.IsDone() || common.Shape().IsNull()) {
                continue;
            }
            double ca = shapeArea(common.Shape());
            // Partial overlap only — exclude full containment
            if (ca > tol && ca < areas[i] - tol && ca < areas[j] - tol) {
                out.groups[findRoot(out.groups, i)] = findRoot(out.groups, j);
            }
        }
    }
    // Flatten
    for (int i = 0; i < n; ++i) {
        out.groups[i] = findRoot(out.groups, i);
    }
    return out;
}

TopoDS_Face fillNonPlanar(const TopoDS_Wire& wire, JoinObserver& observer)
{
    try {
        BRepFill_Filling filler;
        for (TopExp_Explorer ex(wire, TopAbs_EDGE); ex.More(); ex.Next()) {
            filler.Add(TopoDS::Edge(ex.Current()), GeomAbs_C0);
        }
        filler.Build();
        if (filler.IsDone()) {
            return filler.Face();
        }
    }
    catch (const Standard_Failure& e) {
        observer.log(std::string("fillNonPlanar: ") + failureText(e));
    }
    return {};
}

void Splitter::unifiedFaces(Shapes& result)
{
    if (wires.empty()) {
        return;
    }

    const auto edges = collectEdgesFromWires();
    if (findPlane(edges)) {
        const auto allFaces = boundedFaces(edges);
        if (allFaces.empty()) {
            return;
        }

        // Overlap-group-aware even-odd classification.
        // Count containment per overlap group (not per wire) so that
        // partially overlapping wires act as a union outline while
        // fully nested wires still create holes via even-odd.
        OverlapResult overlap = findOverlapGroups(wires, plane);
        const auto& groups = overlap.groups;
        const auto& wireFaces = overlap.wireFaces;

        Handle(IntTools_Context) ctx = new IntTools_Context();
        for (const auto& face : allFaces) {
            gp_Pnt pt;
            gp_Pnt2d pt2d;
            if (BOPTools_AlgoTools3D::PointInFace(face, pt, pt2d, ctx) != 0) {
                result.push_back(face);
                continue;
            }

            // Count how many overlap groups contain this point.
            // A group "contains" the point if ANY wire in the group does.
            std::set<int> containingGroups;
            for (size_t i = 0; i < wireFaces.size(); ++i) {
                if (!wireFaces[i].IsNull()
                    && ctx->IsPointInFace(pt, wireFaces[i], Precision::Confusion())) {
                    containingGroups.insert(groups[i]);
                }
            }

            int groupCount = static_cast<int>(containingGroups.size());
            if (groupCount == 0 || groupCount % 2 == 1) {
                result.push_back(face);
            }
        }
        return;
    }

    // Non-planar fallback: try BRepBuilderAPI_MakeFace per wire,
    // then BRepFill_Filling for closed wires.
    for (const auto& w : wires) {
        BRepBuilderAPI_MakeFace mf(w);
        TopoDS_Face face = mf.IsDone() ? mf.Face() : TopoDS_Face();
        if (face.IsNull() && BRep_Tool::IsClosed(w)) {
            face = fillNonPlanar(w, observer);
        }
        if (!face.IsNull() && shapeArea(face) > Precision::Confusion()) {
            result.push_back(face);
        }
    }
}
}  // namespace

TopoDS_Face validateFace(const TopoDS_Face& face)
{
    BRepCheck_Analyzer aChecker(face);
    if (!aChecker.IsValid()) {
        TopoDS_Wire outerwire = ShapeAnalysis::OuterWire(face);
        TopTools_IndexedMapOfShape myMap;
        myMap.Add(outerwire);

        TopExp_Explorer xp(face, TopAbs_WIRE);
        ShapeFix_Wire fix;
        fix.SetFace(face);
        fix.Load(outerwire);
        fix.Perform();
        BRepBuilderAPI_MakeFace mkFace(fix.WireAPIMake());
        while (xp.More()) {
            if (!myMap.Contains(xp.Current())) {
                fix.Load(TopoDS::Wire(xp.Current()));
                fix.Perform();
                mkFace.Add(fix.WireAPIMake());
            }
            xp.Next();
        }

        aChecker.Init(mkFace.Face());
        if (!aChecker.IsValid()) {
            ShapeFix_Shape fix(mkFace.Face());
            fix.SetPrecision(Precision::Confusion());
            fix.SetMaxTolerance(Precision::Confusion());
            fix.SetMaxTolerance(Precision::Confusion());
            fix.Perform();
            fix.FixWireTool()->Perform();
            fix.FixFaceTool()->Perform();
            TopoDS_Face fixedFace = TopoDS::Face(fix.Shape());
            aChecker.Init(fixedFace);
            if (!aChecker.IsValid()) {
                throw Standard_Failure("Failed to validate broken face");
            }
            return fixedFace;
        }
        return mkFace.Face();
    }

    return face;
}

bool isInside(const TopoDS_Wire& wire1, const TopoDS_Wire& wire2)
{
    Bnd_Box box1;
    BRepBndLib::Add(wire1, box1);
    box1.SetGap(0.0);

    Bnd_Box box2;
    BRepBndLib::Add(wire2, box2);
    box2.SetGap(0.0);

    if (box1.IsOut(box2)) {
        return false;
    }

    double prec = Precision::Confusion();

    BRepBuilderAPI_MakeFace mkFace(wire1);
    if (!mkFace.IsDone()) {
        throw Standard_Failure("Failed to create a face from wire in sketch");
    }
    TopoDS_Face face = validateFace(mkFace.Face());
    BRepAdaptor_Surface adapt(face);
    IntTools_FClass2d class2d(face, prec);
    Handle(Geom_Surface) surf = new Geom_Plane(adapt.Plane());
    ShapeAnalysis_Surface as(surf);

    // TODO: We can make a check to see if all points are inside or all outside
    // because otherwise we have some intersections which is not allowed
    TopExp_Explorer xp(wire2, TopAbs_VERTEX);
    if (!xp.More()) {
        return false;
    }
    const gp_Pnt p = BRep_Tool::Pnt(TopoDS::Vertex(xp.Current()));
    return class2d.Perform(as.ValueOfUV(p, prec)) == TopAbs_IN;
}

FaceDriller::FaceDriller(const gp_Pln& plane, TopoDS_Wire outerWire)
    : myPlane(plane)
    , mySurface(new Geom_Plane(plane))
{
    // Ensure correct orientation of the wire.
    if (getWireDirection(myPlane, outerWire) < 0) {
        outerWire.Reverse();
    }

    BRep_Builder builder;
    builder.MakeFace(myFace, mySurface, Precision::Confusion());
    builder.Add(myFace, outerWire);
}

FaceDriller::HitTest FaceDriller::hitTest(const TopoDS_Shape& shape) const
{
    TopTools_IndexedMapOfShape vertices;
    TopExp::MapShapes(shape, TopAbs_VERTEX, vertices);
    const auto& vertex = TopoDS::Vertex(vertices(1));
    if (!myFaceBound.IsNull()) {
        if (contains(myFaceBound, vertex)) {
            return HitTest::HitNone;
        }
        for (const auto& hole : myHoles) {
            if (contains(hole.wire, vertex)) {
                return HitTest::Hit;
            }
        }
    }
    // The holes do not count: without myFaceBound the face has none.
    else if (contains(myFace, vertex)) {
        return HitTest::HitNone;
    }

    double tol = BRep_Tool::Tolerance(vertex);
    auto point = BRep_Tool::Pnt(vertex);
    double u, v;
    GeomAPI_ProjectPointOnSurf(point, mySurface).LowerDistanceParameters(u, v);
    const char* err = "FaceMakerBullseye::FaceDriller::hitTest: result unknown";
    auto hit = HitTest::HitNone;
    if (!myFaceBound.IsNull()) {
        BRepClass_FaceClassifier cl(myFaceBound, gp_Pnt2d(u, v), tol);
        switch (cl.State()) {
            case TopAbs_OUT:
            case TopAbs_ON:
                return HitTest::HitNone;
            case TopAbs_IN:
                hit = HitTest::HitOuter;
                break;
            default:
                throw Standard_DomainError(err);
        }
    }
    BRepClass_FaceClassifier cl(myFace, gp_Pnt2d(u, v), tol);
    TopAbs_State ret = cl.State();
    switch (ret) {
        case TopAbs_IN:
            return HitTest::Hit;
        case TopAbs_ON:
            if (hit == HitTest::HitOuter) {
                // the given point is within the outer wire, but on some other wire
                // of the face, which must be a hole wire, which means that two hole
                // wires have shared vertex (or edge). We can deal with this in the
                // ring maker by merging these holes.
                return HitTest::Hit;
            }
            return HitTest::HitNone;
        case TopAbs_OUT:
            return hit;
        default:
            throw Standard_DomainError(err);
    }
}

void FaceDriller::copyFaceBound(TopoDS_Face& target, const TopoDS_Face& source) const
{
    TopTools_IndexedMapOfShape wires;
    TopExp::MapShapes(source, TopAbs_WIRE, wires);
    target = BRepBuilderAPI_MakeFace(mySurface, TopoDS::Wire(wires(1)));
}

void FaceDriller::addHole(TopoDS_Wire w)
{
    // Ensure correct orientation of the wire.
    if (getWireDirection(myPlane, w) > 0) {  // if wire is CCW..
        w.Reverse();                         //.. we want CW!
    }

    if (myFaceBound.IsNull()) {
        copyFaceBound(myFaceBound, myFace);
    }

    BRep_Builder builder;
    builder.Add(myFace, w);
}

void FaceDriller::addHole(const Hole& hole, JoinObserver& observer, std::vector<JoinedHole>& joined)
{
    if (myFaceBound.IsNull()) {
        copyFaceBound(myFaceBound, myFace);
    }

    const bool intersected = std::ranges::any_of(myHoles, [&](const Hole& other) {
        return !other.bound.IsOut(hole.bound) || !hole.bound.IsOut(other.bound);
    });
    myHoles.push_back(hole);
    TopoDS_Shape wire = hole.wire;

    if (intersected) {
        // Join intersected wires and get their outline
        std::vector<TopoDS_Edge> edges;
        for (const auto& other : myHoles) {
            TopTools_IndexedMapOfShape map;
            TopExp::MapShapes(other.wire, TopAbs_EDGE, map);
            for (const auto& edge : map) {
                edges.push_back(TopoDS::Edge(edge));
            }
        }
        JoinOptions options;
        options.outline = true;
        auto result = joinWires(edges, options, observer);
        // Check if the hole gets merged.
        if (!contains(result.wires, hole.wire)) {
            copyFaceBound(myFace, myFaceBound);
            wire = result.wires;
            joined.push_back({hole.wire, std::move(edges), std::move(result)});
        }
    }

    BRep_Builder builder;
    TopTools_IndexedMapOfShape wires;
    TopExp::MapShapes(wire, TopAbs_WIRE, wires);
    for (const auto& shape : wires) {
        // Ensure correct orientation of the wire.
        const auto& w = TopoDS::Wire(shape);
        if (getWireDirection(myPlane, w) > 0) {               // if wire is CCW..
            builder.Add(myFace, TopoDS::Wire(w.Reversed()));  //.. we want CW!
        }
        else {
            builder.Add(myFace, w);
        }
    }
}

int FaceDriller::getWireDirection(const gp_Pln& plane, const TopoDS_Wire& wire)
{
    // Build a face using the known plane (avoids the expensive BRepLib_FindSurface).
    // Since the plane is supplied, the surface normal is always co-directional with plane.
    BRepBuilderAPI_MakeFace mkFace(plane, wire, /*Inside=*/Standard_True);
    TopoDS_Face tmpFace = mkFace.Face();
    if (tmpFace.IsNull()) {
        throw Standard_Failure("getWireDirection: Failed to create face from wire");
    }

    // CheckInside() (called by the constructor) reverses the wires in the face if the wire
    // was CW — detect this via the wire orientation change.
    TopoDS_Iterator it(tmpFace, /*CumOri=*/Standard_False);
    bool normal_co = it.Value().Orientation() == wire.Orientation();

    return normal_co ? 1 : -1;
}

void makeFaces(const SurfaceCall& call, JoinObserver& observer, SurfaceReply& reply)
{
    Plane plane;
    if (!call.reals.empty()) {
        plane = readPlane(call);
    }
    std::size_t next = call.shapes.size();
    for (int size : call.integers) {
        need(size >= 0 && std::size_t(size) <= next);
        next -= size;
    }
    std::vector<FaceDriller::JoinedHole> joined;
    bool first = true;
    for (int size : call.integers) {
        Wires wires;
        auto& result = reply.results.emplace_back();
        for (const auto end = next + size; next < end; ++next) {
            const auto& shape = call.shapes[next];
            need(!shape.IsNull() && (shape.ShapeType() == TopAbs_WIRE || shape.ShapeType() == TopAbs_FACE));
            if (shape.ShapeType() == TopAbs_WIRE) {
                wires.push_back(TopoDS::Wire(shape));
            }
            else {
                result.push_back(shape);
            }
        }

        // Only the names of the first group use the history.
        std::vector<SurfaceStep> steps;
        std::vector<FaceDriller::JoinedHole> holes;
        switch (call.op) {
            case SurfaceOp::SimpleFaces:
                for (const auto& wire : wires) {
                    result.push_back(BRepBuilderAPI_MakeFace(wire).Shape());
                }
                break;
            case SurfaceOp::CheeseFaces: {
                ShapeExtend_Explorer xp;
                const auto faces = xp.SeqFromCompound(cheese(wires), Standard_True);
                for (int i = 1; i <= faces->Length(); i++) {
                    result.push_back(faces->Value(i));
                }
                break;
            }
            case SurfaceOp::CheeseShape:
                result.push_back(cheese(wires));
                break;
            case SurfaceOp::BuildFaces:
                Splitter(wires, plane, observer, steps).buildFaces(result);
                break;
            case SurfaceOp::UnifiedFaces:
                Splitter(wires, plane, observer, steps).unifiedFaces(result);
                break;
            default:
                bullseye(wires, plane, call.op == SurfaceOp::RingFaces, observer, result, holes);
                break;
        }
        if (first) {
            reply.steps = std::move(steps);
            joined = std::move(holes);
        }
        first = false;
        plane.reset();
    }
    for (const auto& hole : joined) {
        Shapes sources(hole.edges.begin(), hole.edges.end());
        reply.steps.push_back({hole.result.wires, historyRows(*hole.result.history, hole.result.edges)});
        reply.results.push_back(std::move(sources));
        reply.results.push_back(hole.result.edges);
        reply.results.push_back({hole.wire});
    }
}

void fixFaces(const SurfaceCall& call, SurfaceReply& reply)
{
    need(call.shapes.size() == 1 && !call.shapes[0].IsNull());
    ShapeFix_ShapeTolerance tolerance;
    tolerance.LimitTolerance(call.shapes[0], Precision::Confusion(), Precision::Confusion(), TopAbs_SHAPE);
    ShapeFix_Shape fixer(call.shapes[0]);
    fixer.Perform();
    reply.results = {{fixer.Shape()}};
}
}  // namespace Part::Occt
