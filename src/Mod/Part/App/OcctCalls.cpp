// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctCalls.h"
#include "OcctAlgo.h"
#include "OcctProbes.h"

#include <algorithm>
#include <map>
#include <sstream>
#include <utility>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgo_NormalProjection.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepFeat_MakePrism.hxx>
#include <BRepFeat_SplitShape.hxx>
#include <BRepOffsetAPI_MakeFilling.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeHalfSpace.hxx>
#include <BRepPrimAPI_MakePrism.hxx>
#include <BRepTools.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Geom_Curve.hxx>
#include <HLRBRep_Algo.hxx>
#include <HLRBRep_HLRToShape.hxx>
#include <HLRBRep_TypeOfResultingEdge.hxx>
#include <IGESControl_Controller.hxx>
#include <IGESControl_Reader.hxx>
#include <Interface_Static.hxx>
#include <Message.hxx>
#include <Message_Messenger.hxx>
#include <Message_Printer.hxx>
#include <Message_MsgFile.hxx>
#include <Precision.hxx>
#include <STEPControl_Controller.hxx>
#include <STEPControl_Reader.hxx>
#include <StepData_StepModel.hxx>
#include <ShapeAnalysis.hxx>
#include <ShapeExtend_WireData.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_Wire.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <Standard_ConstructionError.hxx>
#include <Standard_Failure.hxx>
#include <Standard_NotImplemented.hxx>
#include <TColGeom_SequenceOfCurve.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>
#include <TopoDS_Vertex.hxx>
#include <TopoDS_Wire.hxx>
#include <gp_Dir.hxx>
#include <gp_Pln.hxx>

namespace Part::Occt
{
std::string (*documentReader)(const DocumentFile& file, const std::function<void()>& configure) = nullptr;
bool (*documentWriter)(
    const std::string& document,
    const DocumentTarget& target,
    const std::function<void()>& configure
) = nullptr;

namespace
{
template<class Reader>
std::vector<TopoDS_Shape> collect(const Reader& reader, bool oneShape)
{
    if (oneShape) {
        return {reader.OneShape()};
    }
    std::vector<TopoDS_Shape> shapes;
    for (int i = 1; i <= reader.NbShapes(); ++i) {
        shapes.push_back(reader.Shape(i));
    }
    return shapes;
}
}  // namespace

std::optional<std::vector<TopoDS_Shape>> readFile(const std::string& path, FileKind kind, bool oneShape)
{
    if (kind == FileKind::Brep) {
        BRep_Builder builder;
        TopoDS_Shape shape;
        BRepTools::Read(shape, path.c_str(), builder);
        return std::vector {shape};
    }
    if (kind == FileKind::Iges) {
        IGESControl_Controller::Init();
        if (!oneShape) {
            Message_MsgFile::LoadFromEnv("CSF_XSMessage", "IGES");
            Message_MsgFile::LoadFromEnv("CSF_SHMessageStd", "SHAPEStd");
        }
        IGESControl_Reader reader;
        // Ignore construction elements
        // http://www.opencascade.org/org/forum/thread_20603/?forum=3
        reader.SetReadVisible(Standard_True);
        if (reader.ReadFile(path.c_str()) != IFSelect_RetDone) {
            return {};
        }
        if (!oneShape) {
            reader.PrintCheckLoad(Standard_True, IFSelect_GeneralInfo);
        }
        reader.ClearShapes();
        reader.TransferRoots();
        return collect(reader, oneShape);
    }
    STEPControl_Reader reader;
    if (reader.ReadFile(path.c_str()) != IFSelect_RetDone) {
        return {};
    }
    if (oneShape) {
        reader.TransferRoots();
    }
    else {
        const int count = reader.NbRootsForTransfer();
        for (int i = 1; i <= count; ++i) {
            reader.TransferRoot(i);
        }
    }
    return collect(reader, oneShape);
}

std::vector<TopoDS_Shape> normalProjections(
    const TopoDS_Shape& target,
    const std::vector<TopoDS_Shape>& shapes
)
{
    std::vector<TopoDS_Shape> results;
    for (const auto& shape : shapes) {
        BRepAlgo_NormalProjection projector(target);
        projector.Add(shape);
        projector.Build();
        results.push_back(projector.Projection());
    }
    return results;
}

std::vector<TopoDS_Shape> cutByHalfSpaces(
    const TopoDS_Shape& shape,
    const std::vector<TopoDS_Shape>& planes,
    const std::vector<gp_Pnt>& points
)
{
    std::vector<TopoDS_Shape> results;
    for (std::size_t i = 0; i < planes.size(); ++i) {
        BRepPrimAPI_MakeHalfSpace half(TopoDS::Face(planes[i]), points.at(i));
        // The FreeCAD wrapper refuses compounds here.
        // See sample file here: https://github.com/FreeCAD/FreeCAD/issues/27414
        BRepAlgoAPI_Cut cut(shape, half.Solid());
        results.push_back(cut.IsDone() ? cut.Shape() : TopoDS_Shape());
    }
    return results;
}

TopoDS_Shape extrudeTool(const TopoDS_Shape& profile, const gp_Vec& vector, bool fill)
{
    if (!fill) {
        return BRepPrimAPI_MakePrism(profile, vector).Shape();
    }
    const auto face = planarFace({profile}, false);
    return face.IsNull() ? TopoDS_Shape() : BRepPrimAPI_MakePrism(face, vector).Shape();
}

TopoDS_Shape cylinderTool(const gp_Ax2& axes, double radius, double height)
{
    return BRepPrimAPI_MakeCylinder(axes, radius, height).Shape();
}

TopoDS_Shape planarFace(const std::vector<TopoDS_Shape>& wires, bool onXY)
{
    const auto& outer = TopoDS::Wire(wires.at(0));
    BRepBuilderAPI_MakeFace maker = onXY
        ? BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1)), outer, Standard_True)
        : BRepBuilderAPI_MakeFace(outer);
    for (std::size_t i = 1; i < wires.size(); ++i) {
        maker.Add(TopoDS::Wire(wires[i]));
    }
    return maker.IsDone() ? TopoDS_Shape(maker.Face()) : TopoDS_Shape();
}

