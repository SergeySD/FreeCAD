// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctProbes.h"

#include <map>
#include <Adaptor3d_Curve.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <ChFi2d_AnaFilletAlgo.hxx>
#include <ChFi2d_ChamferAPI.hxx>
#include <ChFi2d_FilletAPI.hxx>
#include <ChFi2d_FilletAlgo.hxx>
#include <Geom2dAdaptor_Curve.hxx>
#include <Geom2d_Curve.hxx>
#include <GeomAPI.hxx>
#include <GeomAdaptor_Curve.hxx>
#include <GeomLib.hxx>
#include <GeomPlate_BuildPlateSurface.hxx>
#include <GeomPlate_CurveConstraint.hxx>
#include <GeomPlate_MakeApprox.hxx>
#include <GeomPlate_PointConstraint.hxx>
#include <GeomPlate_Surface.hxx>
#include <Geom_Plane.hxx>
#include <HLRBRep_PolyAlgo.hxx>
#include <HLRBRep_PolyHLRToShape.hxx>
#include <Precision.hxx>
#include <ShapeAnalysis_Surface.hxx>
#include <ShapeAnalysis_Wire.hxx>
#include <ShapeAnalysis_WireVertex.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeFix_Edge.hxx>
#include <ShapeFix_EdgeConnect.hxx>
#include <ShapeFix_Face.hxx>
#include <ShapeFix_FaceConnect.hxx>
#include <ShapeFix_FixSmallFace.hxx>
#include <ShapeFix_FixSmallSolid.hxx>
#include <ShapeFix_FreeBounds.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Shell.hxx>
#include <ShapeFix_Solid.hxx>
#include <ShapeFix_SplitCommonVertex.hxx>
#include <ShapeFix_SplitTool.hxx>
#include <ShapeFix_Wire.hxx>
#include <ShapeFix_WireVertex.hxx>
#include <ShapeFix_Wireframe.hxx>
#include <Standard_ConstructionError.hxx>
#include <TopTools_SequenceOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Pln.hxx>

namespace Part::Occt
{
namespace
{
using Args = std::vector<Arg>;

template<class T>
const T& get(const Args& args, std::size_t i)
{
    return std::get<T>(args.at(i));
}

bool flag(const Args& args, std::size_t i)
{
    return get<bool>(args, i);
}

int integer(const Args& args, std::size_t i)
{
    return get<int>(args, i);
}

double number(const Args& args, std::size_t i)
{
    return get<double>(args, i);
}

const TopoDS_Shape& shape(const Args& args, std::size_t i)
{
    return get<TopoDS_Shape>(args, i);
}

const TopoDS_Edge& edge(const Args& args, std::size_t i)
{
    return TopoDS::Edge(shape(args, i));
}

const TopoDS_Face& face(const Args& args, std::size_t i)
{
    return TopoDS::Face(shape(args, i));
}

gp_Pnt point(const Args& args, std::size_t i)
{
    const auto& p = get<Triple>(args, i);
    return {p[0], p[1], p[2]};
}

// A null surface stays null.
Handle(Geom_Surface) surface(const Args& args, std::size_t i)
{
    return shape(args, i).IsNull() ? Handle(Geom_Surface)() : BRep_Tool::Surface(face(args, i));
}

[[noreturn]] void unknown(const std::string& name)
{
    throw Standard_ConstructionError(("Unknown call " + name).c_str());
}

/// Reads all modes of a ShapeFix tool and of its inner tools, or writes them in the same order.
struct Modes
{
    std::vector<double> values;
    bool write = false;
    std::size_t next = 0;

    template<class T>
    void operator()(T& mode)
    {
        if (write) {
            mode = T(values.at(next++));
        }
        else {
            values.push_back(mode);
        }
    }

    void root(ShapeFix_Root& tool)
    {
        double precision = tool.Precision();
        double least = tool.MinTolerance();
        double most = tool.MaxTolerance();
        (*this)(precision);
        (*this)(least);
        (*this)(most);
        if (write) {
            tool.SetPrecision(precision);
            tool.SetMinTolerance(least);
            tool.SetMaxTolerance(most);
        }
    }

