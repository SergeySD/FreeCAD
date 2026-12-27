// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Geometry.h"

#include <algorithm>
#include <cmath>
#include <boost/crc.hpp>
#include <sstream>
#include <BinTools_ShapeSet.hxx>
#include <Geom_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <Precision.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepFilletAPI_MakeChamfer.hxx>
#include <BRep_Tool.hxx>
#include <BRepTools_History.hxx>
#include <BRep_Builder.hxx>
#include <BRepAlgoAPI_BooleanOperation.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepAlgo_Image.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <OSD_Parallel.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopExp_Explorer.hxx>
#include <Standard_Failure.hxx>
#include <TopExp.hxx>
#include <TopoDS.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopTools_MapOfShape.hxx>
#include <Mod/Part/App/BRepOffsetAPI_MakeOffsetFix.h>

namespace OcctWorker
{
namespace
{
int index(const Json& value, int maximum, int minimum = 1)
{
    require(value.is_number_integer() && value >= minimum && value <= maximum);
    return value.get<int>();
}

Json reference(BinTools_ShapeSet& set, const TopoDS_Shape& shape)
{
    require(!shape.IsNull());
    const int id = set.Add(shape);
    return {id, set.Locations().Index(shape.Location()), int(shape.Orientation()), int(shape.ShapeType())};
}

TopoDS_Shape resolve(BinTools_ShapeSet& set, const Json& ref)
{
    require(ref.is_array() && ref.size() == 4);
    auto shape = set.Shape(index(ref[0], set.NbShapes()));
    shape.Location(set.Locations().Location(index(ref[1], set.Locations().NbLocations(), 0)));
    shape.Orientation(static_cast<TopAbs_Orientation>(index(ref[2], TopAbs_EXTERNAL, 0)));
    require(index(ref[3], TopAbs_VERTEX, 0) == shape.ShapeType());
    return shape;
}

std::string serialize(BinTools_ShapeSet& set)
{
    LimitedBuffer buffer(maxGeometry);
    std::ostream out(&buffer);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    set.SetFormatNb(3);
    set.Write(out);
    require(out.good());
    return std::move(buffer.bytes);
}

void deserialize(const std::string& bytes, BinTools_ShapeSet& set)
{
    require(!bytes.empty());
    std::istringstream in(bytes);
    set.Read(in);
    require(!in.fail() && set.NbShapes() > 0 && in.peek() == std::char_traits<char>::eof());
}

// Bound the number of JSON nodes while assembling the frame. Charge the
// minimum compact wire size per entry, then enforce exact bytes in encode().
struct MetadataBudget
{
    std::size_t remaining = maxMetadata;

    void charge(std::size_t bytes)
    {
        if (bytes > remaining) {
            throw Error(Failure::Limit, "OCCT metadata exceeds size limit");
        }
        remaining -= bytes;
    }
};

bool isElement(const TopoDS_Shape& shape)
{
    const auto type = shape.ShapeType();
    return type == TopAbs_VERTEX || type == TopAbs_EDGE || type == TopAbs_FACE;
}

// A loose maker can add curves to the source edges. That moves the location numbers, but not the
// shape numbers, and verifyGeometry() still compares the located geometry.
bool sameReference(const Json& a, const Json& b, bool loose)
{
    return a == b
        || (loose && a.is_array() && b.is_array() && a.size() == 4 && b.size() == 4 && a[0] == b[0]
            && a[2] == b[2] && a[3] == b[3]);
}

bool sameReferences(const Json& a, const Json& b, bool loose)
{
    return a.is_array() && b.is_array()
        && std::equal(a.begin(), a.end(), b.begin(), b.end(), [loose](const Json& x, const Json& y) {
               return sameReference(x, y, loose);
           });
}

// The order defines message-local IDs. Never match shapes by coordinates.
struct Table
{
    TopTools_IndexedMapOfShape items;

    explicit Table(const TopoDS_Shape& root)
    {
        append(root);
    }

    void append(const TopoDS_Shape& root)
    {
        for (auto type : {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE}) {
            TopExp::MapShapes(root, type, items);
        }
    }

