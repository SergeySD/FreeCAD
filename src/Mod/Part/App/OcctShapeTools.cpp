// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctCalls.h"

#include <algorithm>
#include <APIHeaderSection_MakeHeader.hxx>
#include <BOPAlgo_ArgumentAnalyzer.hxx>
#include <BOPAlgo_CheckResult.hxx>
#include <BRepAlgo_NormalProjection.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRepOffsetAPI_MakeOffset.hxx>
#include <BRepOffsetAPI_MakePipe.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <BRepTools.hxx>
#include <DESTEP_Parameters.hxx>
#include <IGESControl_Controller.hxx>
#include <IGESControl_Writer.hxx>
#include <IGESData_GlobalSection.hxx>
#include <IGESData_IGESModel.hxx>
#include <Interface_Static.hxx>
#include <Precision.hxx>
#include <STEPControl_Writer.hxx>
#include <ShapeExtend_WireData.hxx>
#include <ShapeFix.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Wire.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <Standard_ConstructionError.hxx>
#include <StlAPI_Writer.hxx>
#include <TCollection_HAsciiString.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>

namespace Part::Occt
{
TopoDS_Shape pipeAlong(const TopoDS_Shape& spine, const TopoDS_Shape& profile)
{
    BRepOffsetAPI_MakePipe mkPipe(TopoDS::Wire(spine), profile);
    return mkPipe.Shape();
}

TopoDS_Shape pipeShellAlong(
    const TopoDS_Shape& spine,
    const std::vector<TopoDS_Shape>& profiles,
    bool solid,
    bool frenet,
    int transition,
    const Message_ProgressRange& progress
)
{
    BRepOffsetAPI_MakePipeShell mkPipeShell(TopoDS::Wire(spine));
    BRepBuilderAPI_TransitionMode transMode;
    switch (transition) {
        case 1:
            transMode = BRepBuilderAPI_RightCorner;
            break;
        case 2:
            transMode = BRepBuilderAPI_RoundCorner;
            break;
        default:
            transMode = BRepBuilderAPI_Transformed;
            break;
    }
    mkPipeShell.SetMode(frenet);
    mkPipeShell.SetTransitionMode(transMode);
    for (const auto& profile : profiles) {
        mkPipeShell.Add(profile);
    }
    if (!mkPipeShell.IsReady()) {
        throw Standard_Failure("shape is not ready to build");
    }
    mkPipeShell.Build(progress);
    if (solid) {
        mkPipeShell.MakeSolid();
    }
    return mkPipeShell.Shape();
}

TopoDS_Shape projectOnto(const TopoDS_Shape& target, const std::vector<TopoDS_Shape>& shapes)
{
    BRepAlgo_NormalProjection algo;
    algo.Init(target);
    for (const auto& shape : shapes) {
        algo.Add(shape);
    }
    algo.Compute3d(Standard_True);
    algo.SetLimit(Standard_True);
    algo.SetParams(1.e-6, 1.e-6, GeomAbs_C1, 14, 10000);
    algo.Build();
    return algo.Projection();
}

TopoDS_Shape offsetFaces(
    const TopoDS_Shape& solid,
    const std::vector<std::pair<TopoDS_Shape, double>>& faces
)
{
    BRepOffset_MakeOffset builder;
    // Set here an offset value higher than the tolerance
    builder.Initialize(
        solid,
        1.0,
        Precision::Confusion(),
        BRepOffset_Skin,
        Standard_False,
        Standard_False,
        GeomAbs_Intersection
    );
    // go through all faces and set offset to zero
    for (TopExp_Explorer xp(solid, TopAbs_FACE); xp.More(); xp.Next()) {
        builder.SetOffsetOnFace(TopoDS::Face(xp.Current()), 0.0);
    }
    for (const auto& [face, offset] : faces) {
        builder.SetOffsetOnFace(TopoDS::Face(face), offset);
    }
    builder.MakeOffsetShape();
    return builder.Shape();
}

TopoDS_Shape offsetWire(const TopoDS_Wire& wire, double distance)
{
    BRepOffsetAPI_MakeOffset mkOffset(wire);
    mkOffset.Perform(distance);
    return mkOffset.Shape();
}

TopoDS_Shape repairFace(const TopoDS_Face& face)
{
    const TopoDS_Wire outerwire = BRepTools::OuterWire(face);
    ShapeFix_Wire fix;
    fix.SetFace(face);
    fix.Load(outerwire);
    fix.Perform();
    BRepBuilderAPI_MakeFace mkFace(fix.WireAPIMake());
    for (TopExp_Explorer xp(face, TopAbs_WIRE); xp.More(); xp.Next()) {
        if (!xp.Current().IsSame(outerwire)) {
            fix.Load(TopoDS::Wire(xp.Current()));
            fix.Perform();
            mkFace.Add(fix.WireAPIMake());
        }
    }
    if (BRepCheck_Analyzer(mkFace.Face()).IsValid()) {
        return mkFace.Face();
    }
    ShapeFix_Shape fixShape(mkFace.Face());
    fixShape.SetPrecision(Precision::Confusion());
    fixShape.SetMaxTolerance(Precision::Confusion());
    fixShape.Perform();
    fixShape.FixWireTool()->Perform();
    fixShape.FixFaceTool()->Perform();
    return fixShape.Shape();
}

TopoDS_Wire connectWire(const TopoDS_Wire& wire, double precision, const TopoDS_Face& face, bool sort)
{
    ShapeFix_Wire fix;
    if (face.IsNull()) {
        fix.SetPrecision(precision);
        fix.Load(wire);
    }
    else {
        fix.Init(wire, face, precision);
    }
    if (sort) {
        fix.FixReorder();
        fix.FixConnected();
    }
    fix.FixClosed();
    return fix.Wire();
}

TopoDS_Wire joinWire(const TopoDS_Wire& wire, double tolerance)
{
    BRepBuilderAPI_MakeWire mkWire;
    ShapeFix_ShapeTolerance sTol;
    Handle(ShapeExtend_WireData) data = new ShapeExtend_WireData(wire);
    Handle(ShapeFix_Wire) fixer = new ShapeFix_Wire;
    fixer->Load(data);
    fixer->Perform();
    fixer->FixReorder();
    fixer->SetMaxTolerance(tolerance);
    fixer->ClosedWireMode() = Standard_True;
    fixer->FixConnected(Precision::Confusion());
    fixer->FixClosed(Precision::Confusion());
    for (int i = 1; i <= data->NbEdges(); i++) {
        TopoDS_Edge edge = fixer->WireData()->Edge(i);
        sTol.SetTolerance(edge, tolerance, TopAbs_VERTEX);
        mkWire.Add(edge);
    }
    return mkWire.Wire();
}

std::vector<int> checkForBoolean(const TopoDS_Shape& copy, const BooleanCheck& options)
{
    BOPAlgo_ArgumentAnalyzer check;
    check.SetShape1(copy);
    // all settings are false by default. so only turn on what we want.
    check.ArgumentTypeMode() = options.argumentType;
    check.SelfInterMode() = options.selfIntersection;
    check.SmallEdgeMode() = options.smallEdge;
    check.RebuildFaceMode() = options.rebuildFace;
    check.ContinuityMode() = options.continuity;
    check.TangentMode() = options.tangent;
    check.MergeVertexMode() = options.mergeVertex;
    check.MergeEdgeMode() = options.mergeEdge;
    check.CurveOnSurfaceMode() = options.curveOnSurface;
    check.SetParallelMode(options.parallel);  // this doesn't help for speed right now(occt 6.9.1).
    check.SetRunParallel(options.parallel);   // performance boost, use all available cores
    check.Perform();

    TopTools_IndexedMapOfShape subShapes;
    TopExp::MapShapes(copy, subShapes);
    std::vector<int> found;
    for (const auto& result : check.GetCheckResult()) {
        const auto& shapes = result.GetFaultyShapes1();
        found.push_back(result.GetCheckStatus());
        found.push_back(shapes.Size());
        for (const auto& shape : shapes) {
            // The whole shape is the first one of the map.
            found.push_back(std::max(1, subShapes.FindIndex(shape)));
        }
    }
    return found;
}

namespace
{
WriteStatus writeIges(const TopoDS_Shape& shape, const std::string& path)
{
    const auto text = [](const char* name) {
        return new TCollection_HAsciiString(Interface_Static::CVal(name));
    };
    IGESControl_Controller::Init();
    IGESControl_Writer aWriter;
    IGESData_GlobalSection header = aWriter.Model()->GlobalSection();
    header.SetAuthorName(text("write.iges.header.author"));
    header.SetCompanyName(text("write.iges.header.company"));
    header.SetSendName(text("write.iges.header.product"));
    aWriter.Model()->SetGlobalSection(header);
    aWriter.AddShape(shape);
    aWriter.ComputeModel();
    // The writer returns a bool here, unlike the one for STEP.
    return aWriter.Write(path.c_str()) ? WriteStatus::Done : WriteStatus::NotWritten;
}

WriteStatus writeStep(const TopoDS_Shape& shape, const std::string& path)
{
    STEPControl_Writer aWriter;
    // Temporary workaround for OCCT 7.9+, see:
    // https://github.com/Open-Cascade-SAS/OCCT/issues/1327
    // TODO: Remove or refine the guards or remove when the issue is fixed in OCCT 8.0.1
    aWriter.SetShapeFixParameters(DESTEP_Parameters::GetDefaultShapeFixParameters());
    ShapeProcess::OperationsFlags aFlags;
    aFlags.set(ShapeProcess::Operation::SplitCommonVertex);
    aFlags.set(ShapeProcess::Operation::DirectFaces);
    aWriter.SetShapeProcessFlags(aFlags);

    if (aWriter.Transfer(shape, STEPControl_AsIs) != IFSelect_RetDone) {
        return WriteStatus::NotTransferred;
    }

    APIHeaderSection_MakeHeader makeHeader(aWriter.Model());
    // Don't set name because STEP doesn't support UTF-8
    // https://forum.freecad.org/viewtopic.php?f=8&t=52967
    makeHeader.SetAuthorValue(1, new TCollection_HAsciiString("FreeCAD"));
    makeHeader.SetOrganizationValue(1, new TCollection_HAsciiString("FreeCAD"));
    makeHeader.SetOriginatingSystem(new TCollection_HAsciiString("FreeCAD"));
    makeHeader.SetDescriptionValue(1, new TCollection_HAsciiString("FreeCAD Model"));
    return aWriter.Write(path.c_str()) == IFSelect_RetDone ? WriteStatus::Done
                                                           : WriteStatus::NotWritten;
}
}  // namespace

WriteStatus writeFile(
    const TopoDS_Shape& shape,
    const std::string& path,
    FileKind kind,
    const Deflection& deflection
)
{
    switch (kind) {
        case FileKind::Iges:
            return writeIges(shape, path);
        case FileKind::Step:
            return writeStep(shape, path);
        case FileKind::Stl: {
            BRepMesh_IncrementalMesh aMesh(
                shape,
                deflection.linear,
                /*isRelative*/ Standard_False,
                /*theAngDeflection*/ deflection.angular,
                /*isInParallel*/ true
            );
            return StlAPI_Writer().Write(shape, path.c_str()) ? WriteStatus::Done
                                                              : WriteStatus::NotWritten;
        }
        default:
            throw Standard_ConstructionError("No writer for this kind of file");
    }
}

Reply replayShapeTool(const Calls& calls)
{
    const auto& [name, args] = calls.at(0);
    const auto shape = [&](std::size_t i) -> const TopoDS_Shape& {
        return std::get<TopoDS_Shape>(args.at(i));
    };
    const auto number = [&](std::size_t i) {
        return std::get<double>(args.at(i));
    };
    const auto flag = [&](std::size_t i) {
        return std::get<bool>(args.at(i));
    };
    const auto shapesFrom = [&](std::size_t first) {
        std::vector<TopoDS_Shape> shapes;
        for (std::size_t i = first; i < args.size(); ++i) {
            shapes.push_back(shape(i));
        }
        return shapes;
    };
    if (name == "pipeAlong") {
        return {{pipeAlong(shape(0), shape(1))}, {}, {}, {}};
    }
    if (name == "pipeShellAlong") {
        return {
            {pipeShellAlong(shape(3), shapesFrom(4), flag(0), flag(1), std::get<int>(args.at(2)))},
            {},
            {},
            {}
        };
    }
    if (name == "projectOnto") {
        return {{projectOnto(shape(0), shapesFrom(1))}, {}, {}, {}};
    }
    if (name == "offsetFaces") {
        std::vector<std::pair<TopoDS_Shape, double>> faces;
        for (std::size_t i = 1; i < args.size(); i += 2) {
            faces.emplace_back(shape(i), number(i + 1));
        }
        return {{offsetFaces(shape(0), faces)}, {}, {}, {}};
    }
    if (name == "offsetWire") {
        return {{offsetWire(TopoDS::Wire(shape(0)), number(1))}, {}, {}, {}};
    }
    if (name == "repairFace") {
        return {{repairFace(TopoDS::Face(shape(0)))}, {}, {}, {}};
    }
    if (name == "checkForBoolean") {
        const BooleanCheck options {
            flag(1),
            flag(2),
            flag(3),
            flag(4),
            flag(5),
            flag(6),
            flag(7),
            flag(8),
            flag(9),
            flag(10)
        };
        return {{}, {}, Occt::checkForBoolean(shape(0), options), {}};
    }
    // The other ones only test their inputs.
    if (name == "connectWire") {
        connectWire(TopoDS::Wire(shape(0)), number(1), TopoDS::Face(shape(2)), flag(3));
    }
    else if (name == "joinWire") {
        joinWire(TopoDS::Wire(shape(0)), number(1));
    }
    else if (name == "sameParameter") {
        ShapeFix::SameParameter(shape(0), flag(1), number(2));
    }
    else if (name == "encodeRegularity") {
        ShapeFix::EncodeRegularity(shape(0), number(1));
    }
    else if (name == "fixVertexPosition") {
        TopoDS_Shape source = shape(0);
        ShapeFix::FixVertexPosition(source, number(1), new ShapeBuild_ReShape);
    }
    else {
        throw Standard_ConstructionError(("Unknown call " + name).c_str());
    }
    return {};
}
}  // namespace Part::Occt
