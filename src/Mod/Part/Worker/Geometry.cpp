// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Geometry.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <boost/crc.hpp>
#include <sstream>
#include <stdexcept>
#include <typeinfo>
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
#include <BRepAlgoAPI_BuilderAlgo.hxx>
#include <BRepAlgoAPI_Defeaturing.hxx>
#include <BRepAlgoAPI_Section.hxx>
#include <BRepFeat_MakePrism.hxx>
#include <BRepOffsetAPI_DraftAngle.hxx>
#include <BRepOffsetAPI_MakeOffsetShape.hxx>
#include <BRepOffsetAPI_MakePipe.hxx>
#include <BRepOffsetAPI_MakePipeShell.hxx>
#include <BRepOffsetAPI_MakeThickSolid.hxx>
#include <BRepOffsetAPI_ThruSections.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepAlgo_Image.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepOffset_MakeOffset.hxx>
#include <OSD_Parallel.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopExp_Explorer.hxx>
#include <Geom_UndefinedDerivative.hxx>
#include <Geom_UndefinedValue.hxx>
#include <gp_VectorWithNullMagnitude.hxx>
#include <Standard_ConstructionError.hxx>
#include <Standard_DimensionError.hxx>
#include <Standard_DimensionMismatch.hxx>
#include <Standard_DivideByZero.hxx>
#include <Standard_DomainError.hxx>
#include <Standard_Failure.hxx>
#include <Standard_ImmutableObject.hxx>
#include <Standard_MultiplyDefined.hxx>
#include <Standard_NegativeValue.hxx>
#include <Standard_NoSuchObject.hxx>
#include <Standard_NotImplemented.hxx>
#include <Standard_NullObject.hxx>
#include <Standard_NullValue.hxx>
#include <Standard_NumericError.hxx>
#include <Standard_OutOfRange.hxx>
#include <Standard_ProgramError.hxx>
#include <Standard_TypeMismatch.hxx>
#include <StdFail_NotDone.hxx>
#include <TopoDS_FrozenShape.hxx>
#include <TopoDS_LockedShape.hxx>
#include <TopoDS_UnCompatibleShapes.hxx>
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

// A loose maker or a joined refinement can add curves to the source edges. That moves the location
// numbers, but not the shape numbers, and verifyGeometry() still compares the located geometry.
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
            // OCCT moves a range that is outside of its curve by a rounding error.
            require(std::abs(first - otherFirst) <= Precision::PConfusion()
                    && std::abs(last - otherLast) <= Precision::PConfusion());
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
    return op == "wireOffset" || op == "loft" || op == "pipeShell" || op == "pipe" || op == "thickness"
        || op == "generalFuse" || op == "draft" || op == "defeaturing" || op == "prismUntil"
        || op == "rebuild" || op == "sweep";
}

// As FreeCAD does locally, treat a history failure of one source as no history.
class QuietHistory
{
public:
    explicit QuietHistory(BRepBuilderAPI_MakeShape& maker)
        : maker(maker)
    {}
    virtual ~QuietHistory() = default;

    TopoDS_Shape Shape()
    {
        return maker.Shape();
    }

    const TopTools_ListOfShape& Modified(const TopoDS_Shape& source)
    {
        return collect([&] { append(maker.Modified(source)); });
    }

    virtual const TopTools_ListOfShape& Generated(const TopoDS_Shape& source)
    {
        return collect([&] { append(maker.Generated(source)); });
    }

    bool IsDeleted(const TopoDS_Shape& source)
    {
        try {
            return maker.IsDeleted(source);
        }
        catch (const Standard_Failure&) {
            return false;
        }
    }

protected:
    void append(const TopTools_ListOfShape& shapes)
    {
        for (const auto& shape : shapes) {
            found.Append(shape);
        }
    }

    template<class Call>
    const TopTools_ListOfShape& collect(Call&& call)
    {
        found.Clear();
        try {
            call();
        }
        catch (const Standard_Failure&) {
        }
        return found;
    }

    TopTools_ListOfShape found;

private:
    BRepBuilderAPI_MakeShape& maker;
};

// The same rules as MapperThruSections in Part.
class LoftHistory final: public QuietHistory
{
public:
    LoftHistory(BRepOffsetAPI_ThruSections& maker, const TopoDS_Shape& first, const TopoDS_Shape& last)
        : QuietHistory(maker)
        , loft(maker)
    {
        if (!loft.FirstShape().IsNull()) {
            TopExp::MapShapes(first, firstProfile);
        }
        if (!loft.LastShape().IsNull()) {
            TopExp::MapShapes(last, lastProfile);
        }
    }

    const TopTools_ListOfShape& Generated(const TopoDS_Shape& source) override
    {
        if (!QuietHistory::Generated(source).IsEmpty()) {
            return found;
        }
        return collect([&] {
            const auto face = loft.GeneratedFace(source);
            if (!face.IsNull()) {
                found.Append(face);
            }
            if (firstProfile.Contains(source)) {
                found.Append(loft.FirstShape());
            }
            else if (lastProfile.Contains(source)) {
                found.Append(loft.LastShape());
            }
        });
    }

private:
    BRepOffsetAPI_ThruSections& loft;
    TopTools_IndexedMapOfShape firstProfile;
    TopTools_IndexedMapOfShape lastProfile;
};

struct NoHistory
{
    TopoDS_Shape shape;
    TopTools_ListOfShape none;

    const TopoDS_Shape& Shape() const { return shape; }
    const TopTools_ListOfShape& Modified(const TopoDS_Shape&) const { return none; }
    const TopTools_ListOfShape& Generated(const TopoDS_Shape&) const { return none; }
    bool IsDeleted(const TopoDS_Shape&) const { return false; }
};

using Extra = std::function<std::vector<Shapes>()>;

using Step = Part::FollowUpStep;

// The steps that the client joined to an operation. They can add curves to the shared edges, so
// they must run before the shape set collects the geometry.
struct StepResults
{
    Json reply = Json::object();
    TopoDS_Shape target;
    std::unique_ptr<Part::Occt::RefineMaker> refined;
    std::string error;