    Json encode(BinTools_ShapeSet& set, MetadataBudget& budget) const
    {
        budget.charge(9ULL * items.Extent());
        Json refs = Json::array();
        for (int i = 1; i <= items.Extent(); ++i) {
            refs.push_back(reference(set, items(i)));
        }
        return refs;
    }

    void verify(BinTools_ShapeSet& set, const Json& refs) const
    {
        require(refs.is_array() && refs.size() == std::size_t(items.Extent()));
        for (int i = 1; i <= items.Extent(); ++i) {
            require(items(i).IsEqual(resolve(set, refs[i - 1])));
        }
    }

    // Some makers also report shapes that are not in the result. Element names count them, so
    // with a shape set send a placeholder for each, or the shape itself above the face level.
    Json targets(const TopTools_ListOfShape& shapes, MetadataBudget& budget,
                 BinTools_ShapeSet* set = nullptr) const
    {
        budget.charge(5ULL * shapes.Size());
        Json ids = Json::array();
        for (const auto& shape : shapes) {
            const int id = items.FindIndex(shape);
            if (id == 0 && set) {
                if (isElement(shape)) {
                    ids.push_back({0, 0});
                }
                else {
                    budget.charge(4);
                    ids.push_back(reference(*set, shape));
                }
                continue;
            }
            require(id > 0);
            ids.push_back({id, int(shape.Orientation())});
        }
        return ids;
    }

