// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Client.h"
#include "OcctWorkerPid.h"

#include <gtest/gtest.h>
#include <chrono>
#include <fstream>
#include <QTemporaryDir>
#include <cmath>
#include <limits>
#include <sstream>
#include <thread>
#include <utility>
#include <set>
#include <TopoDS_Solid.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRep_Builder.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepFilletAPI_MakeChamfer.hxx>
#include <BRepFilletAPI_MakeFillet.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBndLib.hxx>
#include <Bnd_Box.hxx>
#include <HLRAlgo_Projector.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Pln.hxx>
#include <GC_MakeArcOfCircle.hxx>
#include <GeomConvert.hxx>
#include <Geom_BSplineCurve.hxx>
#include <Geom_TrimmedCurve.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <gp_Circ.hxx>
#include <BRepGProp.hxx>
#include <TopoDS.hxx>
#include <BRep_Tool.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <gp_VectorWithNullMagnitude.hxx>
#include <Standard_ConstructionError.hxx>
#include <BRepExtrema_UnCompatibleShape.hxx>
#include <Standard_DimensionMismatch.hxx>
#include <Standard_NumericError.hxx>
#include <Standard_Overflow.hxx>
#include <Standard_ProgramError.hxx>
#include <Standard_TypeMismatch.hxx>
#include <StdFail_InfiniteSolutions.hxx>
#include <StdFail_NotDone.hxx>
#include <typeinfo>
#include <BRepTools.hxx>
#include <GProp_GProps.hxx>
#include <TopExp.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopExp_Explorer.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopTools_ShapeMapHasher.hxx>

namespace
{
using namespace OcctWorker;

template<class F>
void expectFailure(Failure code, F operation)
{
    try {
        operation();
        FAIL() << "Unexpected success";
    }
    catch (const Error& error) {
        EXPECT_EQ(error.code, code) << error.what();
    }
}

double volume(const TopoDS_Shape& shape)
{
    GProp_GProps properties;
    BRepGProp::VolumeProperties(shape, properties);
    return properties.Mass();
}

// The reference face as Part::Chamfer selects it: the first one that uses the edge.
TopoDS_Shape firstFace(const TopoDS_Shape& source, const TopoDS_Shape& edge)
{
    for (TopExp_Explorer face(source, TopAbs_FACE); face.More(); face.Next()) {
        for (TopExp_Explorer it(face.Current(), TopAbs_EDGE); it.More(); it.Next()) {
            if (it.Current().IsSame(edge)) {
                return face.Current();
            }
        }
    }
    return {};
}

class Worker: public ::testing::Test
{
protected:
    const Client client {QStringLiteral(WORKER_PATH)};
    const Client fixture {QStringLiteral(FIXTURE_PATH)};
    const TopoDS_Shape box = BRepPrimAPI_MakeBox(10, 10, 10).Shape();

    static Shapes edges(const TopoDS_Shape& source, std::initializer_list<int> ids)
    {
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> table;
        TopExp::MapShapes(source, TopAbs_EDGE, table);
        Shapes selected;
        for (int i : ids) {
            selected.push_back(table(i));
        }
        return selected;
    }

    Frame sample() const
    {
        return request(0x0102030405060708ULL, box, edges(box, {1}), {{1, 1}});
    }

    void simulate(const char* mode, Failure expected, int timeout = 30000)
    {
        auto input = sample();
        input.metadata["test"] = mode;
        auto test = fixture;
        test.timeoutMs = timeout;
        expectFailure(expected, [&] { decode(test.exchange(input), input); });
        EXPECT_FALSE(client.fillet(box, edges(box, {1}), {{1, 1}}).shape.IsNull());
    }
};

// The real limits are too large for a test.
struct SmallLimit
{
    explicit SmallLimit(std::size_t& limit)
        : limit(limit)
        , before(std::exchange(limit, 1 << 20))
    {}
    ~SmallLimit()
    {
        limit = before;
    }
    std::size_t& limit;
    std::size_t before;
};

TEST_F(Worker, validGeometryAndHistory)
{
    auto result = client.fillet(box, edges(box, {1}), {{1, 1}});
    ASSERT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
    EXPECT_FALSE(result.source.IsPartner(box));
    GProp_GProps properties;
    BRepGProp::VolumeProperties(result.shape, properties);
    EXPECT_NEAR(properties.Mass(), 990 + 2.5 * std::acos(-1.), 1e-7);
    EXPECT_EQ(result.history.size(), 26);
    int unchanged = 0;
    int modified = 0;
    int generated = 0;
    for (const auto& row : result.history) {
        EXPECT_FALSE(row.unchanged && row.deleted);
        unchanged += row.unchanged;
        modified += !row.modified.empty();
        generated += !row.generated.empty();
    }
    EXPECT_EQ(unchanged, 15);
    EXPECT_EQ(modified, 8);
    EXPECT_EQ(generated, 1);
}

TEST_F(Worker, deletedMatchesOcct)
{
    const auto result = client.fillet(box, edges(box, {1}), {{1, 1}});
    BRepFilletAPI_MakeFillet maker(result.source);
    maker.Add(1., 1., TopoDS::Edge(edges(result.source, {1}).front()));
    maker.Build();
    ASSERT_TRUE(maker.IsDone());
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> retained;
    TopExp::MapShapes(maker.Shape(), retained);
    int deleted = 0;
    for (const auto& row : result.history) {
        const bool expected = !retained.Contains(row.source) && maker.IsDeleted(row.source);
        EXPECT_EQ(row.deleted, expected);
        deleted += expected;
    }
    EXPECT_GT(deleted, 0);
}

TEST_F(Worker, rejectsConflictingBooleanHistory)
{
    const auto tool = BRepPrimAPI_MakeBox(gp_Pnt(5, 0, 0), 10, 10, 10).Shape();
    const auto input = booleanRequest(42, {box, tool}, BooleanOp::Cut, 0);
    const auto reply = client.exchange(input);
    const auto result = decode(reply, input);
    for (std::size_t i = 0; i < result.history.size(); ++i) {
        const auto& entry = result.history[i];
        if (entry.source.ShapeType() != TopAbs_FACE || entry.modified.empty() || entry.unchanged) {
            continue;
        }
        auto bad = reply;
        auto& row = bad.metadata["history"][i];
        row["deleted"] = true;
        expectFailure(Failure::Invalid, [&] { decode(bad, input); });
        row["deleted"] = false;
        row["generated"] = row["modified"];
        expectFailure(Failure::Invalid, [&] { decode(bad, input); });
        row["modified"] = Json::array();
        row["deleted"] = true;
        EXPECT_NO_THROW(decode(bad, input));  // Removed sources may generate shapes.
        row["deleted"] = false;
        row["generated"] = Json::array();
        row["modified"] = Json::array({{1, 0}});  // First output is a vertex.
        expectFailure(Failure::Invalid, [&] { decode(bad, input); });
        return;
    }
    FAIL() << "Expected a trimmed face";
}

TEST_F(Worker, booleanPreservesFreeFlags)
{
    auto frozen = BRepPrimAPI_MakeBox(2, 2, 2).Shape();
    frozen.Free(false);
    auto editable = BRepPrimAPI_MakeBox(3, 3, 3).Shape();
    editable.Free(true);
    auto input = booleanRequest(43, {editable, frozen}, BooleanOp::Cut, 0);
    EXPECT_TRUE(editable.Free());
    EXPECT_FALSE(frozen.Free());
    input.metadata["operands"].erase(0);
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
}

TEST_F(Worker, regression25134)
{
    BRep_Builder builder;
    TopoDS_Shape shape;
    ASSERT_TRUE(BRepTools::Read(shape, BREP_PATH, builder));
    auto selection = edges(shape, {4, 7, 21, 10});
    // Different OCCT versions may reject the radius normally or crash.
    try {
        client.fillet(shape, selection, Sizes(4, {35, 35}));
        FAIL() << "Invalid radius accepted";
    }
    catch (const Error& error) {
        EXPECT_TRUE(error.code == Failure::Crash || error.code == Failure::Model) << error.what();
        RecordProperty("oversized", error.code == Failure::Crash ? "crash" : "model_error");
    }
    auto result = client.fillet(shape, selection, Sizes(4, {1, 1}));
    EXPECT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
}

TEST_F(Worker, invalidRequestAndModelFailure)
{
    auto input = sample();
    input.metadata["edges"][0][0] = 0;
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    expectFailure(Failure::Invalid, [&] { request(1, box, {}, {{1, 1}}); });
    // OCCT judges the values, as in a local run.
    expectFailure(Failure::Model, [&] { client.fillet(box, edges(box, {1}), {{-1, -1}}); });
    expectFailure(Failure::Model, [&] { client.fillet(box, edges(box, {1}), {{100, 100}}); });
}

TEST_F(Worker, chamferChecksFaceAndUnits)
{
    const auto selected = edges(box, {1});
    Shapes adjacent;
    TopoDS_Shape unrelated;
    for (TopExp_Explorer it(box, TopAbs_FACE); it.More(); it.Next()) {
        TopExp_Explorer edge(it.Current(), TopAbs_EDGE);
        while (edge.More() && !edge.Current().IsSame(selected.front())) {
            edge.Next();
        }
        if (edge.More()) {
            adjacent.push_back(it.Current());
        }
        else {
            unrelated = it.Current();
        }
    }
    ASSERT_EQ(adjacent.size(), 2U);
    ASSERT_FALSE(unrelated.IsNull());
    for (const auto& face : adjacent) {
        const auto reply = client.chamfer(box, selected, {{1, 2}}, {{face}, false});
        EXPECT_TRUE(BRepCheck_Analyzer(reply.shape).IsValid());
        EXPECT_FALSE(reply.history.empty());
        // Both orientations have identical volume. Match each original face
        // by table position and measure the strip actually removed from it.
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> original, decoded;
        TopExp::MapShapes(box, TopAbs_FACE, original);
        TopExp::MapShapes(reply.source, TopAbs_FACE, decoded);
        int checked = 0;
        for (const auto& row : reply.history) {
            if (row.source.ShapeType() != TopAbs_FACE || row.modified.empty()) {
                continue;
            }
            const auto& before = original(decoded.FindIndex(row.source));
            if (!before.IsSame(adjacent[0]) && !before.IsSame(adjacent[1])) {
                continue;
            }
            ASSERT_EQ(row.modified.size(), 1U);
            GProp_GProps surface;
            BRepGProp::SurfaceProperties(row.modified.front(), surface);
            EXPECT_NEAR(surface.Mass(), before.IsSame(face) ? 90.0 : 80.0, 1e-6);
            ++checked;
        }
        EXPECT_EQ(checked, 2);
    }
    auto input = chamferRequest(21, box, selected, {{1, 2}}, {{unrelated}, false});
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    input = chamferRequest(22, box, selected, {{1, 0.5}}, {{adjacent.front()}, true});
    input.metadata["byAngle"] = 1;
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    input.metadata.erase("byAngle");
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    input.metadata["byAngle"] = true;
    input.metadata["faces"] = Json::array();
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    const auto angled = client.chamfer(box, selected, {{1, 0.5}}, {{adjacent.front()}, true});
    EXPECT_NEAR(volume(angled.shape), 1000 - 5 * std::tan(0.5), 1e-6);
}

TEST_F(Worker, sizePairPerEdge)
{
    // BRepFilletAPI keeps the order and the direction of both sizes of every edge.
    const auto selected = edges(box, {1, 5, 9});
    const Sizes sizes {{1, 1}, {2, 1}, {1, 3}};
    BRepFilletAPI_MakeFillet fillet(box);
    BRepFilletAPI_MakeChamfer chamfer(box);
    Chamfer params {{}, false};
    for (std::size_t i = 0; i < selected.size(); ++i) {
        const auto& edge = TopoDS::Edge(selected[i]);
        params.faces.push_back(firstFace(box, edge));
        fillet.Add(sizes[i].first, sizes[i].second, edge);
        chamfer.Add(sizes[i].first, sizes[i].second, edge, TopoDS::Face(params.faces.back()));
    }
    const std::pair<TopoDS_Shape, Result> results[] = {
        {fillet.Shape(), client.fillet(box, selected, sizes)},
        {chamfer.Shape(), client.chamfer(box, selected, sizes, params)},
    };
    for (const auto& [local, remote] : results) {
        EXPECT_TRUE(BRepCheck_Analyzer(remote.shape).IsValid());
        EXPECT_NEAR(volume(remote.shape), volume(local), 1e-7);
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> expected, actual;
        TopExp::MapShapes(local, TopAbs_VERTEX, expected);
        TopExp::MapShapes(remote.shape, TopAbs_VERTEX, actual);
        ASSERT_EQ(actual.Extent(), expected.Extent());
        for (int i = 1; i <= expected.Extent(); ++i) {
            EXPECT_TRUE(BRep_Tool::Pnt(TopoDS::Vertex(actual(i)))
                            .IsEqual(BRep_Tool::Pnt(TopoDS::Vertex(expected(i))), 1e-7));
        }
    }
}

TEST_F(Worker, zeroSizeAtOneEnd)
{
    const auto selected = edges(box, {1});
    for (const Sizes& sizes : {Sizes {{0, 1}}, Sizes {{1, 0}}}) {
        const auto result = client.fillet(box, selected, sizes);
        EXPECT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
        EXPECT_NEAR(volume(result.shape), 999.24045, 1e-5);
        expectFailure(Failure::Model, [&] {
            client.chamfer(box, selected, sizes, {{firstFace(box, selected.front())}, false});
        });
    }
}

TEST_F(Worker, rejectsMalformedSizes)
{
    const auto selected = edges(box, {1, 5});
    const Sizes sizes {{1, 1}, {1, 2}};
    const Chamfer params {{firstFace(box, selected[0]), firstFace(box, selected[1])}, false};
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const Sizes& bad : {Sizes {}, Sizes {{1, 1}}, Sizes {{1, 1}, {1, 1}, {1, 1}},
                             Sizes {{1, 1}, {1, inf}}, Sizes {{nan, 1}, {1, 1}}}) {
        expectFailure(Failure::Invalid, [&] { request(1, box, selected, bad); });
        expectFailure(Failure::Invalid, [&] { chamferRequest(1, box, selected, bad, params); });
    }
    // The worker must not rely on the checks of the sender.
    for (auto input : {request(1, box, selected, sizes), chamferRequest(1, box, selected, sizes, params)}) {
        ASSERT_EQ(client.exchange(input).metadata.at("status"), "OK");
        for (const char* bad : {"null", "1", "[]", "[[1,1]]", "[[1,1],[1,1],[1,1]]", "[[1,1],[1]]",
                                "[[1,1],[1,1,1]]", "[[1,1],1]", "[[1,1],[1,null]]", "[[1,1],[1,\"1\"]]",
                                "[[1,1],[1,true]]"}) {
            SCOPED_TRACE(bad);
            input.metadata["sizes"] = Json::parse(bad);
            EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
        }
        input.metadata.erase("sizes");
        EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    }
}