    StepResults(const TopoDS_Shape& source, const TopoDS_Shape& result, int steps)
    {
        if (steps & Step::LimitTolerance) {
            Part::Occt::limitInvalid(source, result);
        }
        // Without an answer the client does the step again if it needs it, and reports the failure.
        const auto optional = [](const auto& step) {
            try {
                step();
            }
            catch (const Standard_Failure&) {
            }
        };
        if (steps & Step::Check) {
            optional([&] { reply["valid"] = BRepCheck_Analyzer(result).IsValid(); });
        }
        const auto bodies = Part::Occt::bodies(result);
        std::vector<int> states;
        if (steps & (Step::Orient | Step::RefineSolid)) {
            optional([&] { states = Part::Occt::infiniteStates(bodies); });
        }
        if (steps & Step::Orient && states.size() == bodies.size()) {
            reply["states"] = states;
        }
        if (steps & Step::Refine) {
            target = result;
        }
        else if (steps & Step::RefineSolid && !states.empty()) {
            target = bodies.front();
            if (states.front() == TopAbs_IN) {
                target.Reverse();
            }
        }
        if (target.IsNull()) {
            return;
        }
        try {
            refined = std::make_unique<Part::Occt::RefineMaker>(target);
            if (refined->Shape().IsNull()) {
                throw Standard_Failure(nullShape);
            }
            optional([&] {
                reply["refine"]["states"]
                    = Part::Occt::infiniteStates(Part::Occt::bodies(refined->Shape()));
            });
        }
        catch (const Standard_Failure& failure) {
            refined.reset();
            error = failure.GetMessageString();
            error.resize(std::min<std::size_t>(error.size(), 1024));
        }
    }

    // The operation succeeded, so it must not fail with its refinement. The client then refines alone.
    bool dropRefine()
    {
        reply.erase("refine");
        const bool dropped = !target.IsNull();
        target.Nullify();
        return dropped;
    }

    Json encode(BinTools_ShapeSet& set, MetadataBudget& budget) const
    {
        Json answers = reply;
        if (target.IsNull()) {
            return answers;
        }
        auto& data = answers["refine"];
        data["source"] = reference(set, target);
        data["error"] = error;
        if (!refined) {
            return answers;
        }
        const Table sources(target);
        const Table outputs(refined->Shape());
        data["shape"] = reference(set, refined->Shape());
        data["sources"] = sources.encode(set, budget);
        data["outputs"] = outputs.encode(set, budget);
        Json rows = Json::array();
        Json deleted = Json::array();
        budget.charge(4ULL * sources.items.Extent());
        for (int i = 1; i <= sources.items.Extent(); ++i) {
            rows.push_back(outputs.targets(refined->Modified(sources.items(i)), budget, &set));
            if (refined->IsDeleted(sources.items(i))) {
                deleted.push_back(i);
            }
        }
        data["modified"] = std::move(rows);
        data["deleted"] = std::move(deleted);
        auto& orphans = data["orphans"] = Json::array();
        for (TopTools_DataMapOfShapeListOfShape::Iterator it(refined->images()); it.More(); it.Next()) {
            if (!sources.items.Contains(it.Key())) {
                for (auto& id : outputs.targets(it.Value(), budget, &set)) {
                    orphans.push_back(std::move(id));
                }
            }
        }
        return answers;
    }
};

Followed decodeSteps(BinTools_ShapeSet& set, const Json& data, const Result& result, int steps)
{
    Followed followed;
    const auto states = [](const Json& value, const TopoDS_Shape& shape) {
        require(value.is_array() && value.size() == Part::Occt::bodies(shape).size());
        std::vector<int> found;
        for (const auto& state : value) {
            found.push_back(index(state, TopAbs_UNKNOWN, 0));
        }
        return found;
    };
    if (data.contains("valid")) {
        require(steps & Step::Check);
        followed.valid = data.at("valid").get<bool>();
    }
    if (data.contains("states")) {
        require(steps & Step::Orient);
        followed.states = states(data.at("states"), result.shape);
    }
    if (!data.contains("refine")) {
        return followed;
    }
    require(steps & (Step::Refine | Step::RefineSolid));
    const auto& reply = data.at("refine");
    auto& refined = followed.refined.emplace();
    refined.source = resolve(set, reply.at("source"));
    refined.error = reply.at("error").get<std::string>();
    require(refined.error.size() <= 1024);
    if (steps & Step::Refine) {
        require(refined.source.IsEqual(result.shape));
    }
    if (!reply.contains("shape")) {
        return followed;
    }
    refined.shape = resolve(set, reply.at("shape"));
    if (reply.contains("states")) {
        refined.states = states(reply.at("states"), refined.shape);
    }
    const Table sources(refined.source);
    const Table outputs(refined.shape);
    sources.verify(set, reply.at("sources"));
    outputs.verify(set, reply.at("outputs"));
    const auto& rows = reply.at("modified");
    require(rows.is_array() && rows.size() == std::size_t(sources.items.Extent()));
    for (int i = 1; i <= sources.items.Extent(); ++i) {
        const auto& source = sources.items(i);
        refined.history.push_back({source, outputs.targets(rows[i - 1], &set), {},
                                   outputs.items.Contains(source), false, {}});
    }
    for (const auto& id : reply.at("deleted")) {
        refined.history[index(id, sources.items.Extent()) - 1].deleted = true;
    }
    refined.orphans = outputs.targets(reply.at("orphans"), &set);
    return followed;
}

Frame refineOnly(const Frame& input, const TopoDS_Shape& base, const Table& sources)
{
    StepResults steps(base, base, index(input.metadata.at("then"), Step::All));
    MetadataBudget budget;
    BinTools_ShapeSet shared;
    Json reply = {{"status", "OK"}, {"sourceCrc", sourceChecksum(input.geometry)}};
    reply["base"] = reference(shared, base);
    reply["sources"] = sources.encode(shared, budget);
    reply["then"] = steps.encode(shared, budget);
    return {input.id, std::move(reply), serialize(shared)};
}