    Shapes targets(const Json& refs, BinTools_ShapeSet* set = nullptr) const
    {
        require(refs.is_array());
        Shapes shapes;
        for (const auto& ref : refs) {
            if (set && ref.is_array() && ref.size() == 4) {
                shapes.push_back(resolve(*set, ref));
                require(!isElement(shapes.back()));
                continue;
            }
            if (set && ref == Json {0, 0}) {
                TopoDS_Vertex absent;
                BRep_Builder().MakeVertex(absent);
                shapes.push_back(absent);
                continue;
            }
            require(ref.is_array() && ref.size() == 2);
            const auto orientation = static_cast<TopAbs_Orientation>(index(ref[1], TopAbs_EXTERNAL, 0));
            shapes.push_back(items(index(ref[0], items.Extent())).Oriented(orientation));
        }
        return shapes;
    }
};

// Correlate the complete original payload, including trims and spline
// details between samples. OCCT may change its binary representation later.
std::uint32_t sourceChecksum(const std::string& geometry)
{
    boost::crc_32_type crc;
    crc.process_bytes(geometry.data(), geometry.size());
    return crc.checksum();
}

// Validate already matched IDs, never search for a nearby replacement.
// BinTools can renormalize directions and change signed zeros on a read.
// Compare located geometry in model units, independent of those details.
void verifyEntity(const TopoDS_Shape& expected, const TopoDS_Shape& actual)
{
    require(expected.ShapeType() == actual.ShapeType());
    const auto samePoint = [](const gp_Pnt& a, const gp_Pnt& b) {
        require(a.IsEqual(b, Precision::Confusion()));
    };
    if (expected.ShapeType() == TopAbs_VERTEX) {
        samePoint(BRep_Tool::Pnt(TopoDS::Vertex(expected)), BRep_Tool::Pnt(TopoDS::Vertex(actual)));
        return;
    }

    // Evaluate infinite directions near the origin instead of at RealLast.
    const auto parameter = [](double lo, double hi, double t) {
        if (Precision::IsInfinite(lo)) {
            lo = Precision::IsInfinite(hi) ? -1.0 : hi - 1.0;
        }
        if (Precision::IsInfinite(hi)) {
            hi = lo + 2.0;
        }
        return std::lerp(lo, hi, t);
    };
    if (expected.ShapeType() == TopAbs_EDGE) {
        const auto& a = TopoDS::Edge(expected);
        const auto& b = TopoDS::Edge(actual);
        require(BRep_Tool::Degenerated(a) == BRep_Tool::Degenerated(b));
        double first, last, otherFirst, otherLast;
        const auto ca = BRep_Tool::Curve(a, first, last);
        const auto cb = BRep_Tool::Curve(b, otherFirst, otherLast);
        require(ca.IsNull() == cb.IsNull());
        if (!ca.IsNull()) {
            require(ca->DynamicType() == cb->DynamicType());
            require(first == otherFirst && last == otherLast);
            for (double t : {0.0, 0.25, 0.5, 0.75, 1.0}) {
                const auto u = parameter(first, last, t);
                samePoint(ca->Value(u), cb->Value(u));
            }
        }
        return;
    }

    const BRepAdaptor_Surface a(TopoDS::Face(expected));
    const BRepAdaptor_Surface b(TopoDS::Face(actual));
    require(a.GetType() == b.GetType());
    for (double s : {0.0, 0.5, 1.0}) {
        const auto u = parameter(a.FirstUParameter(), a.LastUParameter(), s);
        for (double t : {0.0, 0.5, 1.0}) {
            const auto v = parameter(a.FirstVParameter(), a.LastVParameter(), t);
            samePoint(a.Value(u, v), b.Value(u, v));
        }
    }
}

void verifyGeometry(const Frame& input, const Table& returned)
{
    BinTools_ShapeSet set;
    deserialize(input.geometry, set);
    const Table expected(resolve(set, input.metadata.at("base")));
    require(expected.items.Extent() == returned.items.Extent());
    for (int i = 1; i <= expected.items.Extent(); ++i) {
        verifyEntity(expected.items(i), returned.items(i));
    }
}

Json operandRefs(BinTools_ShapeSet& set, const TopoDS_Shape& group, MetadataBudget& budget)
{
    budget.charge(9ULL * group.NbChildren());
    Json refs = Json::array();
    for (TopoDS_Iterator it(group); it.More(); it.Next()) {
        refs.push_back(reference(set, it.Value()));
    }
    return refs;
}

// Validate in place instead of constructing a second array of operand references.
void verifyOperands(BinTools_ShapeSet& set, const TopoDS_Shape& group, const Json& refs)
{
    require(refs.is_array() && refs.size() == std::size_t(group.NbChildren()));
    std::size_t i = 0;
    for (TopoDS_Iterator it(group); it.More(); it.Next()) {
        require(refs[i++] == reference(set, it.Value()));
    }
}

bool isBoolean(const Json& op)
{
    return op == "cut" || op == "fuse" || op == "common" || op == "section";
}

// These makers report history outside of their result.
bool isLoose(const Json& op)
{
    return op == "wireOffset" || op == "loft";
}

template<class Maker>
Frame finish(const Frame& input, const TopoDS_Shape& base, const Table& sources, Maker& maker,
             const BRepAlgo_Image* offsetImages = nullptr)
{
    const auto result = maker.Shape();
    if (result.IsNull()) {
        return failure(input.id, Failure::Model);
    }
    try {
        MetadataBudget budget;
        budget.charge(70ULL * sources.items.Extent());
        Table outputs(result);
        BinTools_ShapeSet shared;
        Json reply = {{"status", "OK"}, {"sourceCrc", sourceChecksum(input.geometry)}};
        // Register all source locations before the result contributes new
        // locations. Otherwise source reference IDs can drift (issue 25134).
        reply["base"] = reference(shared, base);
        reply["sources"] = sources.encode(shared, budget);
        if (input.metadata.contains("operands")) {
            reply["operands"] = operandRefs(shared, base, budget);
        }
        reply["result"] = reference(shared, result);
        reply["outputs"] = outputs.encode(shared, budget);
        auto& rows = reply["history"] = Json::array();
        auto* loose = isLoose(input.metadata.at("operation")) ? &shared : nullptr;
        for (int i = 1; i <= sources.items.Extent(); ++i) {
            const auto& source = sources.items(i);
            // IsDeleted alone can report a retained vertex as deleted. Direct
            // membership in the output is authoritative for unchanged entities.
            const bool retained = outputs.items.Contains(source);
            rows.push_back({
                {"source", i},
                {"modified", outputs.targets(maker.Modified(source), budget, loose)},
                {"generated", outputs.targets(maker.Generated(source), budget, loose)},
                {"unchanged", retained},
                {"deleted", !retained && maker.IsDeleted(source)}
            });
            if (offsetImages && source.ShapeType() == TopAbs_EDGE && offsetImages->HasImage(source)) {
                rows.back()["offsetEdges"] = outputs.targets(offsetImages->Image(source), budget);
            }
        }
        return {input.id, std::move(reply), serialize(shared)};
    }
    catch (const Standard_Failure&) {
        return failure(input.id, Failure::History);
    }
}

// Match the compound-cut semantics of FCBRepAlgoAPI_BooleanOperation without
// linking the worker to FreeCAD or installing in-process signal handlers.
class BooleanBuilder final: public BRepAlgoAPI_BooleanOperation
{
    BRepTools_History combined;
    TopTools_IndexedMapOfShape removed;
    bool compoundCut = false;