TEST_F(Worker, unsuitableEdgeIsModelError)
{
    // A sphere has one seam and two degenerated edges.
    const auto sphere = BRepPrimAPI_MakeSphere(5).Shape();
    int degenerated = 0;
    for (int i : {1, 2, 3}) {
        SCOPED_TRACE(i);
        const auto selected = edges(sphere, {i});
        degenerated += BRep_Tool::Degenerated(TopoDS::Edge(selected.front()));
        const Sizes sizes {{0.3, 0.3}};
        expectFailure(Failure::Model, [&] { client.fillet(sphere, selected, sizes); });
        expectFailure(Failure::Model, [&] {
            client.chamfer(sphere, selected, sizes, {{firstFace(sphere, selected.front())}, false});
        });
    }
    EXPECT_EQ(degenerated, 2);
}

TEST_F(Worker, booleanKeepsOperandOrderAndHistory)
{
    const auto left = BRepPrimAPI_MakeBox(gp_Pnt(-7, 0, 0), 10, 10, 10).Shape();
    const auto right = BRepPrimAPI_MakeBox(gp_Pnt(6, 0, 0), 10, 10, 10).Shape();
    const Shapes operands {box, left, right};
    auto check = [&](BooleanOp op, double volume) {
        const auto result = client.booleanOperation(operands, op, 1e-7);
        ASSERT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
        EXPECT_EQ(result.source.NbChildren(), 3);
        EXPECT_EQ(result.history.size(), 78U);
        GProp_GProps properties;
        BRepGProp::VolumeProperties(result.shape, properties);
        EXPECT_NEAR(properties.Mass(), volume, 1e-6);
    };
    check(BooleanOp::Cut, 300);
    check(BooleanOp::Fuse, 2300);
    check(BooleanOp::Common, 700);
    expectFailure(Failure::Invalid, [&] { client.booleanOperation({box}, BooleanOp::Cut, 0); });
    auto input = booleanRequest(31, operands, BooleanOp::Cut, 0);
    auto swapped = client.exchange(input);
    ASSERT_EQ(swapped.metadata.at("status"), "OK");
    std::swap(swapped.metadata["operands"][0], swapped.metadata["operands"][1]);
    expectFailure(Failure::Invalid, [&] { decode(swapped, input); });
    input.metadata["fuzzyMm"] = -1;
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
}

TEST_F(Worker, sectionReturnsEdgesWithHistory)
{
    const auto rod = BRepPrimAPI_MakeSphere(gp_Pnt(5, 5, 10), 3).Shape();
    for (bool approximation : {false, true}) {
        const auto result = client.booleanOperation({box, rod}, BooleanOp::Section, 1e-7, approximation);
        ASSERT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
        EXPECT_FALSE(TopExp_Explorer(result.shape, TopAbs_FACE).More());
        GProp_GProps properties;
        BRepGProp::LinearProperties(result.shape, properties);
        EXPECT_NEAR(properties.Mass(), 6 * std::acos(-1.), 1e-6);
        int generated = 0;
        for (const auto& row : result.history) {
            generated += int(!row.generated.empty());
        }
        EXPECT_GE(generated, 2);
    }
    const auto far = BRepPrimAPI_MakeBox(gp_Pnt(50, 0, 0), 10, 10, 10).Shape();
    const auto empty = client.booleanOperation({box, far}, BooleanOp::Section, 0);
    EXPECT_FALSE(TopExp_Explorer(empty.shape, TopAbs_VERTEX).More());

    auto input = booleanRequest(32, {box, rod}, BooleanOp::Section, 0);
    input.metadata.erase("approximation");
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
}

void checkChildFaces(const Result& reply)
{
    TopoDS_Iterator operand(reply.source);
    int count = 0;
    for (TopoDS_Iterator child(operand.Value()); child.More(); child.Next()) {
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
        TopExp::MapShapes(child.Value(), TopAbs_FACE, faces);
        bool mapped = false;
        for (const auto& row : reply.history) {
            if (faces.Contains(row.source) && !row.modified.empty()) {
                mapped = true;
                EXPECT_FALSE(row.deleted);
            }
        }
        EXPECT_TRUE(mapped) << "child " << count;
        ++count;
    }
    EXPECT_EQ(count, 2);
}