template<class Maker>
Frame finish(const Frame& input, const TopoDS_Shape& base, const Table& sources, Maker& maker,
             const BRepAlgo_Image* offsetImages = nullptr, const Extra& extra = {})
{
    const auto result = maker.Shape();
    if (result.IsNull()) {
        return failure(input.id, Failure::Model);
    }
    std::optional<StepResults> steps;
    if (input.metadata.contains("then")) {
        steps.emplace(base, result, index(input.metadata.at("then"), Step::All));
    }
    const auto write = [&]() -> Frame {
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
        if (extra) {
            auto& lists = reply["extra"] = Json::array();
            for (const auto& shapes : extra()) {
                budget.charge(2 + 9ULL * shapes.size());
                auto& refs = lists.emplace_back(Json::array());
                for (const auto& shape : shapes) {
                    refs.push_back(reference(shared, shape));
                }
            }
        }
        if (steps) {
            reply["then"] = steps->encode(shared, budget);
        }
        return {input.id, std::move(reply), serialize(shared)};
    };
    try {
        try {
            return write();
        }
        catch (const Standard_Failure&) {
            if (!steps || !steps->dropRefine()) {
                throw;
            }
        }
        catch (const Error& error) {
            if (error.code != Failure::Limit || !steps || !steps->dropRefine()) {
                throw;
            }
        }
        return write();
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
            if (myTools.IsEmpty()) {
                return;
            }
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

Shapes operandsAfter(const TopoDS_Shape& group, int count)
{
    Shapes shapes;
    for (TopoDS_Iterator it(group); it.More(); it.Next()) {
        if (count-- <= 0) {
            shapes.push_back(it.Value());
        }
    }
    require(!shapes.empty());
    return shapes;
}

Json toJson(const gp_XYZ& v)
{
    return {v.X(), v.Y(), v.Z()};
}

std::array<double, 3> triple(const Json& value)
{
    require(value.is_array() && value.size() == 3);
    return value.get<std::array<double, 3>>();
}

gp_Dir direction(const Json& value)
{
    const auto d = triple(value);
    return {d[0], d[1], d[2]};
}

Json finite(const std::vector<double>& values)
{
    // JSON has no other numbers. This is no failure of the worker.
    if (!std::ranges::all_of(values, [](double value) { return std::isfinite(value); })) {
        throw ModelError(typeid(Standard_ConstructionError).name(), "Value is not finite");
    }
    return values;
}

Json toJson(const gp_Trsf& trsf)
{
    const auto matrix = trsf.HVectorialPart();
    std::vector<double> values;
    for (int row = 1; row <= 3; ++row) {
        for (int column = 1; column <= 3; ++column) {
            values.push_back(matrix.Value(row, column));
        }
        values.push_back(trsf.TranslationPart().Coord(row));
    }
    values.push_back(trsf.ScaleFactor());
    Json result = finite(values);
    result.push_back(int(trsf.Form()));
    return result;
}

gp_Trsf transform(const Json& value)
{
    require(value.is_array() && value.size() == 14);
    const auto t = value.get<std::array<double, 14>>();
    gp_Trsf trsf;
    trsf.SetValues(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11]);
    // SetValues() rounds the scale and forgets the form, which selects the formulas of OCCT.
    trsf.SetScaleFactor(t[12] * std::copysign(1.0, trsf.ScaleFactor()));
    trsf.SetForm(static_cast<gp_TrsfForm>(index(value[13], gp_Other, 0)));
    return trsf;
}

bool isPlain(const Json& op)
{
    return op == "hiddenLines" || op == "splitFlat" || op == "revolutionUntil" || op == "repair"
        || op == "primitive" || op == "transform" || op == "generalTransform"
        || op == "calls";
}

Json plainRefs(BinTools_ShapeSet& set, const Shapes& shapes)
{
    MetadataBudget budget;
    budget.charge(9ULL * shapes.size());
    Json refs = Json::array();
    for (const auto& shape : shapes) {
        refs.push_back(shape.IsNull() ? Json() : reference(set, shape));
    }
    return refs;
}

Shapes plainShapes(BinTools_ShapeSet& set, const Json& refs)
{
    require(refs.is_array());
    Shapes shapes;
    for (const auto& ref : refs) {
        shapes.push_back(ref.is_null() ? TopoDS_Shape() : resolve(set, ref));
    }
    return shapes;
}

Json nestedRefs(BinTools_ShapeSet& set, const std::vector<Shapes>& lists)
{
    Json refs = Json::array();
    for (const auto& shapes : lists) {
        refs.push_back(plainRefs(set, shapes));
    }
    return refs;
}

Frame encodePlain(std::uint64_t id, Json data, const Shapes& shapes)
{
    // A reply can have no shape at all, but the format needs one.
    BRep_Builder builder;
    TopoDS_Compound empty;
    builder.MakeCompound(empty);
    BinTools_ShapeSet set;
    // These algorithms work on the mesh. Must be set before the first shape.
    const auto algorithm = data.value("algorithm", std::string());
    set.SetWithTriangles(algorithm == "polyLines" || algorithm == "write" || algorithm == "mesh");
    data["shapes"] = plainRefs(set, shapes);
    set.Add(empty);
    return {id, std::move(data), serialize(set)};
}

Frame constructPlain(const Frame& input)
{
    const auto& data = input.metadata;
    const auto& op = data.at("operation");
    BinTools_ShapeSet set;
    Shapes shapes;
    std::string document;
    if (data.contains("document")) {
        document = input.geometry;
    }
    else {
        deserialize(input.geometry, set);
        shapes = plainShapes(set, data.at("shapes"));
    }
    Shapes results;
    std::vector<int> states;
    std::string message;
    Json reply = {{"status", "OK"}, {"sourceCrc", sourceChecksum(input.geometry)}};
    OSD_Parallel::SetUseOcctThreads(Standard_True);
    try {
        if (op == "hiddenLines") {
            require(shapes.size() == 1);
            const auto t = data.at("transform").get<std::array<double, 12>>();
            gp_Trsf transform;
            transform.SetValues(t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10],
                                t[11]);
            const HLRAlgo_Projector projector(transform, data.at("perspective").get<bool>(),
                                              data.at("focus").get<double>());
            const auto lines = Part::Occt::hiddenLines(
                shapes[0], projector,
                {index(data.at("isoCount"), std::numeric_limits<int>::max(), 0), data.at("polygon").get<bool>(),
                 data.at("curves").get<bool>()});
            results.assign(lines.visible.begin(), lines.visible.end());
            results.insert(results.end(), lines.hidden.begin(), lines.hidden.end());
        }
        else if (op == "splitFlat") {
            const double fuzzy = data.at("fuzzyMm");
            require(std::isfinite(fuzzy) && fuzzy >= 0);
            results = {Part::Occt::splitFlat(shapes, fuzzy, data.at("keepInputs").get<bool>(), message)};
            message.resize(std::min<std::size_t>(message.size(), 1024));
        }
        else if (op == "repair") {
            require(!shapes.empty());
            auto found = Part::Occt::repair(
                static_cast<Part::Repair>(index(data.at("kind"), int(Part::Repair::FindFixable), 0)), shapes,
                data.at("values").get<std::vector<double>>());
            results = {found.shape};
            states = std::move(found.states);
        }
        else if (op == "primitive") {
            require(shapes.size() == 1);
            results = {Part::Occt::primitive(
                {static_cast<Part::PrimitiveSpec::Kind>(
                     index(data.at("kind"), Part::PrimitiveSpec::Revolution, 0)),
                 data.at("values").get<std::vector<double>>(), shapes[0]})};
        }
        else if (op == "transform") {
            require(shapes.size() == 1 && data.at("transforms").is_array());
            std::vector<gp_Trsf> trsfs;
            for (const auto& value : data.at("transforms")) {
                trsfs.push_back(transform(value));
            }
            results = Part::Occt::transformed(shapes[0], trsfs, data.at("copy").get<bool>());
        }
        else if (op == "generalTransform") {
            require(shapes.size() == 1);
            const auto t = data.at("transform").get<std::array<double, 12>>();
            gp_GTrsf trsf;
            for (int i = 0; i < 12; ++i) {
                trsf.SetValue(i / 4 + 1, i % 4 + 1, t[i]);
            }
            results = {Part::Occt::transformed(shapes[0], trsf, data.at("copySource").get<bool>(),
                                               data.at("copy").get<bool>())};
        }
        else if (op == "calls") {
            results = runCalls(data, shapes, reply, document);
            if (!document.empty()) {
                checkGeometrySize(document.size());
                reply["document"] = true;
                return {input.id, std::move(reply), std::move(document)};
            }
        }
        else {
            require(shapes.size() >= 4);
            Part::RevolutionUntil params {
                shapes[0], {shapes.begin() + 3, shapes.end()}, shapes[1], shapes[2],
                triple(data.at("location")), triple(data.at("direction")),
                index(data.at("mode"), 2, 0), data.at("modify").get<bool>()};
            results = {Part::Occt::revolutionUntil(params)};
        }
    }
    catch (const Standard_Failure& error) {
        return modelFailure(input.id, error);
    }
    reply["message"] = message;
    reply["states"] = states;
    return encodePlain(input.id, std::move(reply), results);
}