    void collect(const TopTools_ListOfShape& originalTools)
    {
        // Sibling cuts are independent. Union their images, never compose them.
        // Like the local cut, do not trace a compound tool through its fusion:
        // other names would break the links of saved documents.
        const auto& branch = *History();
        // Visit only this leaf and the original tools. After a fuse, myTools
        // contains intermediate shapes that have no IDs in the request.
        Table inputs(myArguments.First());
        for (const auto& tool : originalTools) {
            inputs.append(tool);
        }
        for (int i = 1; i <= inputs.items.Extent(); ++i) {
            const auto& source = inputs.items(i);
            for (const auto& image : branch.Modified(source)) {
                if (!combined.Modified(source).Contains(image)) {
                    combined.AddModified(source, image);
                }
            }
            for (const auto& image : branch.Generated(source)) {
                if (!combined.Generated(source).Contains(image)) {
                    combined.AddGenerated(source, image);
                }
            }
            if (branch.IsRemoved(source)) {
                removed.Add(source);
            }
        }
    }

    void appendTools(const TopoDS_Shape& tool)
    {
        for (TopoDS_Iterator it(tool); it.More(); it.Next()) {
            if (it.Value().ShapeType() == TopAbs_COMPOUND) {
                appendTools(it.Value());
            }
            else {
                myTools.Append(it.Value());
            }
        }
    }

public:
    const TopTools_ListOfShape& Modified(const TopoDS_Shape& source) override
    {
        return compoundCut ? combined.Modified(source) : BRepAlgoAPI_BooleanOperation::Modified(source);
    }

    const TopTools_ListOfShape& Generated(const TopoDS_Shape& source) override
    {
        return compoundCut ? combined.Generated(source) : BRepAlgoAPI_BooleanOperation::Generated(source);
    }

    bool IsDeleted(const TopoDS_Shape& source) override
    {
        return compoundCut ? removed.Contains(source) && combined.Modified(source).IsEmpty()
                           : BRepAlgoAPI_BooleanOperation::IsDeleted(source);
    }