namespace
{
// Sort, orient and connect the edges.
TopoDS_Wire cleanWire(const TopoDS_Shape& edges, double precision, double tolerance)
{
    Handle(ShapeExtend_WireData) data = new ShapeExtend_WireData();
    for (TopExp_Explorer it(edges, TopAbs_EDGE); it.More(); it.Next()) {
        data->Add(TopoDS::Edge(it.Current()));
    }
    Handle(ShapeFix_Wire) fixer = new ShapeFix_Wire;
    fixer->Load(data);
    fixer->SetPrecision(precision);
    fixer->SetMaxTolerance(tolerance);
    fixer->ClosedWireMode() = Standard_True;
    fixer->ModifyGeometryMode() = Standard_True;
    fixer->ModifyTopologyMode() = Standard_False;
    fixer->FixSelfIntersectingEdgeMode() = Standard_True;
    fixer->FixIntersectingEdgesMode() = Standard_True;
    fixer->FixConnectedMode() = Standard_True;
    fixer->FixReorderMode() = Standard_True;
    fixer->Perform();
    return fixer->WireAPIMake();
}

// Make a face with holes. The largest wire is the outer one.
TopoDS_Shape faceWithHoles(std::vector<TopoDS_Wire> wires)
{
    std::sort(wires.begin(), wires.end(), [](const TopoDS_Wire& a, const TopoDS_Wire& b) {
        return ShapeAnalysis::ContourArea(a) > ShapeAnalysis::ContourArea(b);
    });
    TopoDS_Face face = BRepBuilderAPI_MakeFace(TopoDS::Wire(wires.front().Oriented(TopAbs_FORWARD)));
    if (wires.size() > 1) {
        BRepBuilderAPI_MakeFace maker(face);
        for (std::size_t i = 1; i < wires.size(); ++i) {
            maker.Add(TopoDS::Wire(wires[i].Oriented(TopAbs_REVERSED)));
        }
        if (!maker.IsDone()) {
            TopoDS_Compound empty;
            BRep_Builder().MakeCompound(empty);
            return empty;
        }
        face = maker.Face();
    }
    // The orientation above should give a valid face, but sometimes it does not.
    Handle(ShapeFix_Shape) fixer = new ShapeFix_Shape;
    fixer->Init(face);
    fixer->Perform();
    return fixer->Shape();
}
}  // namespace

std::vector<TopoDS_Shape> cleanWires(
    const std::vector<TopoDS_Shape>& edges,
    double precision,
    double tolerance
)
{
    std::vector<TopoDS_Shape> wires;
    for (const auto& group : edges) {
        wires.push_back(cleanWire(group, precision, tolerance));
    }
    return wires;
}