Frame constructSurface(const Frame& input)
{
    constexpr std::size_t maxText = 64 * 1024;
    const auto& data = input.metadata;
    BinTools_ShapeSet operands;
    deserialize(input.geometry, operands);
    const Part::SurfaceCall call {
        static_cast<Part::SurfaceOp>(index(data.at("kind"), int(Part::SurfaceOp::Count) - 1, 0)),
        plainShapes(operands, data.at("shapes")), data.at("integers").get<std::vector<int>>(),
        data.at("reals").get<std::vector<double>>()};
    Part::SurfaceReply reply;
    Part::Occt::JoinObserver observer;
    OSD_Parallel::SetUseOcctThreads(Standard_True);
    try {
        reply = Part::Occt::surface(call, observer);
    }
    catch (const Standard_Failure& error) {
        auto frame = modelFailure(input.id, error);
        frame.metadata["warnings"] = observer.warnings.substr(0, maxText);
        frame.metadata["errors"] = observer.errors.substr(0, maxText);
        return frame;
    }

    BRep_Builder builder;
    TopoDS_Compound empty;
    builder.MakeCompound(empty);
    BinTools_ShapeSet set;
    Json metadata {{"status", "OK"}, {"sourceCrc", sourceChecksum(input.geometry)},
                   {"warnings", reply.warnings.substr(0, maxText)},
                   {"errors", reply.errors.substr(0, maxText)}};
    // The operands go first, so that they keep their numbers.
    metadata["shapes"] = plainRefs(set, reply.shapes);
    metadata["results"] = nestedRefs(set, reply.results);
    auto& steps = metadata["steps"] = Json::array();
    MetadataBudget budget;
    for (const auto& step : reply.steps) {
        Json rows = Json::array();
        for (const auto& row : step.rows) {
            budget.charge(25 + 9 * (row.modified.size() + row.generated.size()));
            rows.push_back({reference(set, row.source), plainRefs(set, row.modified),
                            plainRefs(set, row.generated), row.deleted});
        }
        steps.push_back({plainRefs(set, {step.shape}), std::move(rows)});
    }
    set.Add(empty);
    return {input.id, std::move(metadata), serialize(set)};
}