    void perform(const TopTools_ListOfShape& originalTools)
    {
        if (myOperation != BOPAlgo_CUT) {
            Build();
            return;
        }
        const auto original = myArguments;
        if (myTools.Size() == 1 && myTools.First().ShapeType() == TopAbs_COMPOUND) {
            const auto tools = myTools;
            myTools.Clear();
            appendTools(tools.First());
            if (myTools.Size() >= 2) {
                myArguments.Clear();
                myArguments.Append(myTools.First());
                myTools.RemoveFirst();
                myOperation = BOPAlgo_FUSE;
                Build();
                myOperation = BOPAlgo_CUT;
                myArguments = original;
                if (!IsDone()) {
                    return;
                }
                myTools.Clear();
                appendTools(myShape);
            }
            require(!myTools.IsEmpty());
            perform(originalTools);
            myTools = tools;
        }
        else if (original.First().ShapeType() == TopAbs_COMPOUND) {
            compoundCut = true;
            BRep_Builder builder;
            TopoDS_Compound compound;
            builder.MakeCompound(compound);
            for (TopoDS_Iterator it(original.First()); it.More(); it.Next()) {
                myArguments.Clear();
                myArguments.Append(it.Value());
                perform(originalTools);
                if (!IsDone()) {
                    return;
                }
                builder.Add(compound, myShape);
            }
            myArguments = original;
            myShape = compound;
        }
        else {
            Build();
            if (compoundCut && IsDone()) {
                try {
                    collect(originalTools);
                }
                catch (const Standard_Failure&) {
                    throw Error(Failure::History, "OCCT history extraction failed");
                }
            }
        }
    }
};

Frame construct(const Frame& input, const TopoDS_Shape& base, const Table& sources)
{
    const auto& data = input.metadata;
    const auto& op = data.at("operation");
    if (op == "offset") {
        const double distance = data.at("offsetMm");
        const double tolerance = data.at("toleranceMm");
        const bool intersection = data.at("intersection");
        const bool selfIntersection = data.at("selfIntersection");
        const auto mode = static_cast<BRepOffset_Mode>(index(data.at("mode"), 2, 0));
        const auto join = static_cast<GeomAbs_JoinType>(index(data.at("join"), 2, 0));
        require(std::isfinite(distance) && std::isfinite(tolerance) && tolerance > 0);
        BRepOffsetAPI_MakeOffsetShape maker;
        maker.PerformByJoin(base, distance, tolerance, mode, intersection, selfIntersection, join);
        if (!maker.IsDone()) {
            return failure(input.id, Failure::Model);
        }
        const bool fill = data.at("fill");
        return finish(input, base, sources, maker,
                      fill ? &maker.MakeOffset().OffsetEdgesFromShapes() : nullptr);
    }
    if (isBoolean(op)) {
        require(base.ShapeType() == TopAbs_COMPOUND && base.NbChildren() >= 2);
        const double fuzzy = data.at("fuzzyMm");
        require(std::isfinite(fuzzy) && fuzzy >= 0);
        TopTools_ListOfShape arguments, tools;
        TopoDS_Iterator it(base);
        arguments.Append(it.Value());
        for (it.Next(); it.More(); it.Next()) {
            tools.Append(it.Value());
        }
        OSD_Parallel::SetUseOcctThreads(Standard_True);
        const auto prepare = [&](BRepAlgoAPI_BooleanOperation& maker) {
            maker.SetRunParallel(Standard_True);
            // Preserve the input shape table, including locations and p-curves.
            maker.SetNonDestructive(Standard_True);
            maker.SetArguments(arguments);
            maker.SetTools(tools);
            if (fuzzy > 0) {
                maker.SetFuzzyValue(fuzzy);
            }
        };
        if (op == "section") {
            const bool approximation = data.at("approximation");
            BRepAlgoAPI_Section maker;
            prepare(maker);
            maker.Approximation(approximation);
            maker.Build();
            if (!maker.IsDone()) {
                return failure(input.id, Failure::Model);
            }
            return finish(input, base, sources, maker);
        }
        BooleanBuilder maker;
        maker.SetOperation(op == "cut" ? BOPAlgo_CUT : op == "fuse" ? BOPAlgo_FUSE : BOPAlgo_COMMON);
        prepare(maker);
        maker.perform(tools);
        if (!maker.IsDone()) {
            return failure(input.id, Failure::Model);
        }
        return finish(input, base, sources, maker);
    }
    if (op == "wireOffset") {
        require(base.ShapeType() == TopAbs_COMPOUND);
        const double distance = data.at("offsetMm");
        const auto join = static_cast<GeomAbs_JoinType>(index(data.at("join"), 2, 0));
        const bool openResult = data.at("openResult");
        const bool planar = data.at("planar");
        require(std::isfinite(distance));
        TopoDS_Iterator it(base);
        if (data.at("source").get<bool>()) {
            require(it.More());
            it.Next();
        }
        const auto run = [&](auto& maker) {
            require(it.More());
            for (; it.More(); it.Next()) {
                require(it.Value().ShapeType() == TopAbs_WIRE);
                maker.AddWire(TopoDS::Wire(it.Value()));
            }
            maker.Perform(distance);
            return finish(input, base, sources, maker);
        };
        if (data.at("resetPlacement").get<bool>()) {
            require(!planar);
            Part::BRepOffsetAPI_MakeOffsetFix maker(join, openResult);
            return run(maker);
        }
        BRepOffsetAPI_MakeOffset maker;
        if (planar) {
            const TopoDS_Face plane = BRepBuilderAPI_MakeFace(gp_Pln(gp::Origin(), gp::DZ()));
            maker = BRepOffsetAPI_MakeOffset(plane);
        }
        maker.Init(join, openResult);
        return run(maker);
    }
    if (op == "loft") {
        require(base.ShapeType() == TopAbs_COMPOUND && base.NbChildren() >= 2);
        BRepOffsetAPI_ThruSections maker(data.at("solid").get<bool>(), /*ruled=*/Standard_True);
        for (TopoDS_Iterator it(base); it.More(); it.Next()) {
            require(it.Value().ShapeType() == TopAbs_WIRE);
            maker.AddWire(TopoDS::Wire(it.Value()));
        }
        maker.Build();
        return finish(input, base, sources, maker);
    }
    const bool chamfer = data.at("operation") == "chamfer";
    require(chamfer || data.at("operation") == "fillet");
    const auto& edges = data.at("edges");
    require(edges.is_array() && !edges.empty());
    const auto& pairs = data.at("sizes");
    require(pairs.is_array() && pairs.size() == edges.size());
    // Only OCCT judges the values, so that the result matches a local run.
    Sizes sizes;
    for (const auto& pair : pairs) {
        require(pair.is_array() && pair.size() == 2);
        sizes.emplace_back(pair[0].get<double>(), pair[1].get<double>());
        require(std::isfinite(sizes.back().first) && std::isfinite(sizes.back().second));
    }
    Shapes selected;
    for (const auto& edge : edges) {
        require(edge.is_array() && edge.size() == 2);
        auto shape = sources.items(index(edge[0], sources.items.Extent()));
        require(shape.ShapeType() == TopAbs_EDGE);
        shape.Orientation(static_cast<TopAbs_Orientation>(index(edge[1], TopAbs_EXTERNAL, 0)));
        selected.push_back(shape);
    }

    if (chamfer) {
        const auto faces = sources.targets(data.at("faces"));
        require(faces.size() == selected.size());
        const bool byAngle = data.at("byAngle");
        BRepFilletAPI_MakeChamfer maker(base);
        for (std::size_t i = 0; i < selected.size(); ++i) {
            require(faces[i].ShapeType() == TopAbs_FACE);
            const auto& face = TopoDS::Face(faces[i]);
            const auto& edge = TopoDS::Edge(selected[i]);
            TopExp_Explorer it(face, TopAbs_EDGE);
            while (it.More() && !it.Current().IsSame(edge)) {
                it.Next();
            }
            require(it.More());
            const auto [first, second] = sizes[i];
            if (byAngle) {
                maker.AddDA(first, second, edge, face);
            }
            else {
                maker.Add(first, second, edge, face);
            }
        }
        return finish(input, base, sources, maker);
    }
    BRepFilletAPI_MakeFillet maker(base);
    for (std::size_t i = 0; i < selected.size(); ++i) {
        maker.Add(sizes[i].first, sizes[i].second, TopoDS::Edge(selected[i]));
    }
    return finish(input, base, sources, maker);
}

Frame build(const Frame& input)
{
    const auto& data = input.metadata;
    BinTools_ShapeSet set;
    deserialize(input.geometry, set);
    const auto base = resolve(set, data.at("base"));
    Table sources(base);
    sources.verify(set, data.at("sources"));
    if (isBoolean(data.at("operation")) || isLoose(data.at("operation"))) {
        verifyOperands(set, base, data.at("operands"));
    }
    try {
        return construct(input, base, sources);
    }
    catch (const Standard_Failure&) {
        return failure(input.id, Failure::Model);
    }
}

Frame encodeSource(std::uint64_t id, const TopoDS_Shape& base, Json data,
                   const Shapes& edges = {}, const Sizes& sizes = {}, const Shapes& faces = {})
{
    require(!base.IsNull());
    BinTools_ShapeSet set;
    Table sources(base);
    data["base"] = reference(set, base);
    MetadataBudget budget;
    data["sources"] = sources.encode(set, budget);
    if (data.contains("operands")) {
        data["operands"] = operandRefs(set, base, budget);
    }
    auto select = [&](const Shapes& shapes, TopAbs_ShapeEnum kind) {
        Json refs = Json::array();
        budget.charge(5ULL * shapes.size());
        for (const auto& shape : shapes) {
            require(!shape.IsNull() && shape.ShapeType() == kind);
            const int key = sources.items.FindIndex(shape);
            require(key > 0);
            refs.push_back({key, int(shape.Orientation())});
        }
        return refs;
    };
    if (!edges.empty()) {
        data["edges"] = select(edges, TopAbs_EDGE);
        budget.charge(9ULL * sizes.size());
        auto& pairs = data["sizes"] = Json::array();
        for (const auto& [first, second] : sizes) {
            require(std::isfinite(first) && std::isfinite(second));
            pairs.push_back({first, second});
        }
    }
    if (!faces.empty()) {
        data["faces"] = select(faces, TopAbs_FACE);
    }
    return {id, std::move(data), serialize(set)};
}
}  // namespace

namespace
{
TopoDS_Compound compound(const Shapes& operands)
{
    BRep_Builder builder;
    TopoDS_Compound group;
    builder.MakeCompound(group);
    for (const auto& shape : operands) {
        require(!shape.IsNull());
        // Adding a child freezes its shared TShape. Preserve the caller's flag.
        struct RestoreFree
        {
            TopoDS_Shape child;
            bool wasFree;
            ~RestoreFree()
            {
                child.Free(wasFree);
            }
        };
        RestoreFree guard {shape, shape.Free()};
        builder.Add(group, guard.child);
    }
    return group;
}
}  // namespace

Frame booleanRequest(std::uint64_t id, const Shapes& operands, BooleanOp op, double fuzzy,
                     bool approximation)
{
    require(operands.size() >= 2 && std::isfinite(fuzzy) && fuzzy >= 0);
    const char* name = op == BooleanOp::Cut ? "cut"
        : op == BooleanOp::Fuse             ? "fuse"
        : op == BooleanOp::Common           ? "common"
                                            : "section";
    Json data = {{"operation", name}, {"fuzzyMm", fuzzy}, {"operands", nullptr}};
    if (op == BooleanOp::Section) {
        data["approximation"] = approximation;
    }
    return encodeSource(id, compound(operands), std::move(data));
}

Frame wireOffsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& wires,
                        const WireOffset& params)
{
    require(!wires.empty() && std::isfinite(params.distance));
    Shapes operands;
    if (!source.IsNull()) {
        operands.push_back(source);
    }
    operands.insert(operands.end(), wires.begin(), wires.end());
    return encodeSource(id, compound(operands),
                        {{"operation", "wireOffset"}, {"offsetMm", params.distance},
                         {"join", params.join}, {"openResult", params.openResult},
                         {"planar", params.planar}, {"resetPlacement", params.resetPlacement},
                         {"source", !source.IsNull()}, {"operands", nullptr}});
}