std::vector<TopoDS_Shape> projectFaces(
    const std::vector<TopoDS_Shape>& faces,
    const HLRAlgo_Projector& projector,
    double tolerance
)
{
    // The page has an inverted Y axis.
    gp_Trsf mirror;
    mirror.SetMirror(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(0, 1, 0)));
    std::vector<TopoDS_Shape> results;
    for (const auto& face : faces) {
        std::vector<TopoDS_Wire> wires;
        for (TopExp_Explorer it(face, TopAbs_WIRE); it.More(); it.Next()) {
            auto edges = hiddenLines(it.Current(), projector, {}).visible[HiddenLines::Sharp];
            if (!edges.IsNull()) {
                edges = BRepBuilderAPI_Transform(edges, mirror, Standard_True).Shape();
            }
            const auto wire = cleanWire(edges, tolerance, tolerance);
            constexpr double minWireArea = 0.000001;  // arbitrary very small face size
            if (!wire.IsNull() && BRep_Tool::IsClosed(wire)
                && ShapeAnalysis::ContourArea(wire) > minWireArea) {
                wires.push_back(wire);
            }
        }
        results.push_back(wires.empty() ? TopoDS_Shape() : faceWithHoles(std::move(wires)));
    }
    return results;
}

namespace
{
bool flag(const Arg& arg)
{
    return std::get<bool>(arg);
}

int integer(const Arg& arg)
{
    return std::get<int>(arg);
}

double number(const Arg& arg)
{
    return std::get<double>(arg);
}

const TopoDS_Shape& shape(const Arg& arg)
{
    return std::get<TopoDS_Shape>(arg);
}

gp_Pnt point(const Arg& arg)
{
    const auto& p = std::get<Triple>(arg);
    return {p[0], p[1], p[2]};
}

gp_Dir direction(const Arg& arg)
{
    const auto& d = std::get<Triple>(arg);
    return {d[0], d[1], d[2]};
}

std::vector<TopoDS_Shape> shapesFrom(const std::vector<Arg>& args, std::size_t first)
{
    std::vector<TopoDS_Shape> shapes;
    for (std::size_t i = first; i < args.size(); ++i) {
        shapes.push_back(shape(args[i]));
    }
    return shapes;
}

[[noreturn]] void unknown(const Call& call)
{
    throw Standard_ConstructionError(("Unknown call " + call.name).c_str());
}

// The report view of FreeCAD shows the messages of OCCT.
class MessageCollector: public Message_Printer
{
public:
    explicit MessageCollector(Reply& reply)
        : reply(reply)
    {
        SetTraceLevel(Message_Trace);
        Message::DefaultMessenger()->AddPrinter(this);
    }

protected:
    void send(const TCollection_AsciiString& text, Message_Gravity gravity) const override
    {
        // A bad file can give one message for each entity.
        constexpr std::size_t maxMessages = 1000;
        if (reply.messages.size() < maxMessages) {
            reply.messages.emplace_back(gravity, text.ToCString());
        }
        else if (reply.messages.size() == maxMessages) {
            reply.messages.emplace_back(Message_Warning, "More messages of the file reader are not shown");
        }
    }

private:
    Reply& reply;
};

void configureReaders(const Calls& calls)
{
    // Earlier requests of a reused process may have changed the settings, so each request has all.
    for (std::size_t i = 0; i + 1 < calls.size(); ++i) {
        const auto& name = calls[i].name;
        const auto& value = std::get<std::string>(calls[i].args.at(0));
        // The document readers add settings that the plain readers do not know.
        if (!Interface_Static::IsPresent(name.c_str())) {
            continue;
        }
        const char* current = Interface_Static::CVal(name.c_str());
        if (value != current && !Interface_Static::SetCVal(name.c_str(), value.c_str())) {
            throw Standard_ConstructionError(("Cannot set " + name).c_str());
        }
    }
}

template<class Read>
Reply withMessages(Read&& read)
{
    Reply reply;
    const Handle(MessageCollector) collector = new MessageCollector(reply);
    try {
        read(reply);
    }
    catch (const Standard_Failure&) {
        reply.error = std::current_exception();
    }
    Message::DefaultMessenger()->RemovePrinter(collector);
    return reply;
}

Reply replayStepSummary(const Calls& calls)
{
    STEPControl_Controller::Init();
    configureReaders(calls);
    const auto& path = std::get<std::string>(calls.back().args.at(0));
    STEPControl_Reader reader;
    if (reader.ReadFile(path.c_str()) != IFSelect_RetDone) {
        return {};
    }

    const auto model = reader.StepModel();
    std::ostringstream out;
    out << "dump of step header:\n";
    model->DumpHeader(out);
    for (int index = 1; index <= model->NbEntities(); ++index) {
        const auto entity = model->Entity(index);
        out << "label entity " << index << ':';
        model->PrintLabel(entity, out);
        out << ';' << entity->DynamicType()->Name() << '\n';
    }
    return {.document = std::move(out).str()};
}

Reply replayRead(const Calls& calls)
{
    IGESControl_Controller::Init();
    STEPControl_Controller::Init();
    configureReaders(calls);
    const auto& args = calls.back().args;
    return withMessages([&](Reply& reply) {
        const auto shapes = Occt::readFile(
            std::get<std::string>(args.at(0)),
            static_cast<FileKind>(integer(args.at(1))),
            flag(args.at(2))
        );
        reply.shapes = shapes.value_or(std::vector<TopoDS_Shape> {});
        reply.counts = {shapes.has_value()};
    });
}

Reply replayDocument(const Calls& calls)
{
    if (!documentReader) {
        throw Standard_NotImplemented("No reader for documents");
    }
    const auto& args = calls.back().args;
    const DocumentFile file {
        std::get<std::string>(args.at(0)),
        static_cast<FileKind>(integer(args.at(1))),
        integer(args.at(2)),
        flag(args.at(3)),
        flag(args.at(4)),
    };
    return withMessages([&](Reply& reply) {
        reply.document = documentReader(file, [&] { configureReaders(calls); });
    });
}

// The counts are the status of the writer.
Reply replayWrite(const Calls& calls)
{
    IGESControl_Controller::Init();
    STEPControl_Controller::Init();
    configureReaders(calls);
    const auto& args = calls.back().args;
    return withMessages([&](Reply& reply) {
        const auto status = Occt::writeFile(
            shape(args.at(0)),
            std::get<std::string>(args.at(1)),
            static_cast<FileKind>(integer(args.at(2))),
            {number(args.at(3)), number(args.at(4))}
        );
        reply.counts = {int(status)};
    });
}

Reply replayDocumentWrite(const Calls& calls, const std::string& document)
{
    if (!documentWriter) {
        throw Standard_NotImplemented("No writer for documents");
    }
    const auto& args = calls.back().args;
    const DocumentTarget target {
        std::get<std::string>(args.at(0)),
        static_cast<FileKind>(integer(args.at(1))),
        std::get<std::string>(args.at(2)),
        std::get<std::string>(args.at(3)),
        std::get<std::string>(args.at(4)),
        flag(args.at(5)),
    };
    return withMessages([&](Reply& reply) {
        reply.counts = {documentWriter(document, target, [&] { configureReaders(calls); })};
    });
}

Reply replaySplit(const Calls& calls)
{
    BRepFeat_SplitShape maker;
    applySplit(maker, calls);
    return {};
}

Reply replayTool(const Calls& calls)
{
    const auto& [name, args] = calls.at(0);
    if (name == "normalProjection") {
        return {normalProjections(shape(args.at(0)), shapesFrom(args, 1)), {}, {}, {}};
    }
    if (name == "cutByHalfSpaces") {
        std::vector<TopoDS_Shape> planes;
        std::vector<gp_Pnt> points;
        for (std::size_t i = 1; i < args.size(); i += 2) {
            planes.push_back(shape(args[i]));
            points.push_back(point(args.at(i + 1)));
        }
        return {cutByHalfSpaces(shape(args.at(0)), planes, points), {}, {}, {}};
    }
    if (name == "extrudeTool") {
        return {{extrudeTool(shape(args.at(0)), gp_Vec(point(args.at(1)).XYZ()), flag(args.at(2)))}, {}, {}, {}};
    }
    if (name == "cylinderTool") {
        const gp_Ax2 axes(point(args.at(0)), direction(args.at(1)), direction(args.at(2)));
        return {{cylinderTool(axes, number(args.at(3)), number(args.at(4)))}, {}, {}, {}};
    }
    if (name == "planarFace") {
        return {{planarFace(shapesFrom(args, 1), flag(args.at(0)))}, {}, {}, {}};
    }
    if (name == "projectFaces") {
        return {
            projectFaces(shapesFrom(args, 15), projectorFrom(args, 1), number(args.at(0))),
            {},
            {},
            {}
        };
    }
    if (name == "cleanWires") {
        return {cleanWires(shapesFrom(args, 2), number(args.at(0)), number(args.at(1))), {}, {}, {}};
    }
    unknown(calls.front());
}

void setPipeInput(BRepOffsetAPI_MakePipeShell& maker, const Call& call)
{
    const auto& [name, args] = call;
    if (name == "frenet") {
        maker.SetMode(flag(args.at(0)));
    }
    else if (name == "trihedron") {
        maker.SetMode(gp_Ax2(point(args.at(0)), direction(args.at(1))));
    }
    else if (name == "binormal") {
        maker.SetMode(direction(args.at(0)));
    }
    else if (name == "support") {
        maker.SetMode(shape(args.at(0)));
    }
    else if (name == "auxiliary") {
        maker.SetMode(TopoDS::Wire(shape(args.at(0))), flag(args.at(1)),
                      static_cast<BRepFill_TypeOfContact>(integer(args.at(2))));
    }
    else if (name == "add") {
        maker.Add(shape(args.at(0)), flag(args.at(1)), flag(args.at(2)));
    }
    else if (name == "addAt") {
        maker.Add(shape(args.at(0)), TopoDS::Vertex(shape(args.at(1))), flag(args.at(2)), flag(args.at(3)));
    }
    else if (name == "remove") {
        maker.Delete(shape(args.at(0)));
    }
    else if (name == "tolerance") {
        maker.SetTolerance(number(args.at(0)), number(args.at(1)), number(args.at(2)));
    }
    else if (name == "transition") {
        maker.SetTransitionMode(static_cast<BRepBuilderAPI_TransitionMode>(integer(args.at(0))));
    }
    else if (name == "maxDegree") {
        maker.SetMaxDegree(integer(args.at(0)));
    }
    else if (name == "maxSegments") {
        maker.SetMaxSegments(integer(args.at(0)));
    }
    else if (name == "forceC1") {
        maker.SetForceApproxC1(flag(args.at(0)));
    }
    else {
        unknown(call);
    }
}

std::unique_ptr<BRepOffsetAPI_MakePipeShell> pipeFrom(const Calls& calls)
{
    return std::make_unique<BRepOffsetAPI_MakePipeShell>(TopoDS::Wire(shape(calls.at(0).args.at(0))));
}

// The last call is build, solid or simulate. The counts are: done, status, solid done, then the
// number of generated shapes for each input shape in the order of pipeSources().
Reply replayPipeShell(const Calls& calls)
{
    const auto pipe = pipeFrom(calls);
    for (std::size_t i = 1; i + 1 < calls.size(); ++i) {
        setPipeInput(*pipe, calls[i]);
    }
    auto& maker = *pipe;
    const auto& action = calls.back();
    Reply reply;
    if (action.name == "simulate") {
        TopTools_ListOfShape sections;
        maker.Simulate(integer(action.args.at(0)), sections);
        reply.shapes.assign(sections.begin(), sections.end());
        return reply;
    }
    if (action.name == "shape") {
        // Builds if necessary. Reports a failed build, unlike Build().
        maker.Shape();
    }
    else {
        maker.Build();
    }
    const bool solid = action.name == "solid" && maker.IsDone() && maker.MakeSolid();
    reply.counts = {maker.IsDone(), maker.GetStatus(), solid};
    if (!maker.IsDone()) {
        return reply;
    }
    reply.shapes = {maker.Shape(), maker.FirstShape(), maker.LastShape()};
    const auto sources = pipeSources(calls);
    for (int i = 1; i <= sources.Extent(); ++i) {
        const auto& images = maker.Generated(sources(i));
        reply.counts.push_back(images.Size());
        reply.shapes.insert(reply.shapes.end(), images.begin(), images.end());
    }
    return reply;
}

GeomAbs_Shape continuity(const Arg& arg)
{
    return static_cast<GeomAbs_Shape>(integer(arg));
}

std::unique_ptr<BRepOffsetAPI_MakeFilling> fillingFrom(const Calls& calls)
{
    const auto& p = calls.at(0).args;
    return std::make_unique<BRepOffsetAPI_MakeFilling>(
        integer(p.at(0)), integer(p.at(1)), integer(p.at(2)), flag(p.at(3)), number(p.at(4)),
        number(p.at(5)), number(p.at(6)), number(p.at(7)), integer(p.at(8)), integer(p.at(9))
    );
}

void setFillingInput(BRepOffsetAPI_MakeFilling& maker, const Call& call)
{
    const auto& [name, args] = call;
    if (name == "constraints") {
        maker.SetConstrParam(number(args.at(0)), number(args.at(1)), number(args.at(2)), number(args.at(3)));
    }
    else if (name == "resolution") {
        maker.SetResolParam(integer(args.at(0)), integer(args.at(1)), integer(args.at(2)), flag(args.at(3)));
    }
    else if (name == "approximation") {
        maker.SetApproxParam(integer(args.at(0)), integer(args.at(1)));
    }
    else if (name == "surface") {
        maker.LoadInitSurface(TopoDS::Face(shape(args.at(0))));
    }
    else if (name == "point") {
        maker.Add(point(args.at(0)));
    }
    else if (name == "face") {
        maker.Add(TopoDS::Face(shape(args.at(0))), continuity(args.at(1)));
    }
    else if (name == "edge") {
        maker.Add(TopoDS::Edge(shape(args.at(0))), continuity(args.at(1)), flag(args.at(2)));
    }
    else if (name == "edgeOnFace") {
        maker.Add(TopoDS::Edge(shape(args.at(0))), TopoDS::Face(shape(args.at(1))),
                  continuity(args.at(2)), flag(args.at(3)));
    }
    else if (name == "pointOnFace") {
        maker.Add(number(args.at(0)), number(args.at(1)), TopoDS::Face(shape(args.at(2))),
                  continuity(args.at(3)));
    }
    else {
        unknown(call);
    }
}

// The last call is build or error. The numbers are the total errors, or the error at one constraint.
Reply replayFilling(const Calls& calls)
{
    const auto filling = fillingFrom(calls);
    for (std::size_t i = 1; i + 1 < calls.size(); ++i) {
        setFillingInput(*filling, calls[i]);
    }
    auto& maker = *filling;
    const auto& action = calls.back();
    if (action.name == "shape") {
        maker.Shape();
    }
    else {
        maker.Build();
    }
    Reply reply;
    reply.counts = {maker.IsDone()};
    if (!maker.IsDone()) {
        return reply;
    }
    if (action.name == "error") {
        const int index = integer(action.args.at(1));
        switch (integer(action.args.at(0))) {
            case 0:
                reply.numbers = {maker.G0Error(index)};
                break;
            case 1:
                reply.numbers = {maker.G1Error(index)};
                break;
            default:
                reply.numbers = {maker.G2Error(index)};
        }
        return reply;
    }
    reply.shapes = {maker.Shape()};
    reply.numbers = {maker.G0Error(), maker.G1Error(), maker.G2Error()};
    return reply;
}

Reply replayUnify(const Calls& calls)
{
    ShapeUpgrade_UnifySameDomain maker;
    for (const auto& call : calls) {
        const auto& [name, args] = call;
        if (name == "init") {
            maker.Initialize(shape(args.at(0)), flag(args.at(1)), flag(args.at(2)), flag(args.at(3)));
        }
        else if (name == "internalEdges") {
            maker.AllowInternalEdges(flag(args.at(0)));
        }
        else if (name == "keep") {
            maker.KeepShape(shape(args.at(0)));
        }
        else if (name == "keepAll") {
            TopTools_MapOfShape kept;
            for (const auto& arg : args) {
                kept.Add(shape(arg));
            }
            maker.KeepShapes(kept);
        }
        else if (name == "safeInput") {
            maker.SetSafeInputMode(flag(args.at(0)));
        }
        else if (name == "linear") {
            maker.SetLinearTolerance(number(args.at(0)));
        }
        else if (name == "angular") {
            maker.SetAngularTolerance(number(args.at(0)));
        }
        else if (name == "build") {
            maker.Build();
        }
        else {
            unknown(call);
        }
    }
    return {{maker.Shape()}, {}, {}, {}};
}

// The last call performs the feature or asks for the curves of an earlier one.
Reply replayFeaturePrism(const Calls& calls)
{
    BRepFeat_MakePrism maker;
    Reply reply;
    if (calls.back().name == "curves") {
        applyFeaturePrism(maker, {calls.begin(), calls.end() - 1});
        TColGeom_SequenceOfCurve curves;
        maker.Curves(curves);
        for (const auto& curve : curves) {
            reply.shapes.push_back(edgeFrom(curve));
        }
        return reply;
    }
    if (calls.back().name == "centerCurve") {
        applyFeaturePrism(maker, {calls.begin(), calls.end() - 1});
        reply.shapes = {edgeFrom(maker.BarycCurve())};
        return reply;
    }
    applyFeaturePrism(maker, calls);
    reply.counts = {maker.IsDone()};
    reply.shapes = {maker.IsDone() ? maker.Shape() : TopoDS_Shape()};
    return reply;
}

// The last call selects the output edges.
Reply replayHiddenLines(const Calls& calls)
{
    Handle(HLRBRep_Algo) algo = new HLRBRep_Algo();
    applyHiddenLines(*algo, {calls.begin(), calls.end() - 1});
    HLRBRep_HLRToShape output(algo);
    const auto& [name, args] = calls.back();
    if (name == "edges") {
        const auto type = static_cast<HLRBRep_TypeOfResultingEdge>(integer(args.at(0)));
        const bool visible = flag(args.at(1));
        const bool in3d = flag(args.at(2));
        return {{args.size() > 3 ? output.CompoundOfEdges(shape(args[3]), type, visible, in3d)
                                 : output.CompoundOfEdges(type, visible, in3d)}, {}, {}, {}};
    }
    if (name == "outputOf") {
        const auto& s = shape(args.at(0));
        // The 3D outlines have no variant for one shape.
        return {{output.VCompound(s), output.Rg1LineVCompound(s), output.RgNLineVCompound(s),
                 output.OutLineVCompound(s), TopoDS_Shape(), output.IsoLineVCompound(s),
                 output.HCompound(s), output.Rg1LineHCompound(s), output.RgNLineHCompound(s),
                 output.OutLineHCompound(s), output.IsoLineHCompound(s)}, {}, {}, {}};
    }
    if (name != "outputs") {
        unknown(calls.back());
    }
    return {{output.VCompound(), output.Rg1LineVCompound(), output.RgNLineVCompound(),
             output.OutLineVCompound(), output.OutLineVCompound3d(), output.IsoLineVCompound(),
             output.HCompound(), output.Rg1LineHCompound(), output.RgNLineHCompound(),
             output.OutLineHCompound(), output.IsoLineHCompound()}, {}, {}, {}};
}
}  // namespace