Part::SurfaceReply decodeSurface(const Frame& reply, const Frame& input)
{
    const auto& data = reply.metadata;
    BinTools_ShapeSet operands, set;
    deserialize(input.geometry, operands);
    deserialize(reply.geometry, set);
    Part::SurfaceReply result;
    result.warnings = data.at("warnings").get<std::string>();
    result.errors = data.at("errors").get<std::string>();
    result.shapes = plainShapes(set, data.at("shapes"));
    const auto expected = plainShapes(operands, input.metadata.at("shapes"));
    require(result.shapes.size() == expected.size());
    TopTools_IndexedMapOfShape from, to;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = expected[i];
        const auto& b = result.shapes[i];
        require(a.IsNull() == b.IsNull());
        if (a.IsNull()) {
            continue;
        }
        require(a.ShapeType() == b.ShapeType() && a.Orientation() == b.Orientation());
        for (auto type : {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE}) {
            TopExp::MapShapes(a, type, from);
            TopExp::MapShapes(b, type, to);
        }
        require(from.Extent() == to.Extent());
    }
    for (int i = 1; i <= from.Extent(); ++i) {
        if (to(i).ShapeType() == TopAbs_VERTEX && from(i).ShapeType() == TopAbs_VERTEX) {
            // OCCT moves the vertices of a source within their tolerance to connect the edges.
            const auto& vertex = TopoDS::Vertex(to(i));
            const double slack = std::max(Precision::Confusion(), BRep_Tool::Tolerance(vertex));
            require(BRep_Tool::Pnt(TopoDS::Vertex(from(i))).IsEqual(BRep_Tool::Pnt(vertex), slack));
            continue;
        }
        verifyEntity(from(i), to(i));
    }
    for (const auto& refs : data.at("results")) {
        result.results.push_back(plainShapes(set, refs));
    }
    for (const auto& item : data.at("steps")) {
        require(item.is_array() && item.size() == 2);
        auto shapes = plainShapes(set, item[0]);
        require(shapes.size() == 1);
        auto& step = result.steps.emplace_back();
        step.shape = shapes.front();
        for (const auto& row : item[1]) {
            require(row.is_array() && row.size() == 4);
            step.rows.push_back({resolve(set, row[0]), plainShapes(set, row[1]),
                                 plainShapes(set, row[2]), row[3].get<bool>()});
        }
    }
    return result;
}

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
        const int named = index(data.at("named"), base.NbChildren() - 2, 0);
        const auto profiles = operandsAfter(base, named);
        BRepOffsetAPI_ThruSections maker(data.at("solid").get<bool>(), data.at("ruled").get<bool>());
        maker.SetMaxDegree(data.at("maxDegree").get<int>());
        const auto add = [&](const TopoDS_Shape& profile) {
            if (profile.ShapeType() == TopAbs_VERTEX) {
                maker.AddVertex(TopoDS::Vertex(profile));
                return;
            }
            require(profile.ShapeType() == TopAbs_WIRE);
            maker.AddWire(TopoDS::Wire(profile));
        };
        for (const auto& profile : profiles) {
            add(profile);
        }
        if (data.at("closed").get<bool>()) {
            add(profiles.front());
        }
        maker.Build();
        if (named == 0) {
            return finish(input, base, sources, maker);
        }
        if (!maker.IsDone()) {
            return failure(input.id, Failure::Model);
        }
        LoftHistory history(maker, profiles.front(), profiles.back());
        return finish(input, base, sources, history);
    }
    if (op == "pipeShell") {
        require(base.ShapeType() == TopAbs_COMPOUND);
        const auto mode = static_cast<PipeMode>(index(data.at("mode"), int(PipeMode::Auxiliary), 0));
        const int fixed = mode == PipeMode::Auxiliary ? 3 : 2;
        const int named = index(data.at("named"), base.NbChildren() - fixed, 0);
        const auto shapes = operandsAfter(base, named);
        require(shapes.front().ShapeType() == TopAbs_WIRE);
        BRepOffsetAPI_MakePipeShell maker(TopoDS::Wire(shapes.front()));
        switch (mode) {
            case PipeMode::Default:
                break;
            case PipeMode::Frenet:
                maker.SetMode(Standard_True);
                break;
            case PipeMode::CorrectedFrenet:
                maker.SetMode(Standard_False);
                break;
            case PipeMode::Fixed:
                maker.SetMode(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0)));
                break;
            case PipeMode::Binormal: {
                const auto& d = data.at("binormal");
                require(d.is_array() && d.size() == 3);
                maker.SetMode(gp_Dir(d[0].get<double>(), d[1].get<double>(), d[2].get<double>()));
                break;
            }
            case PipeMode::Auxiliary:
                require(shapes[1].ShapeType() == TopAbs_WIRE);
                maker.SetMode(TopoDS::Wire(shapes[1]), data.at("curvilinear").get<bool>());
                break;
        }
        maker.SetTransitionMode(static_cast<BRepBuilderAPI_TransitionMode>(
            index(data.at("transition"), BRepBuilderAPI_RoundCorner, 0)));
        if (const auto& t = data.at("tolerance"); !t.is_null()) {
            require(t.is_array() && t.size() == 3);
            maker.SetTolerance(t[0].get<double>(), t[1].get<double>(), t[2].get<double>());
        }
        for (std::size_t i = fixed - 1; i < shapes.size(); ++i) {
            require(shapes[i].ShapeType() == TopAbs_WIRE || shapes[i].ShapeType() == TopAbs_VERTEX);
            maker.Add(shapes[i]);
        }
        if (!maker.IsReady()) {
            return failure(input.id, Failure::Model);
        }
        maker.Build();
        if (data.at("solid").get<bool>()) {
            maker.MakeSolid();
        }
        Extra ends;
        if (data.at("ends").get<bool>()) {
            ends = [&]() -> std::vector<Shapes> {
                if (BRep_Tool::IsClosed(maker.Shape())) {
                    return {};
                }
                TopTools_ListOfShape sections;
                maker.Simulate(2, sections);
                return {{sections.First(), sections.Last()}};
            };
        }
        if (named == 0) {
            const NoHistory history {maker.Shape(), {}};
            return finish(input, base, sources, history, nullptr, ends);
        }
        QuietHistory history(maker);
        return finish(input, base, sources, history, nullptr, ends);
    }
    if (op == "pipe") {
        require(base.ShapeType() == TopAbs_COMPOUND && base.NbChildren() == 2);
        const auto shapes = operandsAfter(base, 0);
        require(shapes[0].ShapeType() == TopAbs_WIRE);
        BRepOffsetAPI_MakePipe maker(TopoDS::Wire(shapes[0]), shapes[1], GeomFill_IsFrenet,
                                     Standard_False);
        const auto& tolerance = data.at("finish");
        const NoHistory history {tolerance.is_null() ? maker.Shape()
                                                     : Part::Occt::finishHelix(maker.Shape(), tolerance),
                                 {}};
        return finish(input, base, sources, history);
    }
    if (op == "rebuild") {
        require(base.ShapeType() == TopAbs_COMPOUND);
        const auto kind = static_cast<Part::Rebuild>(index(data.at("kind"), int(Part::Rebuild::ShellFromWires), 0));
        const int named = index(data.at("named"), base.NbChildren() - 1, 0);
        const auto maker = Part::Occt::rebuild(kind, operandsAfter(base, named),
                                               data.at("values").get<std::vector<double>>());
        if (maker->Shape().IsNull()) {
            return modelFailure(input.id, Standard_Failure(nullShape));
        }
        QuietHistory history(*maker);
        return finish(input, base, sources, history);
    }
    if (op == "thickness") {
        const double distance = data.at("offsetMm");
        const double tolerance = data.at("toleranceMm");
        require(std::isfinite(distance) && std::isfinite(tolerance) && tolerance > 0);
        TopTools_ListOfShape faces;
        for (const auto& face : sources.targets(data.at("faces"))) {
            require(face.ShapeType() == TopAbs_FACE);
            faces.Append(face);
        }
        BRepOffsetAPI_MakeThickSolid maker;
        maker.MakeThickSolidByJoin(
            base, faces, distance, tolerance,
            static_cast<BRepOffset_Mode>(index(data.at("mode"), 2, 0)),
            data.at("intersection").get<bool>(), data.at("selfIntersection").get<bool>(),
            static_cast<GeomAbs_JoinType>(index(data.at("join"), 2, 0)));
        QuietHistory history(maker);
        return finish(input, base, sources, history);
    }
    if (op == "generalFuse") {
        require(base.ShapeType() == TopAbs_COMPOUND);
        const double fuzzy = data.at("fuzzyMm");
        require(std::isfinite(fuzzy) && fuzzy >= 0);
        TopTools_ListOfShape arguments;
        for (const auto& shape : operandsAfter(base, 0)) {
            arguments.Append(shape);
        }
        OSD_Parallel::SetUseOcctThreads(Standard_True);
        BRepAlgoAPI_BuilderAlgo maker;
        maker.SetRunParallel(Standard_True);
        maker.SetNonDestructive(Standard_True);
        maker.SetArguments(arguments);
        if (fuzzy > 0) {
            maker.SetFuzzyValue(fuzzy);
        }
        maker.Build();
        if (!maker.IsDone()) {
            return failure(input.id, Failure::Model);
        }
        QuietHistory history(maker);
        return finish(input, base, sources, history, nullptr, [&] {
            std::vector<Shapes> images;
            for (const auto& shape : arguments) {
                const auto& modified = maker.Modified(shape);
                images.emplace_back(modified.begin(), modified.end());
            }
            return images;
        });
    }
    if (op == "draft") {
        const auto d = direction(data.at("direction"));
        const auto origin = triple(data.at("origin"));
        const gp_Pln neutral(gp_Ax3(gp_Pnt(origin[0], origin[1], origin[2]),
                                    direction(data.at("normal")), direction(data.at("xAxis"))));
        const double angle = data.at("angle");
        const bool retry = data.at("retry");
        require(std::isfinite(angle));
        auto faces = sources.targets(data.at("faces"));
        const auto count = faces.size();
        BRepOffsetAPI_DraftAngle maker;
        for (bool done = false; !done;) {
            if (faces.empty()) {
                return failure(input.id, Failure::Model);
            }
            maker.Init(base);
            done = true;
            for (auto it = faces.begin(); it != faces.end(); ++it) {
                require(it->ShapeType() == TopAbs_FACE);
                maker.Add(TopoDS::Face(*it), d, angle, neutral);
                if (!maker.AddDone()) {
                    // Remove() of the maker does not work. Start again without this face.
                    faces.erase(it);
                    done = !retry;
                    break;
                }
            }
        }
        maker.Build();
        QuietHistory history(maker);
        auto reply = finish(input, base, sources, history);
        if (faces.size() != count && reply.metadata["status"] == "OK") {
            reply.metadata["message"] = "Failed to add some face for drafting, skip";
        }
        return reply;
    }
    if (op == "defeaturing") {
        OSD_Parallel::SetUseOcctThreads(Standard_True);
        BRepAlgoAPI_Defeaturing maker;
        maker.SetRunParallel(true);
        maker.SetToFillHistory(true);
        maker.SetShape(base);
        for (const auto& face : sources.targets(data.at("faces"))) {
            require(face.ShapeType() == TopAbs_FACE);
            maker.AddFaceToRemove(face);
        }
        maker.Build();
        if (!maker.IsDone()) {
            return failure(input.id, Failure::Model);
        }
        QuietHistory history(maker);
        return finish(input, base, sources, history);
    }
    if (op == "prismUntil") {
        require(base.ShapeType() == TopAbs_COMPOUND);
        const bool support = data.at("support");
        const int fixed = support ? 4 : 3;
        const int named = index(data.at("named"), base.NbChildren() - fixed, 0);
        const auto shapes = operandsAfter(base, named);
        require(shapes.size() == std::size_t(fixed));
        BRepFeat_MakePrism maker;
        maker.Init(shapes[0], shapes[1], support ? TopoDS::Face(shapes[3]) : TopoDS_Face(),
                   direction(data.at("direction")), index(data.at("mode"), 2, 0), Standard_False);
        maker.Perform(shapes[2]);
        if (!maker.IsDone()) {
            return failure(input.id, Failure::Model);
        }
        QuietHistory history(maker);
        return finish(input, base, sources, history, nullptr, [&]() -> std::vector<Shapes> {
            const auto& bottom = maker.FirstShape();
            return {Shapes(bottom.begin(), bottom.end())};
        });
    }
    if (op == "sweep") {
        const auto location = triple(data.at("location"));
        const auto vector = triple(data.at("vector"));
        const auto maker = Part::Occt::sweep(
            base, {static_cast<Part::SweepSpec::Kind>(index(data.at("kind"), Part::SweepSpec::Transform, 0)),
                   gp_Vec(vector[0], vector[1], vector[2]),
                   gp_Ax1(gp_Pnt(location[0], location[1], location[2]),
                          direction(data.at("direction"))),
                   data.at("angle").get<double>(), transform(data.at("transform")),
                   data.at("copy").get<bool>()});
        QuietHistory history(*maker);
        return finish(input, base, sources, history);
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
    if (isPlain(data.at("operation"))) {
        return constructPlain(input);
    }
    if (data.at("operation") == "surface") {
        return constructSurface(input);
    }
    BinTools_ShapeSet set;
    deserialize(input.geometry, set);
    const auto base = resolve(set, data.at("base"));
    Table sources(base);
    sources.verify(set, data.at("sources"));
    if (isBoolean(data.at("operation")) || data.contains("operands")) {
        verifyOperands(set, base, data.at("operands"));
    }
    try {
        return data.at("operation") == "refine" ? refineOnly(input, base, sources)
                                                : construct(input, base, sources);
    }
    catch (const Standard_Failure& error) {
        return modelFailure(input.id, error);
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
// Each sweep leaves its curves on the edges of its source, so that these grow with each recompute.
// Solids and transforms ignore them, but a wire offset finds its plane there.
TopoDS_Shape withoutForeignCurves(const TopoDS_Shape& shape)
{
    require(!shape.IsNull());
    return BRepBuilderAPI_Copy(shape, Standard_False, Standard_True).Shape();
}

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

Frame loftRequest(std::uint64_t id, const Shapes& named, const Shapes& profiles, const Loft& params)
{
    require(profiles.size() >= 2);
    auto operands = named;
    operands.insert(operands.end(), profiles.begin(), profiles.end());
    return encodeSource(id, compound(operands),
                        {{"operation", "loft"}, {"solid", params.solid}, {"ruled", params.ruled},
                         {"closed", params.closed}, {"maxDegree", params.maxDegree},
                         {"named", named.size()}, {"operands", nullptr}});
}

Frame pipeShellRequest(std::uint64_t id, const Shapes& named, const TopoDS_Shape& spine,
                       const Shapes& profiles, const PipeShell& params)
{
    require(!profiles.empty());
    auto operands = named;
    operands.push_back(spine);
    Json data = {{"operation", "pipeShell"}, {"mode", int(params.mode)},
                 {"transition", params.transition}, {"tolerance", nullptr},
                 {"solid", params.solid}, {"ends", params.ends}, {"named", named.size()},
                 {"operands", nullptr}};
    if (params.tolerance) {
        for (double value : *params.tolerance) {
            require(std::isfinite(value));
        }
        data["tolerance"] = *params.tolerance;
    }
    if (params.mode == PipeMode::Binormal) {
        data["binormal"] = {params.binormal.X(), params.binormal.Y(), params.binormal.Z()};
    }
    if (params.mode == PipeMode::Auxiliary) {
        operands.push_back(params.auxiliary);
        data["curvilinear"] = params.curvilinear;
    }
    operands.insert(operands.end(), profiles.begin(), profiles.end());
    return encodeSource(id, compound(operands), std::move(data));
}

Frame pipeRequest(std::uint64_t id, const TopoDS_Shape& spine, const TopoDS_Shape& profile,
                  std::optional<double> finish)
{
    require(!finish || std::isfinite(*finish));
    return encodeSource(id, compound({spine, profile}),
                        {{"operation", "pipe"}, {"finish", finish ? Json(*finish) : Json()},
                         {"operands", nullptr}});
}

Frame rebuildRequest(std::uint64_t id, const Shapes& named, const Shapes& pieces, Part::Rebuild kind,
                     const std::vector<double>& values)
{
    require(!pieces.empty());
    auto operands = named;
    operands.insert(operands.end(), pieces.begin(), pieces.end());
    return encodeSource(id, compound(operands),
                        {{"operation", "rebuild"}, {"kind", int(kind)}, {"values", values},
                         {"named", named.size()}, {"operands", nullptr}});
}

Frame refineRequest(std::uint64_t id, const TopoDS_Shape& source)
{
    return encodeSource(id, source, {{"operation", "refine"}, {"then", int(Step::Refine)}});
}

void addSteps(Frame& input, int steps)
{
    const auto& op = input.metadata.at("operation");
    if (steps != 0 && op != "refine" && op != "surface" && !isPlain(op)) {
        input.metadata["then"] = steps;
    }
}

Frame repairRequest(std::uint64_t id, Part::Repair kind, const Shapes& shapes,
                    const std::vector<double>& values)
{
    require(!shapes.empty());
    return encodePlain(id, {{"operation", "repair"}, {"kind", int(kind)}, {"values", values}}, shapes);
}

Frame thicknessRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces,
                       const Offset& params)
{
    require(!faces.empty());
    return encodeSource(id, source,
                        {{"operation", "thickness"}, {"offsetMm", params.distance},
                         {"toleranceMm", params.tolerance}, {"intersection", params.intersection},
                         {"selfIntersection", params.selfIntersection}, {"mode", params.mode},
                         {"join", params.join}},
                        {}, {}, faces);
}

Frame generalFuseRequest(std::uint64_t id, const Shapes& operands, double fuzzy)
{
    require(!operands.empty() && std::isfinite(fuzzy) && fuzzy >= 0);
    return encodeSource(id, compound(operands),
                        {{"operation", "generalFuse"}, {"fuzzyMm", fuzzy}, {"operands", nullptr}});
}

Frame draftRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces,
                   const Draft& params)
{
    require(!faces.empty() && std::isfinite(params.angle));
    // OCCT only intersects the neutral plane, so its handedness does not matter.
    const auto& position = params.neutral.Position();
    return encodeSource(id, source,
                        {{"operation", "draft"}, {"angle", params.angle}, {"retry", params.retry},
                         {"direction", toJson(params.direction.XYZ())},
                         {"origin", toJson(position.Location().XYZ())},
                         {"normal", toJson(position.Direction().XYZ())},
                         {"xAxis", toJson(position.XDirection().XYZ())}},
                        {}, {}, faces);
}