Frame loftRequest(std::uint64_t id, const Shapes& wires, bool solid)
{
    require(wires.size() >= 2);
    return encodeSource(id, compound(wires),
                        {{"operation", "loft"}, {"solid", solid}, {"operands", nullptr}});
}

Frame offsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Offset& params)
{
    Json data = {{"operation", "offset"}, {"offsetMm", params.distance},
                 {"toleranceMm", params.tolerance}, {"intersection", params.intersection},
                 {"selfIntersection", params.selfIntersection}, {"mode", params.mode},
                 {"join", params.join}, {"fill", params.fill}};
    return encodeSource(id, source, std::move(data));
}

Frame request(std::uint64_t id, const TopoDS_Shape& base, const Shapes& edges, const Sizes& radii)
{
    require(!edges.empty() && radii.size() == edges.size());
    return encodeSource(id, base, {{"operation", "fillet"}}, edges, radii);
}

Frame chamferRequest(std::uint64_t id, const TopoDS_Shape& base, const Shapes& edges,
                     const Sizes& sizes, const Chamfer& params)
{
    require(!edges.empty() && params.faces.size() == edges.size()
            && sizes.size() == edges.size());
    return encodeSource(id, base, {{"operation", "chamfer"}, {"byAngle", params.byAngle}}, edges,
                        sizes, params.faces);
}