namespace
{
// Inputs after the build wait for the next one.
template<class Maker>
void rebuild(Maker& maker, void (*set)(Maker&, const Call&), const Calls& calls, std::size_t built)
{
    for (std::size_t i = 1; i < calls.size(); ++i) {
        if (i == built) {
            maker.Build();
        }
        set(maker, calls[i]);
    }
    if (built >= calls.size()) {
        maker.Build();
    }
}
}  // namespace

std::unique_ptr<BRepOffsetAPI_MakePipeShell> rebuildPipe(const Calls& calls, std::size_t built)
{
    auto maker = pipeFrom(calls);
    rebuild(*maker, setPipeInput, calls, built);
    return maker;
}

std::unique_ptr<BRepOffsetAPI_MakeFilling> rebuildFilling(const Calls& calls, std::size_t built)
{
    auto maker = fillingFrom(calls);
    rebuild(*maker, setFillingInput, calls, built);
    return maker;
}

gp_Ax2 projectorAxes(const std::vector<Arg>& vectors)
{
    gp_Ax2 axes;
    if (vectors.size() > 1) {
        axes.SetLocation(point(vectors[0]));
        axes.SetDirection(direction(vectors[1]));
    }
    if (vectors.size() > 2) {
        axes.SetXDirection(direction(vectors[2]));
    }
    return axes;
}