TEST_F(Worker, wireOffsetKeepsPlacementAndHistory)
{
    gp_Trsf move;
    move.SetTranslation({20, 0, 5});
    const TopoDS_Wire circle = BRepBuilderAPI_MakeWire(
        BRepBuilderAPI_MakeEdge(gp_Circ(gp::XOY(), 3)).Edge()).Wire();
    const auto moved = circle.Moved(move);
    const auto length = [](const TopoDS_Shape& shape) {
        GProp_GProps properties;
        BRepGProp::LinearProperties(shape, properties);
        return properties;
    };
    const auto result = length(client.wireOffset(moved, {moved}, {.distance = 2, .join = 0}).shape);
    EXPECT_NEAR(result.Mass(), 10 * std::acos(-1.), 1e-6);
    EXPECT_NEAR(result.CentreOfMass().X(), 20, 1e-6);
    EXPECT_NEAR(result.CentreOfMass().Z(), 5, 1e-6);

    // Only the planar mode can offset a single line, because the line has no plane.
    const TopoDS_Shape line = BRepBuilderAPI_MakeWire(
        BRepBuilderAPI_MakeEdge(gp_Pnt(0, 0, 0), gp_Pnt(10, 0, 0)).Edge()).Wire();
    WireOffset params {.distance = 1, .join = 0, .planar = true, .resetPlacement = false};
    const auto reply = client.wireOffset({}, {line}, params);
    EXPECT_GT(length(reply.shape).Mass(), 20);
    int generated = 0;
    for (const auto& row : reply.history) {
        generated += int(!row.generated.empty());
    }
    EXPECT_GE(generated, 1);

    auto input = wireOffsetRequest(33, {}, {line}, params);
    input.metadata["join"] = 7;
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
    expectFailure(Failure::Invalid, [&] { client.wireOffset({}, {box}, params); });
}

TEST_F(Worker, loftRejectsForgedHistory)
{
    const auto square = [](double z, double size) -> TopoDS_Shape {
        return BRepBuilderAPI_MakePolygon(gp_Pnt(0, 0, z), gp_Pnt(size, 0, z), gp_Pnt(size, size, z),
                                          gp_Pnt(0, size, z), true).Wire();
    };
    const Shapes sections {square(0, 10), square(5, 10)};
    EXPECT_NEAR(std::abs(volume(client.loft({}, sections, {.solid = true}).shape)), 500, 1e-6);
    const auto input = loftRequest(34, {}, sections, {.solid = true});
    const auto reply = client.exchange(input);
    ASSERT_EQ(reply.metadata.at("status"), "OK");
    EXPECT_NO_THROW(decode(reply, input));
    for (const Json& forged : {Json {9999, 0}, Json {0, 1}, Json {0, 0, 0}, Json {9999, 0, 0, 1},
                               reply.metadata.at("outputs").at(0)}) {
        auto bad = reply;
        bad.metadata["history"][0]["generated"] = Json::array({forged});
        expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    }
}

TEST_F(Worker, pipeShellReturnsEndSections)
{
    const TopoDS_Shape spine = BRepBuilderAPI_MakeWire(
        BRepBuilderAPI_MakeEdge(gp_Pnt(0, 0, 0), gp_Pnt(0, 0, 10)).Edge()).Wire();
    const TopoDS_Shape square = BRepBuilderAPI_MakePolygon(
        gp_Pnt(0, 0, 0), gp_Pnt(2, 0, 0), gp_Pnt(2, 2, 0), gp_Pnt(0, 2, 0), true).Wire();
    PipeShell params {.ends = true};
    const auto reply = client.pipeShell({square}, spine, {square}, params);
    ASSERT_EQ(reply.extra.size(), 1);
    ASSERT_EQ(reply.extra.front().size(), 2);
    GProp_GProps last;
    BRepGProp::LinearProperties(reply.extra.front().back(), last);
    EXPECT_NEAR(last.CentreOfMass().Z(), 10, 1e-6);
    // Without named shapes there is no history.
    for (const auto& row : client.pipeShell({}, spine, {square}, params).history) {
        EXPECT_TRUE(row.modified.empty() && row.generated.empty());
    }
    EXPECT_TRUE(client.pipeShell({}, spine, {square}, {.solid = true}).extra.empty());

    const auto input = pipeShellRequest(35, {square}, spine, {square}, params);
    auto bad = client.exchange(input);
    ASSERT_EQ(bad.metadata.at("status"), "OK");
    bad.metadata["extra"][0].erase(0);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    for (const auto& [key, value] : {std::pair {"mode", 9}, {"transition", 3}, {"named", 2}}) {
        auto forged = input;
        forged.metadata[key] = value;
        EXPECT_EQ(client.exchange(forged).metadata.at("status"), "INVALID_REQUEST") << key;
    }
    expectFailure(Failure::Invalid, [&] { client.pipeShell({}, box, {square}, params); });
}

TEST_F(Worker, surfaceReturnsCopiesResultsAndHistory)
{
    const auto square = [](double from, double to) -> TopoDS_Shape {
        return BRepBuilderAPI_MakePolygon(gp_Pnt(from, from, 0), gp_Pnt(to, from, 0),
                                          gp_Pnt(to, to, 0), gp_Pnt(from, to, 0), true).Wire();
    };
    const auto area = [](const TopoDS_Shape& shape) {
        GProp_GProps properties;
        BRepGProp::SurfaceProperties(shape, properties);
        return properties.Mass();
    };
    // Two groups in one request, as for the compounds of a face maker.
    const auto outer = square(0, 10), hole = square(2, 4), other = square(20, 25);
    const Part::SurfaceCall faces {
        Part::SurfaceOp::BullseyeFaces, {outer, hole, other, outer, hole, other}, {2, 1}, {}};
    const auto reply = client.surface(faces);
    ASSERT_EQ(reply.shapes.size(), 6);
    ASSERT_EQ(reply.results.size(), 2);
    ASSERT_EQ(reply.results[0].size(), 1);
    ASSERT_EQ(reply.results[1].size(), 1);
    EXPECT_NEAR(area(reply.results[0][0]), 96, 1e-6);
    EXPECT_NEAR(area(reply.results[1][0]), 25, 1e-6);
    // The names depend on this: the results use the elements of the copies.
    EXPECT_FALSE(reply.shapes[0].IsPartner(outer));
    EXPECT_TRUE(reply.shapes[0].IsSame(reply.shapes[3]));
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> used;
    TopExp::MapShapes(reply.results[0][0], TopAbs_EDGE, used);
    for (TopExp_Explorer it(reply.shapes[0], TopAbs_EDGE); it.More(); it.Next()) {
        EXPECT_TRUE(used.Contains(it.Current()));
    }

    const TopoDS_Shape across = BRepBuilderAPI_MakeEdge(gp_Pnt(-1, 5, 0), gp_Pnt(11, 5, 0)).Edge();
    Part::SurfaceCall join {Part::SurfaceOp::JoinWires, {}, {1, 1, 0, 1}, {1e-6, 1e-12}};
    for (TopExp_Explorer it(outer, TopAbs_EDGE); it.More(); it.Next()) {
        join.shapes.push_back(it.Current());
    }
    join.shapes.push_back(across);
    const auto joined = client.surface(join);
    ASSERT_EQ(joined.steps.size(), 1);
    int wires = 0;
    for (TopExp_Explorer it(joined.steps[0].shape, TopAbs_WIRE); it.More(); it.Next()) {
        ++wires;
    }
    EXPECT_EQ(wires, 2);

    const auto input = surfaceRequest(36, faces);
    const auto frame = client.exchange(input);
    EXPECT_NO_THROW(decode(frame, input));
    auto forged = frame;
    forged.metadata["shapes"].erase(0);
    expectFailure(Failure::Invalid, [&] { decode(forged, input); });
    forged = frame;
    forged.metadata["shapes"][0] = frame.metadata.at("shapes").at(1);
    expectFailure(Failure::Invalid, [&] { decode(forged, input); });
    forged = frame;
    forged.metadata["results"][0][0] = Json {9999, 0};
    expectFailure(Failure::Invalid, [&] { decode(forged, input); });
}

TEST_F(Worker, surfaceReportsTypeOfModelFailure)
{
    const auto type = [&](const Part::SurfaceCall& call) -> std::string {
        try {
            client.surface(call);
        }
        catch (const ModelError& error) {
            return error.type;
        }
        return "";
    };
    // A wire that is not planar.
    const TopoDS_Shape bent = BRepBuilderAPI_MakePolygon(
        gp_Pnt(0, 0, 0), gp_Pnt(5, 0, 2), gp_Pnt(5, 5, 0), gp_Pnt(0, 5, 3), true).Wire();
    EXPECT_EQ(type({Part::SurfaceOp::FaceFromWires, {TopoDS_Shape(), bent}, {0}, {}}),
              typeid(StdFail_NotDone).name());
    // Each operation rejects missing arguments, and the process stays usable.
    for (int op = 0; op < int(Part::SurfaceOp::Count); ++op) {
        if (op == int(Part::SurfaceOp::FixFaces)) {
            continue;  // It needs only a shape.
        }
        EXPECT_EQ(type({Part::SurfaceOp(op), {bent}, {9999}, {}}),
                  typeid(Standard_ConstructionError).name())
            << op;
    }
    {
        const SmallLimit limit(maxMetadata);
        EXPECT_THROW(surfaceRequest(38, {Part::SurfaceOp::FixFaces, {bent}, {},
                                         std::vector<double>(400000)}), Error);
    }
    auto input = surfaceRequest(37, {Part::SurfaceOp::Sections, {bent}, {}, {}});
    input.metadata["kind"] = int(Part::SurfaceOp::Count);
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
}