Frame execute(const Frame& input)
{
    try {
        return build(input);
    }
    catch (const Json::exception&) {
        return failure(input.id, Failure::Invalid);
    }
    catch (const Standard_Failure&) {
        return failure(input.id, Failure::Invalid);
    }
    catch (const Error& error) {
        return failure(input.id, error.code);
    }
}

Result decode(const Frame& reply, const Frame& input)
try {
    require(reply.id == input.id);
    const auto& data = reply.metadata;
    const auto& status = data.at("status");
    if (status != "OK") {
        require(reply.geometry.empty());
        if (status == "LIMIT_EXCEEDED") {
            throw Error(Failure::Limit, "OCCT worker limit exceeded");
        }
        if (status == "HISTORY_ERROR") {
            throw Error(Failure::History, "OCCT history extraction failed");
        }
        if (status == "MODEL_ERROR") {
            const auto& message = data.at("message");
            require(message.is_string() && message.get_ref<const std::string&>().size() <= 1024);
            const auto& op = input.metadata.at("operation");
            if (op == "chamfer") {
                throw Error(Failure::Model, "Chamfer construction failed");
            }
            if (op == "fillet") {
                throw Error(Failure::Model, "Fillet construction failed");
            }
            if (isBoolean(op)) {
                throw Error(Failure::Model, "Boolean operation failed");
            }
            throw Error(Failure::Model, "OCCT construction failed");
        }
        if (status == "INCOMPATIBLE") {
            throw Error(Failure::Incompatible, "Incompatible OCCT worker");
        }
        throw Error(Failure::Invalid, "Rejected OCCT worker message");
    }

    // The source is added first in both shape sets, before any result objects.
    require(data.at("sourceCrc") == sourceChecksum(input.geometry));
    const bool looseSource = isLoose(input.metadata.at("operation"));
    require(sameReference(data.at("base"), input.metadata.at("base"), looseSource));
    require(sameReferences(data.at("sources"), input.metadata.at("sources"), looseSource));
    BinTools_ShapeSet set;
    deserialize(reply.geometry, set);
    Result result {resolve(set, data.at("base")), resolve(set, data.at("result")), {}};
    if (input.metadata.contains("operands")) {
        // Operand order determines both the cut argument and the FreeCAD tags.
        require(sameReferences(data.at("operands"), input.metadata.at("operands"), looseSource));
        verifyOperands(set, result.source, data.at("operands"));
    }
    Table sources(result.source);
    verifyGeometry(input, sources);
    Table outputs(result.shape);
    sources.verify(set, data.at("sources"));
    outputs.verify(set, data.at("outputs"));
    const auto& rows = data.at("history");
    require(rows.is_array() && rows.size() == std::size_t(sources.items.Extent()));
    auto* loose = looseSource ? &set : nullptr;
    for (int i = 1; i <= sources.items.Extent(); ++i) {
        const auto& row = rows[i - 1];
        const auto& source = sources.items(i);
        require(index(row.at("source"), sources.items.Extent()) == i);
        require(row.at("unchanged") == outputs.items.Contains(source));
        require(row.at("deleted").is_boolean());
        require(!(row.at("unchanged").get<bool>() && row.at("deleted").get<bool>()));
        Shapes images;
        if (row.contains("offsetEdges")) {
            require(input.metadata.at("operation") == "offset" && input.metadata.at("fill") == true);
            require(source.ShapeType() == TopAbs_EDGE);
            images = outputs.targets(row.at("offsetEdges"));
            for (const auto& image : images) {
                require(image.ShapeType() == TopAbs_EDGE);
            }
        }
        auto modified = outputs.targets(row.at("modified"), loose);
        auto generated = outputs.targets(row.at("generated"), loose);
        if (isBoolean(input.metadata.at("operation")) && !modified.empty()) {
            // BRepTools_History allows generation from a removed source, but
            // modification excludes removal and the two image sets are disjoint.
            require(!row.at("deleted").get<bool>());
            TopTools_MapOfShape modifiedSet;
            for (const auto& image : modified) {
                require(image.ShapeType() == source.ShapeType());
                modifiedSet.Add(image);
            }
            for (const auto& image : generated) {
                require(!modifiedSet.Contains(image));
            }
        }
        result.history.push_back({
            source,
            std::move(modified),
            std::move(generated),
            row.at("unchanged").get<bool>(),
            row.at("deleted").get<bool>(),
            std::move(images)
        });
    }
    return result;
}
catch (const Json::exception&) {
    throw Error(Failure::Invalid, "Malformed OCCT history");
}
catch (const Standard_Failure&) {
    throw Error(Failure::Invalid, "Malformed OCCT geometry");
}
}  // namespace OcctWorker