Frame defeaturingRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces)
{
    require(!faces.empty());
    return encodeSource(id, source, {{"operation", "defeaturing"}}, {}, {}, faces);
}

Frame prismUntilRequest(std::uint64_t id, const Shapes& named, const TopoDS_Shape& base,
                        const TopoDS_Shape& profile, const TopoDS_Shape& support,
                        const TopoDS_Shape& upTo, const gp_Dir& direction, int mode)
{
    auto operands = named;
    operands.insert(operands.end(), {base, profile, upTo});
    if (!support.IsNull()) {
        operands.push_back(support);
    }
    return encodeSource(id, compound(operands),
                        {{"operation", "prismUntil"}, {"named", named.size()}, {"mode", mode},
                         {"support", !support.IsNull()}, {"direction", toJson(direction.XYZ())},
                         {"operands", nullptr}});
}

Frame hiddenLinesRequest(std::uint64_t id, const TopoDS_Shape& shape,
                         const HLRAlgo_Projector& projector, const Part::HiddenLineOptions& options)
{
    require(!shape.IsNull());
    // Transformation() has no translation.
    const auto& source = projector.FullTransformation();
    Json transform = Json::array();
    for (int row = 1; row <= 3; ++row) {
        for (int column = 1; column <= 4; ++column) {
            transform.push_back(source.Value(row, column));
        }
    }
    return encodePlain(id,
                       {{"operation", "hiddenLines"}, {"transform", transform},
                        {"perspective", projector.Perspective()},
                        {"focus", projector.Perspective() ? projector.Focus() : 0.0},
                        {"isoCount", options.isoCount}, {"polygon", options.polygon},
                        {"curves", options.curves}},
                       {shape});
}