void applyFeaturePrism(BRepFeat_MakePrism& maker, const Calls& calls)
{
    for (const auto& call : calls) {
        const auto& [name, args] = call;
        if (name == "init") {
            maker.Init(shape(args.at(0)), shape(args.at(1)), TopoDS::Face(shape(args.at(2))),
                       direction(args.at(3)), integer(args.at(4)), flag(args.at(5)));
        }
        else if (name == "add") {
            maker.Add(TopoDS::Edge(shape(args.at(0))), TopoDS::Face(shape(args.at(1))));
        }
        else if (name == "length") {
            maker.Perform(number(args.at(0)));
        }
        else if (name == "until") {
            maker.Perform(shape(args.at(0)));
        }
        else if (name == "fromUntil") {
            maker.Perform(shape(args.at(0)), shape(args.at(1)));
        }
        else if (name == "untilEnd") {
            maker.PerformUntilEnd();
        }
        else if (name == "fromEnd") {
            maker.PerformFromEnd(shape(args.at(0)));
        }
        else if (name == "thruAll") {
            maker.PerformThruAll();
        }
        else if (name == "untilHeight") {
            maker.PerformUntilHeight(shape(args.at(0)), number(args.at(1)));
        }
        else {
            unknown(call);
        }
    }
}

void applySplit(BRepFeat_SplitShape& maker, const Calls& calls)
{
    for (const auto& [name, args] : calls) {
        const auto& first = shape(args.at(0));
        if (name == "init") {
            maker.Init(first);
            maker.SetCheckInterior(flag(args.at(1)));
            continue;
        }
        const auto& second = shape(args.at(1));
        if (second.ShapeType() == TopAbs_EDGE) {
            maker.Add(TopoDS::Edge(first), TopoDS::Edge(second));
        }
        else if (first.ShapeType() == TopAbs_EDGE) {
            maker.Add(TopoDS::Edge(first), TopoDS::Face(second));
        }
        else if (first.ShapeType() == TopAbs_WIRE) {
            maker.Add(TopoDS::Wire(first), TopoDS::Face(second));
        }
        else {
            maker.Add(TopoDS::Compound(first), TopoDS::Face(second));
        }
    }
    maker.Build();
}

