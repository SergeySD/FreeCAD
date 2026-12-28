// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctCalls.h"

#include <cstring>
#include <type_traits>
#include <BRepMesh_IncrementalMesh.hxx>
#include <BRep_Builder.hxx>
#include <BRep_Tool.hxx>
#include <Poly_Polygon3D.hxx>
#include <Poly_PolygonOnTriangulation.hxx>
#include <Poly_Triangulation.hxx>
#include <Poly_TriangulationParameters.hxx>
#include <Standard_DomainError.hxx>
#include <TColStd_HArray1OfReal.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopLoc_Location.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Face.hxx>

namespace Part::Occt
{
namespace
{
using Mesh = Handle(Poly_Triangulation);
using Line = Handle(Poly_PolygonOnTriangulation);
using FreeLine = Handle(Poly_Polygon3D);

// Both sides have the same topology, so an index in these maps finds the same element. Shapes that
// differ only in their location share one mesh.
TopTools_IndexedMapOfShape elements(const TopoDS_Shape& shape, TopAbs_ShapeEnum type)
{
    TopTools_IndexedMapOfShape placed, bare;
    TopExp::MapShapes(shape, type, placed);
    for (const auto& element : placed) {
        bare.Add(element.Located(TopLoc_Location()).Oriented(TopAbs_FORWARD));
    }
    return bare;
}

TopTools_IndexedMapOfShape edgesOf(const TopoDS_Shape& face)
{
    TopTools_IndexedMapOfShape edges;
    TopExp::MapShapes(face, TopAbs_EDGE, edges);
    return edges;
}

Mesh meshOf(const TopoDS_Shape& face)
{
    TopLoc_Location location;
    return BRep_Tool::Triangulation(TopoDS::Face(face), location);
}

Line lineOf(const TopoDS_Shape& edge, const Mesh& mesh, TopAbs_Orientation side)
{
    return BRep_Tool::PolygonOnTriangulation(TopoDS::Edge(edge.Oriented(side)), mesh, {});
}

FreeLine freeLineOf(const TopoDS_Shape& edge, TopLoc_Location& location)
{
    return BRep_Tool::Polygon3D(TopoDS::Edge(edge), location);
}

// The worker is the same build on the same computer, so raw values are enough.
struct Writer
{
    std::string bytes;

    template<typename T>
    void put(T value)
    {
        static_assert(std::is_arithmetic_v<T>);
        bytes.append(reinterpret_cast<const char*>(&value), sizeof(value));  // NOLINT
    }

    void put(const gp_Pnt& point)
    {
        put(point.X());
        put(point.Y());
        put(point.Z());
    }
};

struct Reader
{
    const std::string& bytes;
    std::size_t position = 0;

    static void require(bool condition)
    {
        if (!condition) {
            throw Standard_DomainError("Malformed OCCT mesh");
        }
    }

    template<typename T>
    T get()
    {
        require(sizeof(T) <= bytes.size() - position);
        T value;
        std::memcpy(&value, bytes.data() + position, sizeof(T));
        position += sizeof(T);
        return value;
    }

    bool flag()
    {
        return get<char>() != 0;
    }

    // The items follow, so a wrong number cannot make a huge array.
    int count(std::size_t itemSize)
    {
        const int value = get<int>();
        require(value > 0 && std::size_t(value) <= (bytes.size() - position) / itemSize);
        return value;
    }

    int index(int last)
    {
        const int value = get<int>();
        require(value >= 1 && value <= last);
        return value;
    }