TEST_F(Worker, surfaceAcceptsCorrectedEdgeRange)
{
    const Handle(Geom_TrimmedCurve) arc =
        GC_MakeArcOfCircle(gp_Pnt(5, 0, 0), gp_Pnt(0, 5, 0), gp_Pnt(-5, 0, 0)).Value();
    const Handle(Geom_BSplineCurve) spline = GeomConvert::CurveToBSplineCurve(arc);
    const TopoDS_Edge bow = BRepBuilderAPI_MakeEdge(spline).Edge();
    const double end = spline->LastParameter() + 5e-14;
    BRep_Builder().Range(bow, spline->FirstParameter(), end);
    const TopoDS_Edge line = BRepBuilderAPI_MakeEdge(
        TopExp::LastVertex(bow), TopExp::FirstVertex(bow)).Edge();
    const TopoDS_Shape wire = BRepBuilderAPI_MakeWire(bow, line).Wire();

    const auto reply = client.surface({Part::SurfaceOp::FaceFromWires, {TopoDS_Shape(), wire}, {0}, {}});
    double first, last;
    BRep_Tool::Range(TopoDS::Edge(TopExp_Explorer(reply.shapes.at(1), TopAbs_EDGE).Current()), first, last);
    EXPECT_NE(last, end);  // Without a correction by OCCT this test checks nothing.
    EXPECT_NEAR(last, end, 1e-9);
}

TEST_F(Worker, draftDefeaturingAndPrism)
{
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
    TopExp::MapShapes(box, TopAbs_FACE, faces);
    const gp_Pln ground(gp::XOY());
    const auto draft = client.draft(box, {faces(1)}, {gp::DZ(), 0.1, ground, false});
    EXPECT_NE(volume(draft.shape), volume(box));
    EXPECT_TRUE(draft.message.empty());
    // OCCT rejects the bottom face. With retry the other face still gets its draft.
    const auto partial = client.draft(box, {faces(5), faces(1)}, {gp::DZ(), 0.1, ground, true});
    EXPECT_FALSE(partial.message.empty());
    EXPECT_NEAR(volume(partial.shape), volume(draft.shape), 1e-6);
    expectFailure(Failure::Invalid, [&] { client.defeaturing(box, {}); });

    const TopoDS_Face profile = BRepBuilderAPI_MakeFace(gp_Pln(gp::XOY()), 0, 2, 0, 3);
    const TopoDS_Face roof = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0, 0, 5), gp::DZ()));
    const auto prism = client.prismUntil({profile}, profile, profile, {}, roof, gp::DZ(), 2);
    EXPECT_NEAR(std::abs(volume(prism.shape)), 30, 1e-6);
    ASSERT_EQ(prism.extra.size(), 1);
    EXPECT_EQ(prism.extra.front().size(), 1);
    const auto input = prismUntilRequest(37, {profile}, profile, profile, {}, roof, gp::DZ(), 2);
    auto bad = client.exchange(input);
    ASSERT_EQ(bad.metadata.erase("extra"), 1u);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
}

TEST_F(Worker, plainOperations)
{
    const HLRAlgo_Projector projector(gp_Ax2(gp::Origin(), gp_Dir(1, 2, 3)));
    const auto count = [](const TopoDS_Shape& shape) {
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> edges;
        if (!shape.IsNull()) {
            TopExp::MapShapes(shape, TopAbs_EDGE, edges);
        }
        return edges.Extent();
    };
    for (bool polygon : {false, true}) {
        const auto lines = client.hiddenLines(box, projector, {.polygon = polygon});
        EXPECT_EQ(count(lines.visible[Part::HiddenLines::Sharp]), 9);
        EXPECT_EQ(count(lines.hidden[Part::HiddenLines::Sharp]), 3);
        EXPECT_TRUE(lines.visible[Part::HiddenLines::Iso].IsNull());
    }
    // The projection plane does not go through the origin, and the perspective has a focus.
    for (const auto& moved : {HLRAlgo_Projector(gp_Ax2(gp_Pnt(7, -3, 5), gp_Dir(1, 2, 3))),
                              HLRAlgo_Projector(gp_Ax2(gp_Pnt(7, -3, 5), gp_Dir(1, 2, 3)), 200)}) {
        const auto bounds = [](const TopoDS_Shape& shape) {
            Bnd_Box box;
            BRepBndLib::Add(shape, box);
            return box;
        };
        const auto kind = Part::HiddenLines::Sharp;
        const auto actual = bounds(client.hiddenLines(box, moved, {}).visible[kind]);
        const auto expected = bounds(Part::Occt::hiddenLines(box, moved, {}).visible[kind]);
        EXPECT_LT(actual.CornerMin().Distance(expected.CornerMin()), 1e-6);
        EXPECT_LT(actual.CornerMax().Distance(expected.CornerMax()), 1e-6);
    }
    std::string warnings;
    const Shapes cross {BRepBuilderAPI_MakeEdge(gp_Pnt(-1, 0, 0), gp_Pnt(1, 0, 0)).Shape(),
                        BRepBuilderAPI_MakeEdge(gp_Pnt(0, -1, 0), gp_Pnt(0, 1, 0)).Shape()};
    EXPECT_EQ(count(client.splitFlat(cross, 1e-7, true, warnings)), 4);
    EXPECT_TRUE(warnings.empty());
    expectFailure(Failure::Model, [&] { client.splitFlat({cross[0]}, 1e-7, true, warnings); });

    const auto input = splitFlatRequest(40, cross, 1e-7, true);
    auto bad = client.exchange(input);
    EXPECT_FALSE(client.hiddenLines(box, projector, {.isoCount = 1001}).visible[Part::HiddenLines::Iso].IsNull());

    // The plain operations share an envelope. Only hidden lines can have null groups.
    auto revolution = input;
    revolution.metadata["operation"] = "revolutionUntil";
    auto empty = bad;
    empty.metadata["shapes"] = Json::array({nullptr});
    expectFailure(Failure::Invalid, [&] { decode(empty, revolution); });
    bad.metadata["shapes"].push_back(nullptr);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
}

TEST_F(Worker, repairReturnsShapeAndStates)
{
    using Part::Repair;
    const auto inside = box.Reversed();
    const auto states = client.repair(Repair::Classify, {box, inside}, {}).states;
    EXPECT_EQ(states, (std::vector<int> {TopAbs_OUT, TopAbs_IN}));

    Shapes faces;
    for (TopExp_Explorer it(box, TopAbs_FACE); it.More(); it.Next()) {
        faces.push_back(it.Current());
    }
    const auto values = Part::Occt::sewingValues({});
    const auto solid = client.repair(Repair::SewSolid, faces, values).shape;
    EXPECT_NEAR(volume(solid), 1000, 1e-7);
    EXPECT_EQ(client.repair(Repair::Sew, faces, values).shape.ShapeType(), TopAbs_SHELL);

    TopExp_Explorer shell(box, TopAbs_SHELL);
    const auto valid = client.repair(Repair::SewShell, {shell.Current()}, {});
    EXPECT_TRUE(valid.shape.IsNull() && valid.states.empty());

    // FreeCAD shows this message.
    try {
        client.repair(Repair::SewSolid, {faces[0]}, values);
        FAIL();
    }
    catch (const Error& error) {
        EXPECT_EQ(error.code, Failure::Model);
        EXPECT_STREQ(error.what(), "TopoDS::Shell");
    }
    // A missing value or shape is a defect of the request, not of the model.
    expectFailure(Failure::Invalid, [&] { client.repair(Repair::Fix, {box}, {1}); });
    expectFailure(Failure::Invalid, [&] { client.repair(Repair::Sew, {box}, {}); });
    expectFailure(Failure::Invalid, [&] { client.repair(static_cast<Repair>(99), {box}, {}); });

    const auto input = repairRequest(41, Repair::Classify, {box}, {});
    auto bad = client.exchange(input);
    bad.metadata["states"].push_back(0);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad.metadata["states"] = {TopAbs_UNKNOWN + 1};
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
}