Frame splitFlatRequest(std::uint64_t id, const Shapes& shapes, double fuzzy, bool keepInputs)
{
    require(std::isfinite(fuzzy) && fuzzy >= 0);
    return encodePlain(id, {{"operation", "splitFlat"}, {"fuzzyMm", fuzzy}, {"keepInputs", keepInputs}}, shapes);
}

Frame revolutionUntilRequest(std::uint64_t id, const Part::RevolutionUntil& params)
{
    require(!params.faces.empty());
    Shapes shapes {params.base, params.support, params.upTo};
    shapes.insert(shapes.end(), params.faces.begin(), params.faces.end());
    return encodePlain(id,
                       {{"operation", "revolutionUntil"}, {"location", params.location},
                        {"direction", params.direction}, {"mode", params.mode},
                        {"modify", params.modify}},
                       shapes);
}

namespace
{
// Derived types first. Both sides use this list, so the callers can handle the same base types.
template<class... Known>
struct ModelTypes
{
    static std::string nearest(const Standard_Failure& error)
    {
        std::string name;
        ((name.empty() && dynamic_cast<const Known*>(&error) ? void(name = typeid(Known).name())
                                                             : void()),
         ...);
        return name;
    }

    [[noreturn]] static void rethrow(const ModelError& error)
    {
        ((error.type == typeid(Known).name() ? throw Known(error.what()) : void()), ...);
        throw Standard_Failure(error.what());
    }
};
using KnownModelTypes = ModelTypes<
    Geom_UndefinedDerivative, Geom_UndefinedValue, gp_VectorWithNullMagnitude, TopoDS_FrozenShape,
    TopoDS_LockedShape, TopoDS_UnCompatibleShapes, Standard_ConstructionError, Standard_DimensionMismatch,
    Standard_DimensionError, Standard_ImmutableObject, Standard_MultiplyDefined, Standard_NoSuchObject,
    Standard_NullObject, Standard_NegativeValue, Standard_NullValue, Standard_OutOfRange,
    Standard_RangeError, Standard_TypeMismatch, Standard_DomainError, Standard_DivideByZero,
    Standard_NumericError, Standard_NotImplemented, Standard_ProgramError, StdFail_NotDone>;
}

Frame modelFailure(std::uint64_t id, const Standard_Failure& error)
{
    auto reply = failure(id, Failure::Model);
    reply.metadata["exception"] = KnownModelTypes::nearest(error);
    reply.metadata["message"] = std::string(error.what()).substr(0, 1024);
    return reply;
}

void rethrow(const ModelError& error)
{
    KnownModelTypes::rethrow(error);
}

Frame primitiveRequest(std::uint64_t id, const Part::PrimitiveSpec& params)
{
    return encodePlain(id,
                       {{"operation", "primitive"}, {"kind", int(params.kind)},
                        {"values", finite(params.values)}},
                       {params.shape});
}

Frame transformRequest(std::uint64_t id, const TopoDS_Shape& shape, const std::vector<gp_Trsf>& trsfs,
                       bool copy)
{
    Json transforms = Json::array();
    for (const auto& trsf : trsfs) {
        transforms.push_back(toJson(trsf));
    }
    return encodePlain(id,
                       {{"operation", "transform"}, {"transforms", std::move(transforms)},
                        {"copy", copy}},
                       {withoutForeignCurves(shape)});
}

Frame transformRequest(std::uint64_t id, const TopoDS_Shape& shape, const gp_GTrsf& trsf,
                       bool copySource, bool copy)
{
    std::vector<double> values;
    for (int i = 0; i < 12; ++i) {
        values.push_back(trsf.Value(i / 4 + 1, i % 4 + 1));
    }
    return encodePlain(id,
                       {{"operation", "generalTransform"}, {"transform", finite(values)},
                        {"copySource", copySource}, {"copy", copy}},
                       {withoutForeignCurves(shape)});
}