    gp_Pnt point()
    {
        const auto x = get<double>();
        const auto y = get<double>();
        const auto z = get<double>();
        return {x, y, z};
    }
};

void write(Writer& out, const Mesh& mesh)
{
    out.put(mesh->NbNodes());
    out.put(mesh->HasUVNodes());
    for (int i = 1; i <= mesh->NbNodes(); ++i) {
        out.put(mesh->Node(i));
        if (mesh->HasUVNodes()) {
            out.put(mesh->UVNode(i).X());
            out.put(mesh->UVNode(i).Y());
        }
    }
    out.put(mesh->NbTriangles());
    for (int i = 1; i <= mesh->NbTriangles(); ++i) {
        int nodes[3];
        mesh->Triangle(i).Get(nodes[0], nodes[1], nodes[2]);
        for (int node : nodes) {
            out.put(node);
        }
    }
    out.put(mesh->Deflection());
    const auto& used = mesh->Parameters();
    out.put(!used.IsNull());
    if (!used.IsNull()) {
        out.put(used->Deflection());
        out.put(used->Angle());
        out.put(used->MinSize());
    }
}

Mesh readMesh(Reader& in)
{
    const int nodes = in.count(3 * sizeof(double));
    const bool uv = in.flag();
    std::vector<gp_Pnt> points;
    std::vector<gp_Pnt2d> uvPoints;
    for (int i = 0; i < nodes; ++i) {
        points.push_back(in.point());
        if (uv) {
            const auto u = in.get<double>();
            const auto v = in.get<double>();
            uvPoints.emplace_back(u, v);
        }
    }
    const int triangles = in.count(3 * sizeof(int));
    Mesh mesh = new Poly_Triangulation(nodes, triangles, uv);
    for (int i = 1; i <= nodes; ++i) {
        mesh->SetNode(i, points[i - 1]);
        if (uv) {
            mesh->SetUVNode(i, uvPoints[i - 1]);
        }
    }
    for (int i = 1; i <= triangles; ++i) {
        const int a = in.index(nodes);
        const int b = in.index(nodes);
        const int c = in.index(nodes);
        mesh->SetTriangle(i, Poly_Triangle(a, b, c));
    }
    mesh->Deflection(in.get<double>());
    if (in.flag()) {
        const auto deflection = in.get<double>();
        const auto angle = in.get<double>();
        const auto minSize = in.get<double>();
        mesh->Parameters(new Poly_TriangulationParameters(deflection, angle, minSize));
    }
    return mesh;
}

void write(Writer& out, const Line& line)
{
    out.put(line->NbNodes());
    out.put(line->HasParameters());
    for (int i = 1; i <= line->NbNodes(); ++i) {
        out.put(line->Node(i));
        if (line->HasParameters()) {
            out.put(line->Parameter(i));
        }
    }
    out.put(line->Deflection());
}

Line readLine(Reader& in, int nodesOfMesh)
{
    const int nodes = in.count(sizeof(int));
    const bool parameters = in.flag();
    Line line = new Poly_PolygonOnTriangulation(nodes, parameters);
    for (int i = 1; i <= nodes; ++i) {
        line->SetNode(i, in.index(nodesOfMesh));
        if (parameters) {
            line->SetParameter(i, in.get<double>());
        }
    }
    line->Deflection(in.get<double>());
    return line;
}

void write(Writer& out, const FreeLine& line)
{
    out.put(line->NbNodes());
    out.put(line->HasParameters());
    for (int i = 1; i <= line->NbNodes(); ++i) {
        out.put(line->Nodes().Value(i));
        if (line->HasParameters()) {
            out.put(line->Parameters().Value(i));
        }
    }
    out.put(line->Deflection());
}

FreeLine readFreeLine(Reader& in)
{
    const int nodes = in.count(3 * sizeof(double));
    const bool parameters = in.flag();
    FreeLine line = new Poly_Polygon3D(nodes, parameters);
    for (int i = 1; i <= nodes; ++i) {
        line->ChangeNodes().SetValue(i, in.point());
        if (parameters) {
            line->ChangeParameters().SetValue(i, in.get<double>());
        }
    }
    line->Deflection(in.get<double>());
    return line;
}
}  // namespace

bool isMeshed(const TopoDS_Shape& shape, const IMeshTools_Parameters& parameters)
{
    if (TopExp_Explorer(shape, TopAbs_EDGE, TopAbs_FACE).More()) {
        return false;
    }
    const auto faces = elements(shape, TopAbs_FACE);
    for (const auto& face : faces) {
        const auto mesh = meshOf(face);
        if (mesh.IsNull() || mesh->Parameters().IsNull()
            || mesh->Parameters()->Deflection() != parameters.Deflection
            || mesh->Parameters()->Angle() != parameters.Angle) {
            return false;
        }
    }
    return true;
}

Calls describeMesh(const TopoDS_Shape& shape, const IMeshTools_Parameters& parameters)
{
    Calls calls {
        {"mesh",
         {shape,
          parameters.Deflection,
          parameters.Angle,
          parameters.Relative,
          parameters.InParallel,
          parameters.AllowQualityDecrease}}
    };
    // OCCT keeps a mesh that is good enough. The shape format does not have the values for that.
    const auto faces = elements(shape, TopAbs_FACE);
    for (int i = 1; i <= faces.Extent(); ++i) {
        const auto mesh = meshOf(faces(i));
        if (!mesh.IsNull() && !mesh->Parameters().IsNull()) {
            const auto& used = mesh->Parameters();
            calls.push_back({"used", {i, used->Deflection(), used->Angle(), used->MinSize()}});
        }
    }
    return calls;
}

Reply replayMesh(const Calls& calls)
{
    const auto& args = calls.at(0).args;
    const auto& shape = std::get<TopoDS_Shape>(args.at(0));
    IMeshTools_Parameters parameters;
    parameters.Deflection = std::get<double>(args.at(1));
    parameters.Angle = std::get<double>(args.at(2));
    parameters.Relative = std::get<bool>(args.at(3));
    parameters.InParallel = std::get<bool>(args.at(4));
    parameters.AllowQualityDecrease = std::get<bool>(args.at(5));

    const auto faces = elements(shape, TopAbs_FACE);
    const auto edges = elements(shape, TopAbs_EDGE);
    for (std::size_t i = 1; i < calls.size(); ++i) {
        const auto& used = calls[i].args;
        const auto number = [&](std::size_t k) {
            return std::get<double>(used.at(k));
        };
        if (const auto mesh = meshOf(faces(std::get<int>(used.at(0)))); !mesh.IsNull()) {
            mesh->Parameters(new Poly_TriangulationParameters(number(1), number(2), number(3)));
        }
    }
    std::vector<Mesh> meshes;
    std::vector<FreeLine> lines;
    TopLoc_Location location;
    for (const auto& face : faces) {
        meshes.push_back(meshOf(face));
    }
    for (const auto& edge : edges) {
        lines.push_back(freeLineOf(edge, location));
    }

    BRepMesh_IncrementalMesh(shape, parameters);

    Writer out;
    out.put(faces.Extent());
    out.put(edges.Extent());
    for (int i = 1; i <= faces.Extent(); ++i) {
        const auto mesh = meshOf(faces(i));
        const bool changed = mesh != meshes[i - 1];
        out.put(changed);
        if (!changed) {
            continue;
        }
        out.put(!mesh.IsNull());
        if (mesh.IsNull()) {
            continue;
        }
        write(out, mesh);
        for (const auto& edge : edgesOf(faces(i))) {
            const auto line = lineOf(edge, mesh, TopAbs_FORWARD);
            const auto seam = lineOf(edge, mesh, TopAbs_REVERSED);
            out.put(!line.IsNull());
            if (!line.IsNull()) {
                write(out, line);
                out.put(!seam.IsNull() && seam != line);
                if (!seam.IsNull() && seam != line) {
                    write(out, seam);
                }
            }
        }
    }
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto line = freeLineOf(edges(i), location);
        const bool changed = line != lines[i - 1];
        out.put(changed);
        if (changed) {
            out.put(!line.IsNull());
            if (!line.IsNull()) {
                write(out, line);
            }
        }
    }
    return {.document = std::move(out.bytes)};
}