TEST_F(Worker, refineJoinsTheOperation)
{
    const auto next = BRepPrimAPI_MakeBox(gp_Pnt(10, 0, 0), 10, 10, 10).Shape();
    const auto faces = [](const TopoDS_Shape& shape) {
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> found;
        TopExp::MapShapes(shape, TopAbs_FACE, found);
        return found.Extent();
    };
    auto joined = client;
    joined.steps = Part::FollowUpStep::Refine | Part::FollowUpStep::Orient | Part::FollowUpStep::Check;
    const auto fused = joined.booleanOperation({box, next}, BooleanOp::Fuse, 0);
    EXPECT_EQ(faces(fused.shape), 10);
    ASSERT_TRUE(fused.followed.valid && fused.followed.states && fused.followed.refined);
    EXPECT_TRUE(*fused.followed.valid);
    const auto& refined = *fused.followed.refined;
    EXPECT_TRUE(refined.source.IsEqual(fused.shape));
    EXPECT_EQ(faces(refined.shape), 6);
    EXPECT_NEAR(std::abs(volume(refined.shape)), 2000, 1e-6);

    // The same as in FreeCAD, also for the images of intermediate shapes.
    Part::Occt::RefineMaker local(fused.shape);
    EXPECT_EQ(faces(local.Shape()), 6);
    for (const auto& row : refined.history) {
        EXPECT_EQ(row.modified.size(), std::size_t(local.Modified(row.source).Extent()));
        EXPECT_EQ(row.deleted, bool(local.IsDeleted(row.source)));
    }

    const auto alone = client.refine(fused.shape);
    EXPECT_FALSE(alone.source.IsPartner(fused.shape));
    ASSERT_TRUE(alone.followed.refined);
    EXPECT_EQ(faces(alone.followed.refined->shape), 6);
    EXPECT_FALSE(client.booleanOperation({box, next}, BooleanOp::Fuse, 0).followed.refined);

    gp_Trsf mirror;
    mirror.SetMirror(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)));
    const auto swept = joined.sweep(fused.shape, {.kind = Part::SweepSpec::Transform, .transform = mirror});
    EXPECT_EQ(faces(swept.shape), 10);
    ASSERT_TRUE(swept.followed.valid && swept.followed.states && swept.followed.refined);
    EXPECT_EQ(faces(swept.followed.refined->shape), 6);

    const auto input = refineRequest(42, fused.shape);
    const auto good = client.exchange(input);
    auto bad = good;
    bad.metadata["then"].erase("refine");
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad = good;
    bad.metadata["then"]["refine"]["modified"].erase(0);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad = good;
    bad.metadata["then"]["refine"]["deleted"] = {100000};
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
}

TEST_F(Worker, rebuildKeepsHistory)
{
    Shapes faces;
    for (TopExp_Explorer it(box, TopAbs_FACE); it.More(); it.Next()) {
        faces.push_back(BRepBuilderAPI_Copy(it.Current()).Shape());
    }
    const auto sewn = client.rebuild(faces, faces, Part::Rebuild::Sew,
                                     Part::Occt::sewingValues({.solid = true}));
    EXPECT_NEAR(volume(sewn.shape), 1000, 1e-7);
    int modified = 0;
    for (const auto& row : sewn.history) {
        modified += !row.modified.empty();
    }
    EXPECT_GT(modified, 0);
}

// Each option must reach the same argument as in FreeCAD.
TEST_F(Worker, sewingOptions)
{
    const auto plate = [](const gp_Pnt& corner, const gp_Dir& normal) {
        return BRepBuilderAPI_MakeFace(gp_Pln(gp_Ax3(corner, normal, gp::DY())), 0, 10, 0, 10).Shape();
    };
    // Three faces at one edge, and one face with a gap.
    const Shapes faces {plate(gp::Origin(), gp::DZ()), plate(gp::Origin(), gp::DX()),
                        plate(gp::Origin(), gp_Dir(1, 0, 1)), plate(gp_Pnt(0, 10.01, 0), gp::DZ())};
    const auto edges = [](const TopoDS_Shape& shape) {
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> found;
        TopExp::MapShapes(shape, TopAbs_EDGE, found);
        return found.Extent();
    };
    std::set<int> results;
    for (const auto& params : {Part::Sewing {}, Part::Sewing {.nonManifold = true},
                               Part::Sewing {.tolerance = 0.1, .nonManifold = true},
                               Part::Sewing {.cutting = false}}) {
        BRepBuilderAPI_Sewing sewing(params.tolerance, params.sew, params.analysis, params.cutting,
                                     params.nonManifold);
        for (const auto& face : faces) {
            sewing.Add(face);
        }
        sewing.Perform();
        const int expected = edges(sewing.SewedShape());
        results.insert(expected);
        const auto reply = client.rebuild(faces, faces, Part::Rebuild::Sew,
                                          Part::Occt::sewingValues(params));
        EXPECT_EQ(edges(reply.shape), expected);
    }
    EXPECT_GE(results.size(), 3u);
}

TEST_F(Worker, invalidResultIsReported)
{
    // The boundary crosses itself.
    BRepBuilderAPI_MakePolygon bow;
    for (const auto& corner : {gp_Pnt(0, 0, 0), gp_Pnt(10, 10, 0), gp_Pnt(10, 0, 0), gp_Pnt(0, 10, 0)}) {
        bow.Add(corner);
    }
    bow.Close();
    const TopoDS_Shape crossed = BRepBuilderAPI_MakeFace(gp_Pln(), bow.Wire()).Shape();
    auto joined = client;
    joined.steps = Part::FollowUpStep::Check;
    const auto reply = joined.rebuild({crossed}, {crossed}, Part::Rebuild::Sew,
                                      Part::Occt::sewingValues({.load = true}));
    ASSERT_TRUE(reply.followed.valid);
    EXPECT_FALSE(*reply.followed.valid);
    EXPECT_FALSE(BRepCheck_Analyzer(reply.shape).IsValid());
}

TEST_F(Worker, primitivesMatchLocal)
{
    using Part::PrimitiveSpec;
    const TopoDS_Shape path = BRepBuilderAPI_MakeEdge(gp_Pnt(2, 0, 0), gp_Pnt(3, 0, 5));
    const std::vector<PrimitiveSpec> all {
        {PrimitiveSpec::Box, {1, 2, 3, 4, 5, 6, 1, 1, 2}},
        {PrimitiveSpec::Wedge, {0, 0, 0, 2, 2, 10, 10, 10, 8, 8}},
        {PrimitiveSpec::Cylinder, {2, 5, 1.5}},
        {PrimitiveSpec::ObliqueCylinder, {2, 5, 1.5, 1, 2, 5}},
        {PrimitiveSpec::Cone, {1, 2, 5, 1.5}},
        {PrimitiveSpec::Sphere, {2, -1, 1, 3}},
        {PrimitiveSpec::Ellipsoid, {1, 2, 3, -1, 1, 3}},
        {PrimitiveSpec::Torus, {10, 2, -1, 1, 3}},
        {PrimitiveSpec::RevolvedTorus, {10, 2, -1, 1, 3, 1}},
        {PrimitiveSpec::Prism, {0, 0, 5, 0, 0, 0, 2, 0, 0, 2, 2, 0, 0, 0, 0}},
        {PrimitiveSpec::Helix, {1, 3, 2, 5, 1, 1}},
        {PrimitiveSpec::LongHelix, {1, 3, 2, 0, 0}},
        {PrimitiveSpec::SpiralHelix, {2, 3, 4, 3, 1, 0}},
        {PrimitiveSpec::Thread, {1, 0.5, 5, 3}},
        {PrimitiveSpec::Tube, {1, 0.001, 0, 3, 30}, path},
        {PrimitiveSpec::Revolution, {0, 2, 3, PrimitiveSpec::Shell}, path},
    };
    for (const auto& params : all) {
        const auto actual = client.primitive(params);
        const auto expected = Part::Occt::primitive(params);
        ASSERT_FALSE(actual.IsNull()) << params.kind;
        EXPECT_EQ(actual.ShapeType(), expected.ShapeType()) << params.kind;
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> a, b;
        TopExp::MapShapes(actual, a);
        TopExp::MapShapes(expected, b);
        EXPECT_EQ(a.Extent(), b.Extent()) << params.kind;
        GProp_GProps found, wanted;
        BRepGProp::LinearProperties(actual, found);
        BRepGProp::LinearProperties(expected, wanted);
        EXPECT_NEAR(found.Mass(), wanted.Mass(), 1e-7) << params.kind;
        EXPECT_LT(found.CentreOfMass().Distance(wanted.CentreOfMass()), 1e-7) << params.kind;
    }
    expectFailure(Failure::Invalid, [&] { client.primitive({PrimitiveSpec::Kind(99), {1}}); });
}

TEST_F(Worker, solidErrorsKeepTheOcctType)
{
    using Part::PrimitiveSpec;
    for (const auto& params : {PrimitiveSpec {PrimitiveSpec::Sphere, {-1, -1, 1, 3}},
                               PrimitiveSpec {PrimitiveSpec::Box, {1, 1, 1, 0, 0, 0, 0, 0, 0}},
                               PrimitiveSpec {PrimitiveSpec::Box, {std::nan(""), 1, 1}}}) {
        try {
            client.primitive(params);
            FAIL() << "Unexpected success";
        }
        catch (const ModelError& error) {
            EXPECT_EQ(error.code, Failure::Model);
            EXPECT_EQ(error.type, typeid(Standard_ConstructionError).name());
        }
    }
    // The callers handle the base types of OCCT, so an unknown type keeps its nearest one.
    for (const auto& [error, type] : std::initializer_list<std::pair<Frame, const char*>> {
             {modelFailure(1, Standard_DimensionMismatch("a")), typeid(Standard_DimensionMismatch).name()},
             {modelFailure(1, BRepExtrema_UnCompatibleShape("a")), typeid(Standard_DomainError).name()},
             {modelFailure(1, Standard_Overflow("a")), typeid(Standard_NumericError).name()},
             {modelFailure(1, gp_VectorWithNullMagnitude("a")),
              typeid(gp_VectorWithNullMagnitude).name()},
             {modelFailure(1, StdFail_NotDone("a")), typeid(StdFail_NotDone).name()},
             {modelFailure(1, Standard_ProgramError("a")), typeid(Standard_ProgramError).name()},
             {modelFailure(1, StdFail_InfiniteSolutions("a")), ""}}) {
        EXPECT_EQ(error.metadata.at("exception"), type);
    }
    EXPECT_THROW(rethrow({typeid(Standard_DomainError).name(), "a"}), Standard_DomainError);
    EXPECT_THROW(rethrow({"unknown", "a"}), Standard_Failure);
    // Too few values are a fault of the request, not of the model.
    expectFailure(Failure::Invalid, [&] { client.primitive({PrimitiveSpec::Box, {1, 1}}); });
    gp_Trsf endless;
    endless.SetScaleFactor(HUGE_VAL);
    EXPECT_THROW(client.transform(box, {endless}, true), ModelError);
}