Frame sweepRequest(std::uint64_t id, const TopoDS_Shape& base, const Part::SweepSpec& params)
{
    const auto& vector = params.vector;
    const auto& location = params.axis.Location();
    finite({vector.X(), vector.Y(), vector.Z(), location.X(), location.Y(), location.Z(), params.angle});
    return encodeSource(id, withoutForeignCurves(base),
                        {{"operation", "sweep"}, {"kind", int(params.kind)},
                         {"vector", toJson(vector.XYZ())},
                         {"location", toJson(location.XYZ())},
                         {"direction", toJson(params.axis.Direction().XYZ())},
                         {"angle", params.angle}, {"transform", toJson(params.transform)},
                         {"copy", params.copy}});
}

Frame surfaceRequest(std::uint64_t id, const Part::SurfaceCall& call)
{
    MetadataBudget budget;
    // The longest texts of an integer and of a double, with a comma
    budget.charge(12 * call.integers.size() + 25 * call.reals.size());
    return encodePlain(id,
                       {{"operation", "surface"}, {"kind", int(call.op)},
                        {"integers", call.integers}, {"reals", call.reals}},
                       call.shapes);
}

Frame callsRequest(std::uint64_t id, const std::string& algorithm, const Part::Occt::Calls& calls,
                   std::string document)
{
    Shapes shapes;
    auto data = encodeCalls(algorithm, calls, shapes);
    if (!document.empty()) {
        checkGeometrySize(document.size());
        data["document"] = true;
        return {id, std::move(data), std::move(document)};
    }
    return encodePlain(id, std::move(data), shapes);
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
    catch (const std::out_of_range&) {
        return failure(input.id, Failure::Invalid);  // Too few values of a primitive.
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
            if (op == "sweep" || op == "primitive" || op == "transform" || op == "generalTransform"
                || op == "repair" || op == "rebuild" || op == "surface") {
                ModelError error(data.value("exception", std::string()), message);
                error.warnings = data.value("warnings", std::string());
                error.errors = data.value("errors", std::string());
                throw error;
            }
            if (op == "chamfer") {
                throw Error(Failure::Model, "Chamfer construction failed");
            }
            if (op == "fillet") {
                throw Error(Failure::Model, "Fillet construction failed");
            }
            if (isBoolean(op) || op == "generalFuse") {
                throw Error(Failure::Model, "Boolean operation failed");
            }
            if (op == "pipe" || op == "pipeShell") {
                throw Error(Failure::Model, "Pipe could not be built");
            }
            if (op == "thickness") {
                throw Error(Failure::Model, "Failed to make thick solid");
            }
            if (op == "loft") {
                throw Error(Failure::Model, "Loft could not be built");
            }
            if (op == "draft") {
                throw Error(Failure::Model, "Draft could not be built");
            }
            if (op == "defeaturing") {
                throw Error(Failure::Model, "Defeaturing failed");
            }
            if (op == "prismUntil") {
                throw Error(Failure::Model, "BRepFeat_MakePrism: extrusion failed");
            }
            if (op == "revolutionUntil") {
                throw Error(Failure::Model,
                            "Revolution: Up to face: Could not revolve the sketch!");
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
    std::string message;
    if (data.contains("message")) {
        message = data.at("message").get<std::string>();
        require(message.size() <= 1024);
    }
    if (input.metadata.at("operation") == "surface") {
        Result result;
        result.surface = decodeSurface(reply, input);
        return result;
    }
    if (data.contains("document")) {
        const auto& algorithm = input.metadata.at("algorithm");
        require(algorithm == "document" || algorithm == "mesh" || algorithm == "stepSummary");
        Result result;
        result.calls = decodeCalls(data, {});
        result.calls.document = reply.geometry;
        return result;
    }
    if (const auto& op = input.metadata.at("operation"); isPlain(op)) {
        BinTools_ShapeSet set;
        deserialize(reply.geometry, set);
        auto shapes = plainShapes(set, data.at("shapes"));
        if (op == "calls") {
            Result result;
            result.calls = decodeCalls(data, std::move(shapes));
            return result;
        }
        require(shapes.size()
                == (op == "hiddenLines"     ? 10
                        : op == "transform" ? input.metadata.at("transforms").size()
                                            : 1));
        if (op == "revolutionUntil") {
            require(!shapes.front().IsNull());
        }
        Followed followed;
        if (op == "repair") {
            followed.states.emplace();
            for (const auto& state : data.at("states")) {
                followed.states->push_back(index(state, TopAbs_UNKNOWN, 0));
            }
            if (const auto& kind = input.metadata.at("kind");
                kind == int(Part::Repair::Classify) || kind == int(Part::Repair::FindFixable)) {
                require(followed.states->size() == input.metadata.at("shapes").size());
            }
            else if (input.metadata.at("kind") == int(Part::Repair::RemoveInternalWires)) {
                require(followed.states->size() == 1);
            }
        }
        return {{}, {}, {}, {std::move(shapes)}, std::move(message), std::move(followed)};
    }
    const bool looseSource = isLoose(input.metadata.at("operation")) || input.metadata.contains("then");
    require(sameReference(data.at("base"), input.metadata.at("base"), looseSource));
    require(sameReferences(data.at("sources"), input.metadata.at("sources"), looseSource));
    BinTools_ShapeSet set;
    deserialize(reply.geometry, set);
    if (input.metadata.at("operation") == "refine") {
        Result result;
        result.source = result.shape = resolve(set, data.at("base"));
        Table sources(result.source);
        verifyGeometry(input, sources);
        sources.verify(set, data.at("sources"));
        result.followed = decodeSteps(set, data.at("then"), result, input.metadata.at("then"));
        require(result.followed.refined.has_value());
        return result;
    }
    Result result {resolve(set, data.at("base")), resolve(set, data.at("result")), {}, {},
                   std::move(message), {}};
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
    auto* loose = isLoose(input.metadata.at("operation")) ? &set : nullptr;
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
    const auto& op = input.metadata.at("operation");
    if (op == "generalFuse" || op == "prismUntil") {
        require(data.contains("extra"));
    }
    if (data.contains("extra")) {
        const auto& lists = data.at("extra");
        require(lists.is_array());
        require(op == "generalFuse"
                    ? lists.size() == std::size_t(result.source.NbChildren())
                    : op == "prismUntil" ? lists.size() == 1
                    : op == "pipeShell" && input.metadata.at("ends") == true && lists.size() <= 1);
        for (const auto& refs : lists) {
            require(refs.is_array() && (op != "pipeShell" || refs.size() == 2));
            auto& shapes = result.extra.emplace_back();
            for (const auto& ref : refs) {
                shapes.push_back(resolve(set, ref));
            }
        }
    }
    if (input.metadata.contains("then")) {
        result.followed = decodeSteps(set, data.at("then"), result, input.metadata.at("then"));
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
