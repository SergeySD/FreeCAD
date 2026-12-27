// SPDX-License-Identifier: LGPL-2.1-or-later

#include <algorithm>
#include <sstream>
#include <stdexcept>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <BinTools_ShapeSet.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRep_Tool.hxx>
#include <TopoDS.hxx>
#include <gp_Ax1.hxx>
#include <gp_Trsf.hxx>

#include "src/App/InitApplication.h"
#include "PartTestHelpers.h"
#include <Mod/Part/App/TopoShape.h>
#include <Mod/Part/App/TopoShapeOpCode.h>
#ifdef FCOW_TEST_PROGRAM
# include <Mod/Part/Worker/Client.h>
#endif

namespace
{
using Part::TopoShape;
using Shapes = std::vector<TopoDS_Shape>;

// Only values cross the simulated process boundary. ShapeSet indices are local
// to one message. Location and orientation are not encoded in the shape index.
struct ShapeRef
{
    int shape;
    int location;
    TopAbs_Orientation orientation;

    TopoDS_Shape resolve(BinTools_ShapeSet& set) const
    {
        auto result = set.Shape(shape);
        result.Location(set.Locations().Location(location));
        result.Orientation(orientation);
        return result;
    }
};

ShapeRef encode(BinTools_ShapeSet& set, const TopoDS_Shape& shape)
{
    const int index = set.Add(shape);
    return {index, set.Locations().Index(shape.Location()), shape.Orientation()};
}

void transfer(BinTools_ShapeSet& sender, BinTools_ShapeSet& receiver)
{
    std::stringstream stream;
    sender.SetFormatNb(3);
    sender.Write(stream);
    receiver.Read(stream);
}

struct HistoryRow
{
    ShapeRef source;
    std::vector<ShapeRef> modified;
    std::vector<ShapeRef> generated;
};

struct ReplayMapper: TopoShape::Mapper
{
    struct Row
    {
        TopoDS_Shape source;
        Shapes modified;
        Shapes generated;
    };

    std::vector<Row> rows;

    const Row& lookup(const TopoDS_Shape& source) const
    {
        auto it = std::find_if(rows.begin(), rows.end(), [&](const Row& row) {
            return row.source.IsSame(source);
        });
        if (it == rows.end()) {
            throw std::logic_error("No history for source subshape");
        }
        return *it;
    }

    const Shapes& modified(const TopoDS_Shape& source) const override
    {
        return lookup(source).modified;
    }