    void of(ShapeFix_Wire& tool)
    {
        root(tool);
        (*this)(tool.ModifyTopologyMode());
        (*this)(tool.ModifyGeometryMode());
        (*this)(tool.ModifyRemoveLoopMode());
        (*this)(tool.ClosedWireMode());
        (*this)(tool.PreferencePCurveMode());
        (*this)(tool.FixGapsByRangesMode());
        (*this)(tool.FixReorderMode());
        (*this)(tool.FixSmallMode());
        (*this)(tool.FixConnectedMode());
        (*this)(tool.FixEdgeCurvesMode());
        (*this)(tool.FixDegeneratedMode());
        (*this)(tool.FixSelfIntersectionMode());
        (*this)(tool.FixLackingMode());
        (*this)(tool.FixGaps3dMode());
        (*this)(tool.FixGaps2dMode());
        (*this)(tool.FixReversed2dMode());
        (*this)(tool.FixRemovePCurveMode());
        (*this)(tool.FixAddPCurveMode());
        (*this)(tool.FixRemoveCurve3dMode());
        (*this)(tool.FixAddCurve3dMode());
        (*this)(tool.FixSeamMode());
        (*this)(tool.FixShiftedMode());
        (*this)(tool.FixSameParameterMode());
        (*this)(tool.FixVertexToleranceMode());
        (*this)(tool.FixNotchedEdgesMode());
        (*this)(tool.FixSelfIntersectingEdgeMode());
        (*this)(tool.FixIntersectingEdgesMode());
        (*this)(tool.FixNonAdjacentIntersectingEdgesMode());
        (*this)(tool.FixTailMode());
    }

    void of(ShapeFix_Face& tool)
    {
        root(tool);
        (*this)(tool.FixWireMode());
        (*this)(tool.FixOrientationMode());
        (*this)(tool.FixAddNaturalBoundMode());
        (*this)(tool.FixMissingSeamMode());
        (*this)(tool.FixSmallAreaWireMode());
        (*this)(tool.RemoveSmallAreaFaceMode());
        (*this)(tool.FixIntersectingWiresMode());
        (*this)(tool.FixLoopWiresMode());
        (*this)(tool.FixSplitFaceMode());
        (*this)(tool.AutoCorrectPrecisionMode());
        (*this)(tool.FixPeriodicDegeneratedMode());
        of(*tool.FixWireTool());
    }

    void of(ShapeFix_Shell& tool)
    {
        root(tool);
        (*this)(tool.FixFaceMode());
        (*this)(tool.FixOrientationMode());
        of(*tool.FixFaceTool());
    }

    void of(ShapeFix_Solid& tool)
    {
        root(tool);
        (*this)(tool.FixShellMode());
        (*this)(tool.FixShellOrientationMode());
        (*this)(tool.CreateOpenSolidMode());
        of(*tool.FixShellTool());
    }

    void of(ShapeFix_Shape& tool)
    {
        root(tool);
        (*this)(tool.FixSolidMode());
        (*this)(tool.FixFreeShellMode());
        (*this)(tool.FixFreeFaceMode());
        (*this)(tool.FixFreeWireMode());
        (*this)(tool.FixSameParameterMode());
        (*this)(tool.FixVertexPositionMode());
        (*this)(tool.FixVertexTolMode());
        of(*tool.FixSolidTool());
    }

    void of(ShapeFix_Wireframe& tool)
    {
        root(tool);
        double angle = tool.LimitAngle();
        (*this)(tool.ModeDropSmallEdges());
        (*this)(angle);
        if (write) {
            tool.SetLimitAngle(angle);
        }
    }