void applyMesh(const TopoDS_Shape& shape, const std::string& document)
{
    struct NewLine
    {
        TopoDS_Edge edge;
        Line line;
        Line seam;
    };
    struct NewMesh
    {
        TopoDS_Face face;
        Mesh mesh;
        std::vector<NewLine> lines;
    };
    std::vector<NewMesh> meshes;
    std::vector<std::pair<TopoDS_Edge, FreeLine>> freeLines;

    // Read all before the first change, so that a malformed reply leaves the shape as it is.
    Reader in {document};
    const auto faces = elements(shape, TopAbs_FACE);
    const auto edges = elements(shape, TopAbs_EDGE);
    Reader::require(in.get<int>() == faces.Extent());
    Reader::require(in.get<int>() == edges.Extent());
    for (const auto& face : faces) {
        if (!in.flag()) {
            continue;
        }
        auto& added = meshes.emplace_back();
        added.face = TopoDS::Face(face);
        if (!in.flag()) {
            continue;
        }
        added.mesh = readMesh(in);
        for (const auto& edge : edgesOf(face)) {
            if (in.flag()) {
                auto& line = added.lines.emplace_back();
                line.edge = TopoDS::Edge(edge.Oriented(TopAbs_FORWARD));
                line.line = readLine(in, added.mesh->NbNodes());
                if (in.flag()) {
                    line.seam = readLine(in, added.mesh->NbNodes());
                }
            }
        }
    }
    for (const auto& edge : edges) {
        if (in.flag()) {
            freeLines.emplace_back(TopoDS::Edge(edge), in.flag() ? readFreeLine(in) : FreeLine());
        }
    }
    Reader::require(in.position == document.size());

    BRep_Builder builder;
    for (const auto& [face, mesh, lines] : meshes) {
        if (const auto old = meshOf(face); !old.IsNull()) {
            for (const auto& edge : edgesOf(face)) {
                builder.UpdateEdge(TopoDS::Edge(edge), Line(), old, TopLoc_Location());
            }
        }
        builder.UpdateFace(face, mesh);
        for (const auto& [edge, line, seam] : lines) {
            if (seam.IsNull()) {
                builder.UpdateEdge(edge, line, mesh, TopLoc_Location());
            }
            else {
                builder.UpdateEdge(edge, line, seam, mesh, TopLoc_Location());
            }
        }
    }
    for (const auto& [edge, line] : freeLines) {
        builder.UpdateEdge(edge, line, TopLoc_Location());
    }
}
}  // namespace Part::Occt