TEST_F(Worker, transformsMatchLocal)
{
    gp_Trsf mirror, scale, move;
    mirror.SetMirror(gp_Ax2(gp_Pnt(1, 2, 3), gp_Dir(1, 1, 2)));
    scale.SetScale(gp_Pnt(1, 2, 3), 1.7);
    move.SetRotation(gp_Ax1(gp_Pnt(1, 2, 3), gp_Dir(1, 1, 2)), 0.7);
    gp_GTrsf stretch;
    stretch.SetValue(2, 2, 3);
    stretch.SetValue(1, 4, 5);
    const std::vector trsfs {mirror, scale, move, mirror * scale};
    auto actual = client.transform(box, trsfs, true);
    auto expected = Part::Occt::transformed(box, trsfs, true);
    ASSERT_EQ(actual.size(), trsfs.size());
    // A reply must contain one shape for each transform.
    auto input = transformRequest(1, box, trsfs, true);
    const auto reply = client.exchange(input);
    EXPECT_EQ(decode(reply, input).extra.front().size(), trsfs.size());
    input.metadata["transforms"].erase(0);
    expectFailure(Failure::Invalid, [&] { decode(reply, input); });
    actual.push_back(client.transform(box, stretch, true, true));
    expected.push_back(Part::Occt::transformed(box, stretch, true, true));
    for (std::size_t i = 0; i < actual.size(); ++i) {
        NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> a, b;
        TopExp::MapShapes(actual[i], TopAbs_VERTEX, a);
        TopExp::MapShapes(expected[i], TopAbs_VERTEX, b);
        ASSERT_EQ(a.Extent(), b.Extent());
        for (int j = 1; j <= a.Extent(); ++j) {
            EXPECT_LT(BRep_Tool::Pnt(TopoDS::Vertex(a(j)))
                          .Distance(BRep_Tool::Pnt(TopoDS::Vertex(b(j)))),
                      1e-13);
        }
        EXPECT_NEAR(volume(actual[i]), volume(expected[i]), 1e-9);
    }
}

TEST_F(Worker, sweepsContainTheirSource)
{
    const auto face = firstFace(box, edges(box, {1}).front());
    const auto prism = client.sweep(face, {.kind = Part::SweepSpec::Prism, .vector = {-5, 0, 0}});
    EXPECT_NEAR(volume(prism.shape), 500, 1e-7);
    const auto turn = client.sweep(
        face, {.kind = Part::SweepSpec::Revolution, .axis = gp_Ax1(gp_Pnt(9, -20, 0), gp::DZ()), .angle = 1});
    gp_Trsf mirror;
    mirror.SetMirror(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)));
    const auto copy = client.sweep(box, {.kind = Part::SweepSpec::Transform, .transform = mirror});
    for (const auto* reply : {&prism, &turn}) {
        ASSERT_EQ(reply->history.size(), 9);
        for (const auto& row : reply->history) {
            EXPECT_TRUE(row.unchanged);
            EXPECT_EQ(row.generated.size(), 1);
        }
    }
    EXPECT_NEAR(volume(copy.shape), 1000, 1e-7);
    // A local sweep adds curves to the edges of its source. The next request does not send them.
    const Part::SweepSpec up {.kind = Part::SweepSpec::Prism, .vector = {0, 0, 1}};
    const auto size = sweepRequest(1, face, up).geometry.size();
    Part::Occt::sweep(face, up);
    EXPECT_EQ(sweepRequest(1, face, up).geometry.size(), size);
    for (const auto& row : copy.history) {
        EXPECT_EQ(row.modified.size(), 1);
        EXPECT_FALSE(row.unchanged);
    }
}

TEST_F(Worker, thicknessAndGeneralFuse)
{
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
    TopExp::MapShapes(box, TopAbs_FACE, faces);
    const Offset params {-1, 1e-7, false, false, 0, 0};
    const auto hollow = client.thickness(box, {faces(6)}, params).shape;
    EXPECT_LT(std::abs(volume(hollow)), std::abs(volume(box)));
    expectFailure(Failure::Invalid, [&] { client.thickness(box, {}, params); });

    const TopoDS_Shape ball = BRepPrimAPI_MakeSphere(3).Shape();
    const auto fused = client.generalFuse({box, ball}, 0);
    EXPECT_EQ(fused.extra.size(), 2);
    const auto input = generalFuseRequest(36, {box, ball}, 0);
    auto bad = client.exchange(input);
    ASSERT_EQ(bad.metadata.at("status"), "OK");
    auto missing = bad;
    ASSERT_EQ(missing.metadata.erase("extra"), 1u);
    expectFailure(Failure::Invalid, [&] { decode(missing, input); });
    bad.metadata["extra"].erase(0);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
}

// The local cut does not trace a compound tool through its fusion. Saved links depend on that.
TEST_F(Worker, compoundToolReportsOnlyTheCut)
{
    BRep_Builder builder;
    TopoDS_Compound tools;
    builder.MakeCompound(tools);
    for (int z : {-1, 4}) {
        builder.Add(tools, BRepPrimAPI_MakeBox(gp_Pnt(2, 2, z), 4, 4, 7).Shape());
    }
    const auto reply = client.booleanOperation({box, tools}, BooleanOp::Cut, 0);
    TopoDS_Iterator operand(reply.source);
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> faces;
    TopExp::MapShapes(operand.Value(), TopAbs_FACE, faces);
    int modified = 0;
    for (const auto& row : reply.history) {
        modified += int(faces.Contains(row.source) && !row.modified.empty());
    }
    EXPECT_EQ(modified, 2);
    GProp_GProps properties;
    BRepGProp::VolumeProperties(reply.shape, properties);
    EXPECT_NEAR(properties.Mass(), 840, 1e-6);
}

TEST_F(Worker, compoundCutUsesEveryChild)
{
    BRep_Builder builder;
    TopoDS_Compound group;
    builder.MakeCompound(group);
    builder.Add(group, box);
    builder.Add(group, BRepPrimAPI_MakeBox(gp_Pnt(20, 0, 0), 10, 10, 10).Shape());
    const auto tool = BRepPrimAPI_MakeBox(gp_Pnt(5, 0, 0), 20, 10, 10).Shape();
    for (const auto& operands : {Shapes {group, tool}, Shapes {tool, group}}) {
        const auto reply = client.booleanOperation(operands, BooleanOp::Cut, 0);
        // Group minus tool leaves two outer blocks. The reverse leaves
        // one central block of the same total volume.
        int solids = 0;
        for (TopExp_Explorer it(reply.shape, TopAbs_SOLID); it.More(); it.Next()) {
            ++solids;
            GProp_GProps solid;
            BRepGProp::VolumeProperties(it.Current(), solid);
            EXPECT_NEAR(std::abs(solid.CentreOfMass().X() - 15.0),
                        operands.front().IsSame(group) ? 12.5 : 0.0, 1e-6);
        }
        EXPECT_EQ(solids, operands.front().IsSame(group) ? 2 : 1);
        if (operands.front().IsSame(group)) {
            checkChildFaces(reply);
        }
        GProp_GProps properties;
        BRepGProp::VolumeProperties(reply.shape, properties);
        EXPECT_NEAR(properties.Mass(), 1000, 1e-6);
        EXPECT_TRUE(BRepCheck_Analyzer(reply.shape).IsValid());
    }
}

TEST_F(Worker, offsetSolidAndOpenFace)
{
    const Offset params {1, 1e-7, false, false, 0, 2};
    const auto result = client.offset(box, params);
    ASSERT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
    EXPECT_EQ(result.history.size(), 26U);
    GProp_GProps properties;
    BRepGProp::VolumeProperties(result.shape, properties);
    EXPECT_NEAR(properties.Mass(), 1728, 1e-6);
    TopExp_Explorer face(box, TopAbs_FACE);
    ASSERT_TRUE(face.More());
    const auto sheet = client.offset(face.Current(), params);
    EXPECT_TRUE(BRepCheck_Analyzer(sheet.shape).IsValid());
    EXPECT_FALSE(TopExp_Explorer(sheet.shape, TopAbs_SOLID).More());
    EXPECT_TRUE(TopExp_Explorer(sheet.shape, TopAbs_FACE).More());
    EXPECT_EQ(sheet.history.size(), 9U);
    auto fill = params;
    fill.fill = true;
    const auto filled = client.offset(face.Current(), fill);
    int images = 0;
    for (const auto& row : filled.history) {
        if (row.source.ShapeType() == TopAbs_EDGE) {
            ASSERT_EQ(row.offsetEdges.size(), 1U);
            EXPECT_EQ(row.offsetEdges.front().ShapeType(), TopAbs_EDGE);
            ++images;
        }
    }
    EXPECT_EQ(images, 4);
    auto sheetInput = offsetRequest(42, face.Current(), fill);
    auto bad = client.exchange(sheetInput);
    const auto& outputs = bad.metadata.at("outputs");
    bool checked = false;
    for (auto& row : bad.metadata["history"]) {
        if (row.contains("offsetEdges")) {
            checked = true;
            ASSERT_EQ(outputs.back().at(3), int(TopAbs_FACE));
            row["offsetEdges"][0][0] = outputs.size();
            expectFailure(Failure::Invalid, [&] { decode(bad, sheetInput); });
            break;
        }
    }
    EXPECT_TRUE(checked);
    auto input = offsetRequest(41, box, params);
    input.metadata["join"] = 99;
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
}