    void of(ShapeFix_Root& tool)
    {
        root(tool);
    }
};

// The input of the next action: what the tool holds now.
Args inputs(ShapeFix_Wire& tool)
{
    TopoDS_Shape wire;
    TopoDS_Shape target;
    if (tool.IsLoaded()) {
        wire = tool.WireData()->Wire();
    }
    if (!tool.Analyzer()->Face().IsNull()) {
        target = tool.Analyzer()->Face();
    }
    else if (!tool.Analyzer()->Surface().IsNull()) {
        target = faceFrom(tool.Analyzer()->Surface()->Surface());
    }
    return {wire, target};
}

Args inputs(ShapeFix_Face& tool)
{
    return {tool.Face()};
}

Args inputs(ShapeFix_Shell& tool)
{
    return {tool.Shell()};
}

Args inputs(ShapeFix_Solid& tool)
{
    return {tool.Solid()};
}

Args inputs(ShapeFix_FixSmallSolid&)
{
    return {};
}

template<class Tool>
Args inputs(Tool& tool)
{
    return {tool.Shape()};
}

void load(ShapeFix_Wire& tool, const Args& args)
{
    if (!shape(args, 0).IsNull()) {
        tool.Load(TopoDS::Wire(shape(args, 0)));
    }
    if (!shape(args, 1).IsNull()) {
        tool.SetFace(face(args, 1));
    }
}

void load(ShapeFix_Face& tool, const Args& args)
{
    tool.Init(face(args, 0));
}

void load(ShapeFix_Shell& tool, const Args& args)
{
    tool.Init(TopoDS::Shell(shape(args, 0)));
}

void load(ShapeFix_Solid& tool, const Args& args)
{
    tool.Init(TopoDS::Solid(shape(args, 0)));
}

void load(ShapeFix_Wireframe& tool, const Args& args)
{
    tool.Load(shape(args, 0));
}

void load(ShapeFix_FixSmallSolid&, const Args&)
{}

template<class Tool>
void load(Tool& tool, const Args& args)
{
    tool.Init(shape(args, 0));
}

template<class Tool>
using Actions = std::map<std::string, void (*)(Tool&, const Args&)>;

const Actions<ShapeFix_Wire> wireActions {
    {"tailAngle",
     [](auto& t, const Args& a) {
         t.SetMaxTailAngle(number(a, 0));
     }},
    {"tailWidth",
     [](auto& t, const Args& a) {
         t.SetMaxTailWidth(number(a, 0));
     }},
    {"perform",
     [](auto& t, const Args&) {
         t.Perform();
     }},
    {"wireAPIMake",
     [](auto& t, const Args&) {
         t.WireAPIMake();
     }},
    {"fixReorder",
     [](auto& t, const Args&) {
         t.FixReorder();
     }},
    {"fixSmall",
     [](auto& t, const Args& a) {
         t.FixSmall(flag(a, 0), number(a, 1));
     }},
    {"fixSmallAt",
     [](auto& t, const Args& a) {
         t.FixSmall(integer(a, 0), flag(a, 1), number(a, 2));
     }},
    {"fixConnected",
     [](auto& t, const Args& a) {
         t.FixConnected(number(a, 0));
     }},
    {"fixConnectedAt",
     [](auto& t, const Args& a) {
         t.FixConnected(integer(a, 0), number(a, 1));
     }},
    {"fixEdgeCurves",
     [](auto& t, const Args&) {
         t.FixEdgeCurves();
     }},
    {"fixDegenerated",
     [](auto& t, const Args&) {
         t.FixDegenerated();
     }},
    {"fixDegeneratedAt",
     [](auto& t, const Args& a) {
         t.FixDegenerated(integer(a, 0));
     }},
    {"fixSelfIntersection",
     [](auto& t, const Args&) {
         t.FixSelfIntersection();
     }},
    {"fixLacking",
     [](auto& t, const Args& a) {
         t.FixLacking(flag(a, 0));
     }},
    {"fixLackingAt",
     [](auto& t, const Args& a) {
         t.FixLacking(integer(a, 0), flag(a, 1));
     }},
    {"fixClosed",
     [](auto& t, const Args& a) {
         t.FixClosed(number(a, 0));
     }},
    {"fixGaps3d",
     [](auto& t, const Args&) {
         t.FixGaps3d();
     }},
    {"fixGaps2d",
     [](auto& t, const Args&) {
         t.FixGaps2d();
     }},
    {"fixGap3d",
     [](auto& t, const Args& a) {
         t.FixGap3d(integer(a, 0), flag(a, 1));
     }},
    {"fixGap2d",
     [](auto& t, const Args& a) {
         t.FixGap2d(integer(a, 0), flag(a, 1));
     }},
    {"fixSeam",
     [](auto& t, const Args& a) {
         t.FixSeam(integer(a, 0));
     }},
    {"fixShifted",
     [](auto& t, const Args&) {
         t.FixShifted();
     }},
    {"fixNotchedEdges",
     [](auto& t, const Args&) {
         t.FixNotchedEdges();
     }},
    {"fixTails", [](auto& t, const Args&) {
         t.FixTails();
     }},
};

const Actions<ShapeFix_Face> faceActions {
    {"perform",
     [](auto& t, const Args&) {
         t.Perform();
     }},
    {"add",
     [](auto& t, const Args& a) {
         t.Add(TopoDS::Wire(shape(a, 0)));
     }},
    {"fixOrientation",
     [](auto& t, const Args&) {
         t.FixOrientation();
     }},
    {"fixAddNaturalBound",
     [](auto& t, const Args&) {
         t.FixAddNaturalBound();
     }},
    {"fixMissingSeam",
     [](auto& t, const Args&) {
         t.FixMissingSeam();
     }},
    {"fixSmallAreaWire",
     [](auto& t, const Args& a) {
         t.FixSmallAreaWire(flag(a, 0));
     }},
    {"fixLoopWire",
     [](auto& t, const Args&) {
         TopTools_SequenceOfShape wires;
         t.FixLoopWire(wires);
     }},
    {"fixIntersectingWires",
     [](auto& t, const Args&) {
         t.FixIntersectingWires();
     }},
    {"fixWiresTwoCoincidentEdges",
     [](auto& t, const Args&) {
         t.FixWiresTwoCoincEdges();
     }},
    {"fixPeriodicDegenerated", [](auto& t, const Args&) {
         t.FixPeriodicDegenerated();
     }},
};

const Actions<ShapeFix_Shell> shellActions {
    {"nonManifold",
     [](auto& t, const Args& a) {
         t.SetNonManifoldFlag(flag(a, 0));
     }},
    {"perform",
     [](auto& t, const Args&) {
         t.Perform();
     }},
    {"fixFaceOrientation", [](auto& t, const Args& a) {
         t.FixFaceOrientation(TopoDS::Shell(shape(a, 0)), flag(a, 1), flag(a, 2));
     }},
};

const Actions<ShapeFix_Solid> solidActions {
    {"perform",
     [](auto& t, const Args&) {
         t.Perform();
     }},
    {"solidFromShell", [](auto& t, const Args& a) {
         t.SolidFromShell(TopoDS::Shell(shape(a, 0)));
     }},
};

const Actions<ShapeFix_Shape> shapeActions {
    {"perform", [](auto& t, const Args&) {
         t.Perform();
     }},
};

const Actions<ShapeFix_Wireframe> wireframeActions {
    {"fixWireGaps",
     [](auto& t, const Args&) {
         t.FixWireGaps();
     }},
    {"fixSmallEdges", [](auto& t, const Args&) {
         t.FixSmallEdges();
     }},
};

const Actions<ShapeFix_SplitCommonVertex> commonVertexActions {
    {"perform", [](auto& t, const Args&) {
         t.Perform();
     }},
};

const Actions<ShapeFix_FixSmallFace> smallFaceActions {
    {"perform",
     [](auto& t, const Args&) {
         t.Perform();
     }},
    {"fixSpotFace",
     [](auto& t, const Args&) {
         t.FixSpotFace();
     }},
    {"replaceVerticesInCaseOfSpot",
     [](auto& t, const Args& a) {
         TopoDS_Face copy = face(a, 0);
         t.ReplaceVerticesInCaseOfSpot(copy, 0.0);
     }},
    {"removeFacesInCaseOfSpot",
     [](auto& t, const Args& a) {
         t.RemoveFacesInCaseOfSpot(face(a, 0));
     }},
    {"fixStripFace",
     [](auto& t, const Args& a) {
         t.FixStripFace(flag(a, 0));
     }},
    {"removeFacesInCaseOfStrip",
     [](auto& t, const Args& a) {
         t.RemoveFacesInCaseOfStrip(face(a, 0));
     }},
    {"fixSplitFace",
     [](auto& t, const Args& a) {
         t.FixSplitFace(shape(a, 0));
     }},
    {"fixFace",
     [](auto& t, const Args& a) {
         t.FixFace(face(a, 0));
     }},
    {"fixShape", [](auto& t, const Args&) {
         t.FixShape();
     }},
};

const Actions<ShapeFix_FixSmallSolid> smallSolidActions {
    {"fixMode",
     [](auto& t, const Args& a) {
         t.SetFixMode(integer(a, 0));
     }},
    {"volume",
     [](auto& t, const Args& a) {
         t.SetVolumeThreshold(number(a, 0));
     }},
    {"widthFactor",
     [](auto& t, const Args& a) {
         t.SetWidthFactorThreshold(number(a, 0));
     }},
    {"remove",
     [](auto& t, const Args& a) {
         t.Remove(shape(a, 0), new ShapeBuild_ReShape);
     }},
    {"merge", [](auto& t, const Args& a) {
         t.Merge(shape(a, 0), new ShapeBuild_ReShape);
     }},
};

// These tools have no modes. The recorded calls are their whole state.
const Actions<ShapeFix_Edge> edgeActions {
    {"fixRemovePCurve",
     [](auto& t, const Args& a) {
         t.FixRemovePCurve(edge(a, 0), face(a, 1));
     }},
    {"fixRemoveCurve3d",
     [](auto& t, const Args& a) {
         t.FixRemoveCurve3d(edge(a, 0));
     }},
    {"fixAddPCurve",
     [](auto& t, const Args& a) {
         t.FixAddPCurve(edge(a, 0), face(a, 1), flag(a, 2), number(a, 3));
     }},
    {"fixAddCurve3d",
     [](auto& t, const Args& a) {
         t.FixAddCurve3d(edge(a, 0));
     }},
    {"fixVertexTolerance",
     [](auto& t, const Args& a) {
         t.FixVertexTolerance(edge(a, 0));
     }},
    {"fixVertexToleranceOn",
     [](auto& t, const Args& a) {
         t.FixVertexTolerance(edge(a, 0), face(a, 1));
     }},
    {"fixReversed2d",
     [](auto& t, const Args& a) {
         t.FixReversed2d(edge(a, 0), face(a, 1));
     }},
    {"fixSameParameter",
     [](auto& t, const Args& a) {
         t.FixSameParameter(edge(a, 0), number(a, 1));
     }},
    {"fixSameParameterOn", [](auto& t, const Args& a) {
         t.FixSameParameter(edge(a, 0), face(a, 1), number(a, 2));
     }},
};

const Actions<ShapeFix_EdgeConnect> edgeConnectActions {
    {"add",
     [](auto& t, const Args& a) {
         t.Add(shape(a, 0));
     }},
    {"addEdges",
     [](auto& t, const Args& a) {
         t.Add(edge(a, 0), edge(a, 1));
     }},
    {"build", [](auto& t, const Args&) {
         t.Build();
     }},
};

const Actions<ShapeFix_FaceConnect> faceConnectActions {
    {"add",
     [](auto& t, const Args& a) {
         t.Add(face(a, 0), face(a, 1));
     }},
    {"build", [](auto& t, const Args& a) {
         t.Build(TopoDS::Shell(shape(a, 0)), number(a, 1), number(a, 2));
     }},
};

const Actions<ShapeFix_ShapeTolerance> toleranceActions {
    {"limitTolerance",
     [](auto& t, const Args& a) {
         t.LimitTolerance(shape(a, 0), number(a, 1), number(a, 2), TopAbs_ShapeEnum(integer(a, 3)));
     }},
    {"setTolerance", [](auto& t, const Args& a) {
         t.SetTolerance(shape(a, 0), number(a, 1), TopAbs_ShapeEnum(integer(a, 2)));
     }},
};

const Actions<ShapeFix_WireVertex> wireVertexActions {
    {"init",
     [](auto& t, const Args& a) {
         t.Init(TopoDS::Wire(shape(a, 0)), number(a, 1));
     }},
    {"fixSame",
     [](auto& t, const Args&) {
         t.FixSame();
     }},
    {"fix", [](auto& t, const Args&) {
         t.Fix();
     }},
};

const Actions<ShapeFix_SplitTool> splitActions {
    {"splitEdge",
     [](auto& t, const Args& a) {
         TopoDS_Edge first;
         TopoDS_Edge second;
         t.SplitEdge(
             edge(a, 0),
             number(a, 1),
             TopoDS::Vertex(shape(a, 2)),
             face(a, 3),
             first,
             second,
             number(a, 4),
             number(a, 5)
         );
     }},
    {"splitEdgeRange",
     [](auto& t, const Args& a) {
         TopoDS_Edge first;
         TopoDS_Edge second;
         t.SplitEdge(
             edge(a, 0),
             number(a, 1),
             number(a, 2),
             TopoDS::Vertex(shape(a, 3)),
             face(a, 4),
             first,
             second,
             number(a, 5),
             number(a, 6)
         );
     }},
    {"cutEdge", [](auto& t, const Args& a) {
         bool cutLine = false;
         t.CutEdge(edge(a, 0), number(a, 1), number(a, 2), face(a, 3), cutLine);
     }},
};

// The constructor computes.
const Actions<ShapeFix_FreeBounds> freeBoundsActions {
    {"sew",
     [](auto& t, const Args& a) {
         t = ShapeFix_FreeBounds(shape(a, 0), number(a, 1), number(a, 2), flag(a, 3), flag(a, 4));
     }},
    {"connect", [](auto& t, const Args& a) {
         t = ShapeFix_FreeBounds(shape(a, 0), number(a, 1), flag(a, 2), flag(a, 3));
     }},
};

template<class Tool>
void act(Tool& tool, const Actions<Tool>& actions, const Calls& calls)
{
    for (const auto& [name, args] : calls) {
        actions.at(name)(tool, args);
    }
}

template<class Tool, const Actions<Tool>& actions>
void replaySimple(const Calls& calls)
{
    Tool tool;
    act(tool, actions, calls);
}

template<class Tool>
Calls describe(Tool& tool)
{
    Modes modes;
    modes.of(tool);
    return {{"inputs", inputs(tool)}, {"modes", Args(modes.values.begin(), modes.values.end())}};
}

template<class Tool, const Actions<Tool>& actions>
void replayTool(const Calls& calls)
{
    Handle(Tool) tool = new Tool;
    const auto& given = calls.at(0).args;
    if (!given.empty() && (given.size() > 1 || !shape(given, 0).IsNull())) {
        load(*tool, given);
    }
    Modes modes {{}, true};
    for (const auto& value : calls.at(1).args) {
        modes.values.push_back(std::get<double>(value));
    }
    modes.of(*tool);
    act(*tool, actions, {calls.begin() + 2, calls.end()});
}

struct Fixer
{
    void (*replay)(const Calls&);
    /// Only for the tools with modes.
    Calls (*describe)(ShapeFix_Root&) = nullptr;
};

template<class Tool, const Actions<Tool>& actions>
Fixer withModes()
{
    return {replayTool<Tool, actions>, [](ShapeFix_Root& tool) {
                return describe(static_cast<Tool&>(tool));
            }};
}

const std::map<std::string, Fixer>& fixers()
{
    static const std::map<std::string, Fixer> all {
        {"ShapeFix_Wire", withModes<ShapeFix_Wire, wireActions>()},
        {"ShapeFix_Face", withModes<ShapeFix_Face, faceActions>()},
        {"ShapeFix_Shell", withModes<ShapeFix_Shell, shellActions>()},
        {"ShapeFix_Solid", withModes<ShapeFix_Solid, solidActions>()},
        {"ShapeFix_Shape", withModes<ShapeFix_Shape, shapeActions>()},
        {"ShapeFix_Wireframe", withModes<ShapeFix_Wireframe, wireframeActions>()},
        {"ShapeFix_SplitCommonVertex", withModes<ShapeFix_SplitCommonVertex, commonVertexActions>()},
        {"ShapeFix_FixSmallFace", withModes<ShapeFix_FixSmallFace, smallFaceActions>()},
        {"ShapeFix_FixSmallSolid", withModes<ShapeFix_FixSmallSolid, smallSolidActions>()},
        {"ShapeFix_Edge", {replaySimple<ShapeFix_Edge, edgeActions>}},
        {"ShapeFix_EdgeConnect", {replaySimple<ShapeFix_EdgeConnect, edgeConnectActions>}},
        {"ShapeFix_FaceConnect", {replaySimple<ShapeFix_FaceConnect, faceConnectActions>}},
        {"ShapeFix_ShapeTolerance", {replaySimple<ShapeFix_ShapeTolerance, toleranceActions>}},
        {"ShapeFix_WireVertex", {replaySimple<ShapeFix_WireVertex, wireVertexActions>}},
        {"ShapeFix_SplitTool", {replaySimple<ShapeFix_SplitTool, splitActions>}},
        {"ShapeFix_FreeBounds", {replaySimple<ShapeFix_FreeBounds, freeBoundsActions>}},
    };
    return all;
}

gp_Pln planeOf(const Args& args, std::size_t i)
{
    return Handle(Geom_Plane)::DownCast(surface(args, i))->Pln();
}

// The inputs are one wire or two edges, and the plane for the fillets.
template<class Algo>
void init2d(Algo& algo, const Args& args)
{
    if constexpr (std::is_same_v<Algo, ChFi2d_ChamferAPI>) {
        if (args.size() == 1) {
            algo.Init(TopoDS::Wire(shape(args, 0)));
        }
        else {
            algo.Init(edge(args, 0), edge(args, 1));
        }
    }
    else if (args.size() == 2) {
        algo.Init(TopoDS::Wire(shape(args, 0)), planeOf(args, 1));
    }
    else {
        algo.Init(edge(args, 0), edge(args, 1), planeOf(args, 2));
    }
}

template<class Algo>
Reply replay2d(const Calls& calls)
{
    Algo algo;
    Reply reply;
    for (const auto& [name, args] : calls) {
        reply = {};
        if (name == "init") {
            init2d(algo, args);
        }
        else if (name == "perform") {
            if constexpr (std::is_same_v<Algo, ChFi2d_ChamferAPI>) {
                reply.counts = {algo.Perform()};
            }
            else {
                reply.counts = {algo.Perform(number(args, 0))};
            }
        }
        else if (name == "result") {
            TopoDS_Edge first;
            TopoDS_Edge second;
            TopoDS_Edge made;
            if constexpr (std::is_same_v<Algo, ChFi2d_ChamferAPI>) {
                made = algo.Result(first, second, number(args, 0), number(args, 1));
            }
            else if constexpr (std::is_same_v<Algo, ChFi2d_AnaFilletAlgo>) {
                made = algo.Result(first, second);
            }
            else {
                made = algo.Result(point(args, 0), first, second, integer(args, 1));
            }
            reply.shapes = {made, first, second};
        }
        else if constexpr (std::is_same_v<Algo, ChFi2d_FilletAlgo>
                           || std::is_same_v<Algo, ChFi2d_FilletAPI>) {
            if (name != "numberOfResults") {
                unknown(name);
            }
            reply.counts = {algo.NbResults(point(args, 0))};
        }
        else {
            unknown(name);
        }
    }
    return reply;
}

Handle(Geom2d_Curve) flatCurve(const Args& args, std::size_t i)
{
    double first = 0;
    double last = 0;
    return GeomAPI::To2d(BRep_Tool::Curve(edge(args, i), first, last), gp_Pln());
}

Handle(GeomPlate_CurveConstraint) curveConstraint(const Args& args)
{
    double first = 0;
    double last = 0;
    const auto curve = BRep_Tool::Curve(edge(args, 0), first, last);
    Handle(GeomPlate_CurveConstraint) constraint = new GeomPlate_CurveConstraint(
        new GeomAdaptor_Curve(curve, number(args, 1), number(args, 2)),
        integer(args, 3),
        integer(args, 4),
        number(args, 5),
        number(args, 6),
        number(args, 7)
    );
    if (!shape(args, 8).IsNull()) {
        constraint->SetCurve2dOnSurf(flatCurve(args, 8));
    }
    if (!shape(args, 9).IsNull()) {
        const Handle(Geom2dAdaptor_Curve) flat
            = new Geom2dAdaptor_Curve(flatCurve(args, 9), number(args, 10), number(args, 11));
        constraint->SetProjectedCurve(flat, Precision::Confusion(), Precision::Confusion());
    }
    return constraint;
}
}  // namespace

TopoDS_Shape faceFrom(const Handle(Geom_Surface) & surface, const TopLoc_Location& location)
{
    TopoDS_Face result;
    if (!surface.IsNull()) {
        BRep_Builder().MakeFace(result, surface, location, Precision::Confusion());
    }
    return result;
}

TopoDS_Shape edgeFrom(const Handle(Geom_Curve) & curve)
{
    TopoDS_Edge edge;
    if (!curve.IsNull()) {
        BRep_Builder().MakeEdge(edge, curve, Precision::Confusion());
    }
    return edge;
}

Calls describeTool(ShapeFix_Root& tool)
{
    return fixers().at(tool.DynamicType()->Name()).describe(tool);
}

Call pointConstraint(const GeomPlate_PointConstraint& constraint)
{
    gp_Pnt p;
    constraint.D0(p);
    return {"point", {Triple {p.X(), p.Y(), p.Z()}, constraint.Order(), constraint.G0Criterion()}};
}

Call curveConstraint(const GeomPlate_CurveConstraint& constraint)
{
    const auto curve = Handle(GeomAdaptor_Curve)::DownCast(constraint.Curve3d());
    const auto flatEdge = [](const Handle(Geom2d_Curve) & flat) {
        return flat.IsNull() ? TopoDS_Shape() : edgeFrom(GeomLib::To3d(gp_Ax2(), flat));
    };
    // OCCT gives and uses the angle and curvature criteria only for a curve on a surface.
    constexpr double angle = 0.01;
    constexpr double curvature = 0.1;
    const double first = constraint.FirstParameter();
    Args args {
        edgeFrom(curve.IsNull() ? Handle(Geom_Curve)() : curve->Curve()),
        first,
        constraint.LastParameter(),
        constraint.Order(),
        constraint.NbPoints(),
        constraint.G0Criterion(first),
        angle,
        curvature,
        flatEdge(constraint.Curve2dOnSurf()),
    };
    const auto projected = Handle(Geom2dAdaptor_Curve)::DownCast(constraint.ProjectedCurve());
    args.push_back(projected.IsNull() ? TopoDS_Shape() : flatEdge(projected->Curve()));
    args.push_back(projected.IsNull() ? 0.0 : projected->FirstParameter());
    args.push_back(projected.IsNull() ? 0.0 : projected->LastParameter());
    return {"curve", std::move(args)};
}

void addProjector(Args& args, const HLRAlgo_Projector& projector)
{
    const auto& t = projector.FullTransformation();
    for (int row = 1; row <= 3; ++row) {
        for (int column = 1; column <= 4; ++column) {
            args.emplace_back(t.Value(row, column));
        }
    }
    args.emplace_back(projector.Perspective());
    args.emplace_back(projector.Perspective() ? projector.Focus() : 0.0);
}

HLRAlgo_Projector projectorFrom(const Args& args, std::size_t first)
{
    const auto m = [&](std::size_t i) {
        return number(args, first + i);
    };
    gp_Trsf t;
    t.SetValues(m(0), m(1), m(2), m(3), m(4), m(5), m(6), m(7), m(8), m(9), m(10), m(11));
    return {t, flag(args, first + 12), m(13)};
}

Reply replayFix(const Calls& calls)
{
    fixers().at(calls.at(0).name).replay({calls.begin() + 1, calls.end()});
    return {};
}

Reply replayChamfer2d(const Calls& calls)
{
    return replay2d<ChFi2d_ChamferAPI>(calls);
}

Reply replayFillet2d(const Calls& calls)
{
    return replay2d<ChFi2d_FilletAPI>(calls);
}

Reply replayFilletAlgo2d(const Calls& calls)
{
    return replay2d<ChFi2d_FilletAlgo>(calls);
}

Reply replayAnaFillet2d(const Calls& calls)
{
    return replay2d<ChFi2d_AnaFilletAlgo>(calls);
}

Reply replayPlate(const Calls& calls)
{
    const auto& create = calls.at(0).args;
    GeomPlate_BuildPlateSurface plate(
        integer(create, 0),
        integer(create, 1),
        integer(create, 2),
        number(create, 3),
        number(create, 4),
        number(create, 5),
        number(create, 6),
        flag(create, 7)
    );
    for (std::size_t i = 1; i < calls.size(); ++i) {
        const auto& [name, args] = calls[i];
        if (name == "surface") {
            plate.LoadInitSurface(surface(args, 0));
        }
        else if (name == "point") {
            plate.Add(new GeomPlate_PointConstraint(point(args, 0), integer(args, 1), number(args, 2)));
        }
        else if (name == "curve") {
            plate.Add(curveConstraint(args));
        }
        else if (name == "init") {
            plate.Init();
        }
        else if (name == "bounds") {
            plate.SetNbBounds(integer(args, 0));
        }
        else if (name == "perform") {
            plate.Perform();
        }
        else if (name == "approx") {
            GeomPlate_MakeApprox(
                plate.Surface(),
                number(args, 0),
                integer(args, 1),
                integer(args, 2),
                number(args, 3),
                integer(args, 4),
                GeomAbs_Shape(integer(args, 5)),
                number(args, 6)
            )
                .Surface();
        }
        else {
            unknown(name);
        }
    }
    return {};
}

Reply replayPolyLines(const Calls& calls)
{
    const auto& args = calls.at(0).args;
    Handle(HLRBRep_PolyAlgo) algo = new HLRBRep_PolyAlgo;
    algo->Projector(projectorFrom(args, 0));
    algo->TolAngular(number(args, 14));
    algo->TolCoef(number(args, 15));
    for (std::size_t i = 16; i < args.size(); ++i) {
        algo->Load(shape(args, i));
    }
    algo->Update();
    HLRBRep_PolyHLRToShape lines;
    lines.Update(algo);
    lines.VCompound();
    lines.HCompound();
    return {};
}

Reply replayReshape(const Calls& calls)
{
    BRepTools_ReShape reshape;
    for (const auto& [name, args] : calls) {
        if (name == "replace") {
            reshape.Replace(shape(args, 0), shape(args, 1));
        }
        else if (name == "remove") {
            reshape.Remove(shape(args, 0));
        }
        else {
            reshape.Apply(shape(args, 0), TopAbs_SHAPE);
        }
    }
    return {};
}
}  // namespace Part::Occt