void applyHiddenLines(HLRBRep_Algo& algo, const Calls& calls)
{
    for (const auto& call : calls) {
        const auto& [name, args] = call;
        const int first = !args.empty() && std::holds_alternative<int>(args[0]) ? integer(args[0]) : -1;
        if (name == "add") {
            algo.Add(shape(args.at(0)), integer(args.at(1)));
        }
        else if (name == "remove") {
            algo.Remove(first);
        }
        else if (name == "nullify") {
            algo.OutLinedShapeNullify();
        }
        else if (name == "projector") {
            algo.Projector(HLRAlgo_Projector(projectorAxes(args)));
        }
        else if (name == "perspective") {
            algo.Projector(HLRAlgo_Projector(projectorAxes({args.begin() + 1, args.end()}), number(args.at(0))));
        }
        else if (name == "update") {
            algo.Update();
        }
        else if (name == "showAll") {
            first < 1 ? algo.ShowAll() : algo.ShowAll(first);
        }
        else if (name == "hideAll") {
            first < 1 ? algo.HideAll() : algo.HideAll(first);
        }
        else if (name == "hide") {
            const int second = integer(args.at(1));
            if (first < 1) {
                algo.Hide();
            }
            else if (second < 1) {
                algo.Hide(first);
            }
            else {
                algo.Hide(first, second);
            }
        }
        else if (name == "partialHide") {
            algo.PartialHide();
        }
        else if (name == "select") {
            first < 1 ? algo.Select() : algo.Select(first);
        }
        else if (name == "selectEdge") {
            algo.SelectEdge(first);
        }
        else if (name == "selectFace") {
            algo.SelectFace(first);
        }
        else if (name == "initEdgeStatus") {
            algo.InitEdgeStatus();
        }
        else {
            unknown(call);
        }
    }
}