TEST_F(Worker, persistentReusesThenRetires)
{
    Session session;
    auto worker = client;
    worker.session = &session;
    pid_t first = 0;
    for (unsigned i = 1; i <= maxRequests; ++i) {
        auto result = worker.fillet(box, edges(box, {1}), {{1, 1}});
        ASSERT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
        if (i == 1) {
            first = static_cast<pid_t>(session.pid());
            ASSERT_GT(first, 0);
        }
        EXPECT_EQ(session.pid(), i == maxRequests ? 0 : first);
    }
    EXPECT_TRUE(OcctWorker::Test::waitForExit(first));
    worker.fillet(box, edges(box, {1}), {{1, 1}});
    const auto next = static_cast<pid_t>(session.pid());
    ASSERT_GT(next, 0);
    EXPECT_NE(first, next);
    expectFailure(Failure::Model, [&] { worker.fillet(box, edges(box, {1}), {{100, 100}}); });
    EXPECT_EQ(session.pid(), 0);
    EXPECT_TRUE(OcctWorker::Test::waitForExit(next));
    EXPECT_TRUE(BRepCheck_Analyzer(worker.fillet(box, edges(box, {1}), {{1, 1}}).shape).IsValid());
}

TEST_F(Worker, persistentSessionRespectsWatchdogClass)
{
    Session session;
    auto worker = client;
    worker.session = &session;
    auto run = [&] {
        worker.fillet(box, edges(box, {1}), {{1, 1}});
        return session.pid();
    };
    const auto foreground = run();
    ASSERT_GT(foreground, 0);
    worker.timeoutMs = 600000;
    const auto background = run();
    ASSERT_GT(background, 0);
    EXPECT_NE(background, foreground);
    EXPECT_EQ(run(), background);
    worker.timeoutMs = 30000;
    EXPECT_NE(run(), background);
}

TEST_F(Worker, persistentFailureDiscardsWarmProcess)
{
    Session session;
    auto worker = fixture;
    worker.session = &session;
    worker.timeoutMs = 1000;
    auto input = sample();
    const std::pair<const char*, Failure> cases[] = {
        {"crash", Failure::Crash},
        {"late-crash", Failure::Crash},
        {"hang", Failure::Timeout},
        {"wrong-id", Failure::Invalid},
        {"trailing", Failure::Invalid},
    };
    for (const auto& [mode, expected] : cases) {
        SCOPED_TRACE(mode);
        input.metadata["test"] = "warm";
        ++input.id;
        worker.exchange(input);
        const auto pid = static_cast<pid_t>(session.pid());
        ASSERT_GT(pid, 0);
        input.metadata["test"] = mode;
        ++input.id;
        expectFailure(expected, [&] { worker.exchange(input); });
        EXPECT_EQ(session.pid(), 0);
        EXPECT_TRUE(OcctWorker::Test::waitForExit(pid));
    }
}

TEST_F(Worker, persistentCrashThenFreshProcess)
{
    Session session;
    auto worker = fixture;
    worker.session = &session;
    auto input = sample();
    input.metadata["test"] = "warm";
    worker.exchange(input);
    const auto pid = static_cast<pid_t>(session.pid());
    ASSERT_GT(pid, 0);
    input.metadata["test"] = "late-crash";
    ++input.id;
    expectFailure(Failure::Crash, [&] { worker.exchange(input); });
    EXPECT_TRUE(OcctWorker::Test::waitForExit(pid));
    worker.executable = client.executable;
    auto result = worker.fillet(box, edges(box, {1}), {{1, 1}});
    ASSERT_TRUE(BRepCheck_Analyzer(result.shape).IsValid());
    ASSERT_GT(session.pid(), 0);
    EXPECT_NE(session.pid(), pid);
}

TEST_F(Worker, persistentCommitMarker)
{
    const auto input = sample();
    const auto bytes = encode(execute(input), Kind::Reply);
    ReplyReader reader(input.id, true);
    reader.append(bytes);
    EXPECT_FALSE(reader.reusable());
    expectFailure(Failure::Invalid, [&] { reader.finish(); });
    reader.append("R");
    ASSERT_TRUE(reader.reusable());
    EXPECT_FALSE(decode(reader.finish(), input).shape.IsNull());

    ReplyReader retiring(input.id, true);
    retiring.append(bytes + "D");
    EXPECT_FALSE(retiring.reusable());
    expectFailure(Failure::Invalid, [&] { retiring.append("R"); });
    ReplyReader single(input.id);
    expectFailure(Failure::Invalid, [&] { single.append(bytes + "R"); });
}