    const Shapes& generated(const TopoDS_Shape& source) const override
    {
        return lookup(source).generated;
    }
};

constexpr auto types = {TopAbs_VERTEX, TopAbs_EDGE, TopAbs_FACE};

TopoShape namedSource(const TopoDS_Shape& shape)
{
    TopoShape source(shape, 1L);
    std::vector<Data::MappedElement> names;
    for (auto type : types) {
        for (int i = 1; i <= static_cast<int>(source.countSubShapes(type)); ++i) {
            Data::IndexedName index(TopoShape::shapeName(type).c_str(), i);
            names.emplace_back(index, Data::MappedName("Base_" + index.toString()));
        }
    }
    source.setElementMap(names);
    return source;
}

// Compare geometric targets independently of the serialized element names.
gp_Pnt center(const TopoDS_Shape& shape)
{
    if (shape.ShapeType() == TopAbs_VERTEX) {
        return BRep_Tool::Pnt(TopoDS::Vertex(shape));
    }
    GProp_GProps props;
    if (shape.ShapeType() == TopAbs_EDGE) {
        BRepGProp::LinearProperties(shape, props);
    }
    else {
        BRepGProp::SurfaceProperties(shape, props);
    }
    return props.CentreOfMass();
}

::testing::AssertionResult sameTargets(const TopoShape& expected, const TopoShape& actual)
{
    const auto names = expected.getElementMap();
    if (names.empty() || names.size() != actual.getElementMap().size()) {
        return ::testing::AssertionFailure() << "Element map empty or size mismatch";
    }
    for (const auto& entry : names) {
        const auto index = actual.getIndexedName(entry.name);
        if (index != entry.index) {
            return ::testing::AssertionFailure()
                << entry.name << " resolves to " << index << " instead of " << entry.index;
        }
        const auto type = TopoShape::shapeType(index.getType());
        const auto before = expected.getSubShape(type, index.getIndex());
        const auto after = actual.getSubShape(type, index.getIndex());
        if (!center(before).IsEqual(center(after), 1e-6)
            || before.Orientation() != after.Orientation()) {
            return ::testing::AssertionFailure() << "Different geometry for " << entry.name;
        }
    }
    return ::testing::AssertionSuccess();
}

struct Coverage
{
    int unchanged = 0;
    int modified = 0;
    int generated = 0;
};

// Simulate request and response separately. The caller retains the names.
// The worker only sees OCCT geometry and the ordered selection.
TopoShape roundTrip(
    const TopoShape& original,
    const std::vector<int>& edges,
    double radius,
    Coverage& coverage,
    bool swapEdgeIds = false
)
{
    BinTools_ShapeSet request;
    const auto root = encode(request, original.getShape());
    // Retain the original subshape order explicitly, including the vertices
    // and faces whose history will be associated with the caller's names.
    std::vector<ShapeRef> sourceIds;
    for (auto type : types) {
        for (const auto& sub : original.getSubTopoShapes(type)) {
            sourceIds.push_back(encode(request, sub.getShape()));
        }
    }
    std::vector<ShapeRef> edgeIds;
    for (const auto& edge : original.getSubTopoShapes(TopAbs_EDGE)) {
        edgeIds.push_back(encode(request, edge.getShape()));
    }
    if (swapEdgeIds) {
        std::swap(edgeIds.at(0), edgeIds.at(2));
    }
    BinTools_ShapeSet input;
    transfer(request, input);
    TopoShape base(root.resolve(input));
    EXPECT_FALSE(base.getShape().IsPartner(original.getShape()));
    BRepFilletAPI_MakeFillet maker(base.getShape());
    for (int index : edges) {
        auto edge = edgeIds.at(index - 1).resolve(input);
        EXPECT_GT(base.findShape(edge), 0);
        maker.Add(radius, radius, TopoDS::Edge(edge));
    }

    BinTools_ShapeSet response;
    const auto sourceRef = encode(response, base.getShape());
    const TopoShape built(maker.Shape());
    const auto resultRef = encode(response, built.getShape());
    Part::MapperMaker history(maker);
    std::vector<HistoryRow> rows;
    for (const auto& id : sourceIds) {
        const auto shape = id.resolve(input);
        HistoryRow row {encode(response, shape), {}, {}};
        for (const auto& target : history.modified(shape)) {
            row.modified.push_back(encode(response, target));
        }
        for (const auto& target : history.generated(shape)) {
            row.generated.push_back(encode(response, target));
        }
        rows.push_back(std::move(row));
    }

    BinTools_ShapeSet decoded;
    transfer(response, decoded);
    TopoShape source(sourceRef.resolve(decoded), original.Tag, original.Hasher);
    source.setElementMap(original.getElementMap());
    TopoShape result(resultRef.resolve(decoded));
    EXPECT_FALSE(source.getShape().IsPartner(base.getShape()));
    // Reusing the caller's indexed names is sound only if the index-to-geometry
    // correspondence survives both transfers.
    EXPECT_TRUE(sameTargets(original, source));
    ReplayMapper replay;
    for (size_t n = 0; n < rows.size(); ++n) {
        const auto& row = rows[n];
        ReplayMapper::Row item {row.source.resolve(decoded), {}, {}};
        for (const auto& target : row.modified) {
            item.modified.push_back(target.resolve(decoded));
        }
        for (const auto& target : row.generated) {
            item.generated.push_back(target.resolve(decoded));
        }
        const auto before = sourceIds[n].resolve(input);
        EXPECT_EQ(item.source.ShapeType(), before.ShapeType());
        EXPECT_GT(base.findShape(before), 0);
        EXPECT_EQ(source.findShape(item.source), base.findShape(before));
        const int unchanged = built.findShape(before);
        EXPECT_EQ(unchanged, result.findShape(item.source));
        coverage.unchanged += unchanged != 0;
        coverage.modified += !item.modified.empty();
        coverage.generated += !item.generated.empty();
        auto checkHistory = [&](const Shapes& sent, const Shapes& received) {
            ASSERT_EQ(sent.size(), received.size());
            for (size_t i = 0; i < sent.size(); ++i) {
                EXPECT_EQ(sent[i].ShapeType(), received[i].ShapeType());
                EXPECT_EQ(built.findShape(sent[i]), result.findShape(received[i]));
                EXPECT_EQ(sent[i].Orientation(), received[i].Orientation());
            }
        };
        checkHistory(history.modified(before), item.modified);
        checkHistory(history.generated(before), item.generated);
        replay.rows.push_back(std::move(item));
    }
    TopoShape named;
    named.makeShapeWithElementMap(result.getShape(), replay, {source}, Part::OpCodes::Fillet);
    return named;
}

class FilletRoundTrip: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }

    static void compare(const TopoShape& source, const std::vector<int>& edges, double radius)
    {
        ASSERT_FALSE(source.getElementMap().empty());
        std::vector<TopoShape> selected;
        for (int edge : edges) {
            selected.push_back(source.getSubTopoShape(TopAbs_EDGE, edge));
        }
        TopoShape expected;
        expected.makeElementFillet(source, selected, radius, radius);
        Coverage coverage;
        auto actual = roundTrip(source, edges, radius, coverage);
        RecordProperty("unchanged", coverage.unchanged);
        RecordProperty("modified", coverage.modified);
        RecordProperty("generated", coverage.generated);
        RecordProperty("names", static_cast<int>(expected.getElementMap().size()));
        EXPECT_GT(coverage.unchanged, 0);
        EXPECT_GT(coverage.modified, 0);
        EXPECT_GT(coverage.generated, 0);
        EXPECT_NEAR(
            PartTestHelpers::getVolume(expected.getShape()),
            PartTestHelpers::getVolume(actual.getShape()),
            1e-7
        );
        for (auto type : types) {
            EXPECT_EQ(expected.countSubShapes(type), actual.countSubShapes(type));
        }
        EXPECT_TRUE(sameTargets(expected, actual));

#ifdef FCOW_TEST_PROGRAM
        // Exercise the actual IPC path with the same independent naming oracle.
        OcctWorker::Client worker {QStringLiteral(FCOW_TEST_PROGRAM)};
        Shapes selection;
        for (const auto& edge : selected) {
            selection.push_back(edge.getShape());
        }
        const auto reply = worker.fillet(
            source.getShape(),
            selection,
            OcctWorker::Sizes(selection.size(), {radius, radius})
        );
        TopoShape copy(reply.source, source.Tag, source.Hasher);
        copy.setElementMap(source.getElementMap());
        ASSERT_TRUE(sameTargets(source, copy));
        ReplayMapper replay;
        for (const auto& row : reply.history) {
            replay.rows.push_back({row.source, row.modified, row.generated});
        }
        TopoShape remote;
        remote.makeShapeWithElementMap(reply.shape, replay, {copy}, Part::OpCodes::Fillet);
        EXPECT_TRUE(sameTargets(expected, remote));
#endif
    }
};