TopTools_IndexedMapOfShape pipeSources(const Calls& calls)
{
    TopTools_IndexedMapOfShape sources;
    for (const auto& [name, args] : calls) {
        if (name == "spine" || name == "add" || name == "addAt") {
            TopExp::MapShapes(shape(args.at(0)), sources);
        }
    }
    return sources;
}

Reply replay(const std::string& algorithm, const Calls& calls, const std::string& document)
{
    static const std::map<std::string, Reply (*)(const Calls&)> algorithms {
        {"read", replayRead},
        {"stepSummary", replayStepSummary},
        {"document", replayDocument},
        {"tool", replayTool},
        {"write", replayWrite},
        {"shapeTool", replayShapeTool},
        {"mesh", replayMesh},
        {"splitShape", replaySplit},
        {"pipeShell", replayPipeShell},
        {"filling", replayFilling},
        {"unify", replayUnify},
        {"featurePrism", replayFeaturePrism},
        {"hiddenLines", replayHiddenLines},
        {"chamfer2d", replayChamfer2d},
        {"fillet2d", replayFillet2d},
        {"filletAlgo2d", replayFilletAlgo2d},
        {"anaFillet2d", replayAnaFillet2d},
        {"fix", replayFix},
        {"plate", replayPlate},
        {"polyLines", replayPolyLines},
        {"reshape", replayReshape},
    };
    try {
        if (algorithm == "writeDocument") {
            return replayDocumentWrite(calls, document);
        }
        return algorithms.at(algorithm)(calls);
    }
    catch (const Standard_Failure&) {
        Reply reply;
        reply.error = std::current_exception();
        return reply;
    }
}
}  // namespace Part::Occt