TEST_F(Worker, persistentCancelDuringSecondRequest)
{
    Session session;
    std::atomic_bool cancel {false};
    Client worker {fixture.executable, 5000, &cancel};
    worker.session = &session;
    auto input = sample();
    input.metadata["test"] = "warm";
    worker.exchange(input);
    const auto pid = static_cast<pid_t>(session.pid());
    ASSERT_GT(pid, 0);
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto ready = dir.filePath(QStringLiteral("ready")).toStdString();
    ++input.id;
    input.metadata["test"] = "hang";
    input.metadata["ready"] = ready;
    pid_t active = 0;
    std::jthread trigger([&] {
        for (int i = 0; i < 500; ++i) {
            if (std::ifstream(ready) >> active && active > 0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        cancel.store(true);
    });
    expectFailure(Failure::Cancelled, [&] { worker.exchange(input); });
    trigger.join();
    EXPECT_EQ(active, pid);
    EXPECT_EQ(session.pid(), 0);
    EXPECT_TRUE(OcctWorker::Test::waitForExit(pid));
    cancel.store(false);
    worker.executable = client.executable;
    EXPECT_TRUE(BRepCheck_Analyzer(worker.fillet(box, edges(box, {1}), {{1, 1}}).shape).IsValid());
}

TEST_F(Worker, crashThenFreshProcess)
{
    simulate("crash", Failure::Crash);
    simulate("late-crash", Failure::Crash);
}

TEST_F(Worker, timeoutDuringComputation)
{
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto ready = dir.filePath(QStringLiteral("ready")).toStdString();
    auto input = sample();
    input.metadata["test"] = "hang";
    input.metadata["ready"] = ready;
    Client running {fixture.executable, 750};
    using Clock = std::chrono::steady_clock;
    const auto started = Clock::now();
    expectFailure(Failure::Timeout, [&] { running.exchange(input); });
    const auto elapsed = Clock::now() - started;
    EXPECT_GE(elapsed, std::chrono::milliseconds(700));
    EXPECT_LT(elapsed, std::chrono::milliseconds(2000));
    pid_t pid = 0;
    ASSERT_TRUE(std::ifstream(ready) >> pid);
    EXPECT_TRUE(OcctWorker::Test::waitForExit(pid));
    EXPECT_FALSE(client.fillet(box, edges(box, {1}), {{1, 1}}).shape.IsNull());
}

TEST_F(Worker, largeRequestHasItsOwnDeadline)
{
    auto input = sample();
    input.metadata["test"] = "hang";
    Client running {fixture.executable, 500};
    running.largeTimeoutMs = 2000;
    using Clock = std::chrono::steady_clock;
    auto started = Clock::now();
    expectFailure(Failure::Timeout, [&] { running.exchange(input); });
    EXPECT_LT(Clock::now() - started, std::chrono::milliseconds(1500));

    input.geometry.resize(17 * 1024 * 1024);
    started = Clock::now();
    expectFailure(Failure::Timeout, [&] { running.exchange(input); });
    EXPECT_GE(Clock::now() - started, std::chrono::milliseconds(1900));

    running.largeCancelRequested = [] { return true; };
    expectFailure(Failure::Cancelled, [&] { running.exchange(input); });
}

TEST_F(Worker, cancelAndMissingExecutable)
{
    std::atomic_bool cancelled {true};
    Client stopped {client.executable, 1000, &cancelled};
    expectFailure(Failure::Cancelled, [&] { stopped.exchange(sample()); });
    EXPECT_FALSE(client.fillet(box, edges(box, {1}), {{1, 1}}).shape.IsNull());
    Client missing {client.executable + QStringLiteral(".missing")};
    expectFailure(Failure::Launch, [&] { missing.exchange(sample()); });
    EXPECT_FALSE(client.fillet(box, edges(box, {1}), {{1, 1}}).shape.IsNull());
}

TEST_F(Worker, cancelDuringComputation)
{
    auto input = sample();
    QTemporaryDir dir;
    ASSERT_TRUE(dir.isValid());
    const auto ready = dir.filePath(QStringLiteral("ready")).toStdString();
    input.metadata["test"] = "hang";
    input.metadata["ready"] = ready;
    std::atomic_bool cancelled {false};
    Client running {fixture.executable, 5000, &cancelled};
    using Clock = std::chrono::steady_clock;
    Clock::time_point started;
    pid_t pid = 0;
    std::jthread cancel([&] {
        const auto limit = Clock::now() + std::chrono::seconds(3);
        while (Clock::now() < limit) {
            if (std::ifstream(ready) >> pid && pid > 0) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        started = Clock::now();
        cancelled.store(true);
    });
    expectFailure(Failure::Cancelled, [&] { running.exchange(input); });
    const auto returned = Clock::now();
    cancel.join();
    ASSERT_GT(pid, 0);
    EXPECT_LT(returned - started, std::chrono::milliseconds(1500));
    EXPECT_TRUE(OcctWorker::Test::waitForExit(pid));
    EXPECT_FALSE(client.fillet(box, edges(box, {1}), {{1, 1}}).shape.IsNull());
}

TEST_F(Worker, rejectsInvalidShapeAndHistoryReferences)
{
    auto input = sample();
    const auto reply = client.exchange(input);
    ASSERT_EQ(reply.metadata.at("status"), "OK");
    auto bad = reply;
    bad.metadata["outputs"][0][0] = 0;
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad = reply;
    bad.metadata["history"][0]["modified"] = Json::array({{9999999, 0}});
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad = reply;
    bad.metadata["history"].erase(0);
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad = reply;
    bad.metadata["status"] = "UNKNOWN";
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    bad = reply;
    bad.geometry.clear();
    expectFailure(Failure::Invalid, [&] { decode(bad, input); });
    input.metadata["base"][1] = -1;
    EXPECT_EQ(client.exchange(input).metadata.at("status"), "INVALID_REQUEST");
}

TEST_F(Worker, corruptReplies)
{
    for (auto mode : {"wrong-id", "bad-history", "truncated", "trailing"}) {
        SCOPED_TRACE(mode);
        simulate(mode, Failure::Invalid);
    }
    simulate("limit", Failure::Limit);
}

TEST_F(Worker, rejectsHeaderBeforeWaitingForBody)
{
    simulate("wrong-id-hold", Failure::Invalid, 2000);
    simulate("late-overflow", Failure::Invalid, 2000);
}

TEST_F(Worker, incompatibleMetadataBeforeBody)
{
    const auto input = sample();
    const auto reply = execute(input);
    auto bytes = encode(reply, Kind::Reply);
    ASSERT_FALSE(reply.geometry.empty());
    bytes.resize(bytes.size() - reply.geometry.size());
    const auto pos = bytes.find("fcow-");
    ASSERT_NE(pos, std::string::npos);
    bytes[pos] = 'X';
    ReplyReader reader(input.id);
    expectFailure(Failure::Incompatible, [&] { reader.append(bytes); });
}

TEST_F(Worker, fragmentedReply)
{
    auto input = sample();
    auto reply = execute(input);
    const auto bytes = encode(reply, Kind::Reply);
    ReplyReader reader(input.id);
    for (const auto& byte : bytes) {
        reader.append({&byte, 1});
    }
    auto result = reader.finish();
    EXPECT_EQ(result.geometry, reply.geometry);
    EXPECT_FALSE(decode(result, input).shape.IsNull());
}

TEST_F(Worker, simultaneousInputAndDiagnostics)
{
    auto input = sample();
    input.metadata["test"] = "duplex";
    input.metadata["padding"] = std::string(1024 * 1024, 'p');
    Client limited {fixture.executable, 5000};
    EXPECT_FALSE(decode(limited.exchange(input), input).shape.IsNull());
}

TEST_F(Worker, minimalEnvironment)
{
    const auto previous = qgetenv("FCOW_TEST_MARKER");
    struct Restore
    {
        QByteArray value;
        ~Restore()
        {
            if (value.isNull()) {
                qunsetenv("FCOW_TEST_MARKER");
            }
            else {
                qputenv("FCOW_TEST_MARKER", value);
            }
        }
    } restore {previous};
    ASSERT_TRUE(qputenv("FCOW_TEST_MARKER", "parent-only"));
    auto input = sample();
    input.metadata["test"] = "env";
    EXPECT_FALSE(decode(fixture.exchange(input), input).shape.IsNull());
}

TEST_F(Worker, drainsDiagnostics)
{
    auto input = sample();
    input.metadata["test"] = "stderr";
    EXPECT_FALSE(decode(fixture.exchange(input), input).shape.IsNull());
}

TEST_F(Worker, protocolHeaderAndErrorCodes)
{
    const auto input = sample();
    const auto bytes = encode(input, Kind::Request);
    EXPECT_EQ(bytes.substr(0, 16), std::string("FCOW\1\0\1\0\10\7\6\5\4\3\2\1", 16));
    EXPECT_EQ(bytes.size(), frameSize(bytes, Kind::Request));
    for (auto code : {Failure::Invalid, Failure::Model, Failure::History, Failure::Incompatible, Failure::Limit}) {
        auto raw = encode(failure(input.id, code), Kind::Reply);
        std::istringstream stream(raw);
        std::uint64_t id;
        const auto reply = read(stream, Kind::Reply, id);
        EXPECT_EQ(id, input.id);
        expectFailure(code, [&] { decode(reply, input); });
    }
}

TEST_F(Worker, geometryLimit)
{
    const SmallLimit limit(maxGeometry);
    maxGeometry = 100;
    expectFailure(Failure::Limit, [&] { client.fillet(box, edges(box, {1}), {{1, 1}}); });
}

TEST_F(Worker, recordedCalls)
{
    using Part::Occt::Calls;
    const Calls prism {{"extrudeTool", {box, Part::Occt::Triple {1, 0, 0}, true}}};
    // A wrong shape type is a model error, not a protocol error.
    const auto refused = client.calls("tool", prism);
    ASSERT_TRUE(refused.error);
    EXPECT_THROW(std::rethrow_exception(refused.error), Standard_TypeMismatch);
    const Calls read {{"read", {std::string("/none/\xff.brep"), 0, true}}};
    EXPECT_EQ(client.calls("read", read).counts, std::vector<int> {0});
    const Calls cylinder {{"cylinderTool", {Part::Occt::Triple {}, Part::Occt::Triple {0, 0, 1},
                                            Part::Occt::Triple {1, 0, 0}, 2.0, 5.0}}};
    const auto reply = client.calls("tool", cylinder);
    ASSERT_EQ(reply.shapes.size(), 1);
    EXPECT_FALSE(reply.error || reply.shapes[0].IsNull());

    // Wrong names, counts and types must not stop the process.
    expectFailure(Failure::Invalid, [&] { client.calls("none", cylinder); });
    expectFailure(Failure::Invalid, [&] { client.calls("tool", {{"cylinderTool", {}}}); });
    expectFailure(Failure::Invalid, [&] { client.calls("tool", {{"cylinderTool", {box, 1, 2, 3, 4}}}); });
    {
        const SmallLimit limit(maxMetadata);
        expectFailure(Failure::Limit, [&] {
            client.calls("unify", Calls(maxMetadata / 8, {"internalEdges", {true}}));
        });
    }
    auto stopped = client;
    stopped.cancelRequested = [] { return true; };
    expectFailure(Failure::Cancelled, [&] { stopped.calls("tool", cylinder); });
}

TEST_F(Worker, substitutedSource)
{
    const auto input = sample();
    const auto larger = BRepPrimAPI_MakeBox(12, 10, 10).Shape();
    const auto other = request(input.id, larger, edges(larger, {1}), {{1, 1}});
    ASSERT_EQ(input.metadata, other.metadata);
    auto reply = client.exchange(other);
    const auto correct = client.exchange(input);
    ASSERT_NE(reply.metadata.at("sourceCrc"), correct.metadata.at("sourceCrc"));
    expectFailure(Failure::Invalid, [&] { decode(reply, input); });
    // Check the decoded geometry independently of the correlation field.
    reply.metadata["sourceCrc"] = correct.metadata.at("sourceCrc");
    expectFailure(Failure::Invalid, [&] { decode(reply, input); });
}

TEST_F(Worker, productionCancellationHook)
{
    auto stopped = client;
    stopped.cancelRequested = [] { return true; };
    // Invalid operands would fail validation if preparation ran first.
    expectFailure(Failure::Cancelled, [&] { stopped.fillet({}, {}, {}); });
    expectFailure(Failure::Cancelled, [&] { stopped.chamfer({}, {}, {}, {}); });
    expectFailure(Failure::Cancelled, [&] { stopped.offset({}, {}); });
    expectFailure(Failure::Cancelled, [&] { stopped.booleanOperation({}, BooleanOp::Cut, 0); });
    expectFailure(Failure::Cancelled, [&] { stopped.surface({}); });
    expectFailure(Failure::Cancelled, [&] { stopped.exchange(sample()); });
    EXPECT_FALSE(client.fillet(box, edges(box, {1}), {{1, 1}}).shape.IsNull());
}

TEST_F(Worker, boundedSerialization)
{
    LimitedBuffer buffer(3);
    std::ostream out(&buffer);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << "abc";
    expectFailure(Failure::Limit, [&] { out << "d"; });
    EXPECT_EQ(buffer.bytes, "abc");
    auto input = sample();
    const SmallLimit limit(maxMetadata);
    input.metadata["extra"] = std::string(maxMetadata, 'x');
    expectFailure(Failure::Limit, [&] { encode(input, Kind::Request); });
}

TEST_F(Worker, invalidFrames)
{
    const auto packet = encode(sample(), Kind::Request);
    auto reject = [](const std::string& bytes, Failure reason) {
        std::istringstream stream(bytes);
        std::uint64_t id;
        expectFailure(reason, [&] { read(stream, Kind::Request, id); });
    };
    auto bytes = packet;
    bytes[4] = 2;
    reject(bytes, Failure::Incompatible);
    bytes = packet;
    bytes[19] = 0x7f;
    reject(bytes, Failure::Limit);
    bytes = packet;
    const auto build = bytes.find("fcow-");
    ASSERT_NE(build, std::string::npos);
    bytes[build] = 'X';
    reject(bytes, Failure::Incompatible);
    bytes = packet;
    bytes.replace(bytes.find("\"edges\""), 7, "\"build\"");
    reject(bytes, Failure::Invalid);
    reject(packet + "!", Failure::Invalid);
    reject(packet.substr(0, packet.size() - 1), Failure::Invalid);
}
}  // namespace