TEST_F(FilletRoundTrip, cube)
{
    compare(namedSource(BRepPrimAPI_MakeBox(10, 10, 10).Shape()), {1}, 1);
}

TEST_F(FilletRoundTrip, rotatedBox)
{
    auto box = BRepPrimAPI_MakeBox(10, 15, 20).Shape();
    gp_Trsf placement;
    placement.SetRotation(gp_Ax1(gp_Pnt(1, 2, 3), gp_Dir(1, 1, 0)), 0.5);
    box.Location(TopLoc_Location(placement));
    compare(namedSource(box), {1}, 1);
}

TEST_F(FilletRoundTrip, namesFromPreviousFillet)
{
    auto box = namedSource(BRepPrimAPI_MakeBox(10, 10, 10).Shape());
    TopoShape first;
    first.makeElementFillet(box, {box.getSubTopoShape(TopAbs_EDGE, 1)}, 1, 1);
    first.Tag = 2;
    // An isolated fillet does not share topology with its source, so compare positions.
    const auto target = center(box.getSubShape(TopAbs_EDGE, 3));
    int opposite = static_cast<int>(first.countSubShapes(TopAbs_EDGE));
    while (opposite > 0 && !center(first.getSubShape(TopAbs_EDGE, opposite)).IsEqual(target, 1e-7)) {
        --opposite;
    }
    ASSERT_GT(opposite, 0);
    compare(first, {opposite}, 1);
}

TEST_F(FilletRoundTrip, detectsSwappedSymmetricEdgesDespiteEqualVolume)
{
    auto source = namedSource(BRepPrimAPI_MakeBox(10, 10, 10).Shape());
    TopoShape expected;
    expected.makeElementFillet(source, {source.getSubTopoShape(TopAbs_EDGE, 1)}, 1, 1);
    Coverage coverage;
    auto wrong = roundTrip(source, {1}, 1, coverage, /*swapEdgeIds=*/true);
    EXPECT_NEAR(
        PartTestHelpers::getVolume(expected.getShape()),
        PartTestHelpers::getVolume(wrong.getShape()),
        1e-7
    );
    ASSERT_FALSE(wrong.getElementMap().empty());
    EXPECT_EQ(expected.getElementMap().size(), wrong.getElementMap().size());
    EXPECT_FALSE(sameTargets(expected, wrong));
}

TEST_F(FilletRoundTrip, regression25134)
{
    TopoShape shape;
    const auto path = App::Application::getHomePath()
        + "/tests/brepfiles/oversized-fillet-25134.brep";
    shape.read(path.c_str());
    compare(namedSource(shape.getShape()), {4, 7, 21, 10}, 1);
}
}  // namespace
