// SPDX-License-Identifier: LGPL-2.1-or-later
#include <gtest/gtest.h>

#include <BRepBuilderAPI_MakeEdge.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <Precision.hxx>
#include <TopExp.hxx>
#include <TopoDS.hxx>
#include <BRep_Tool.hxx>
#include <Base/Console.h>
#include <Base/Sequencer.h>
#include <Mod/Part/App/OcctSolids.h>
#include <Mod/Part/App/TopoShape.h>
#include <src/App/InitApplication.h>
#include <utility>
#ifdef FCOW_TEST_PROGRAM
# include <Mod/Part/Worker/PartBridge.h>
#endif

namespace
{
class CountReplies: public Base::ILogger
{
public:
    CountReplies()
    {
        Base::Console().attachObserver(this);
    }
    ~CountReplies() override
    {
        Base::Console().detachObserver(this);
    }
    void sendLog(
        const std::string&,
        const std::string& message,
        Base::LogStyle,
        Base::IntendedRecipient,
        Base::ContentType
    ) override
    {
        replies += message.contains(" reply received");
    }
    int replies = 0;
};

bool isolates()
{
#ifdef FCOW_TEST_PROGRAM
    return OcctWorker::enabled(OcctWorker::Operation::Transform)
        && OcctWorker::enabled(OcctWorker::Operation::Primitive);
#else
    return false;
#endif
}

// The real limit of a request is too large for a test.
class SmallLimit
{
#ifdef FCOW_TEST_PROGRAM
public:
    ~SmallLimit()
    {
        OcctWorker::maxMetadata = before;
    }

private:
    std::size_t before = std::exchange(OcctWorker::maxMetadata, 8 * 1024 * 1024);
#endif
};

gp_Trsf mirror(double x)
{
    gp_Trsf trsf;
    trsf.SetMirror(gp_Ax2(gp_Pnt(x, 0.1, 0.2), gp_Dir(1, 2, 3)));
    return trsf;
}

class OcctSolids: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }
};
}  // namespace

TEST_F(OcctSolids, splitsRequestThatIsTooLarge)
{
    // The metadata of all transforms exceeds 8 MiB.
    std::vector<gp_Trsf> trsfs;
    for (int i = 0; i < 50000; ++i) {
        trsfs.push_back(mirror(i / 7.0));
    }
    const TopoDS_Edge edge = BRepBuilderAPI_MakeEdge(gp_Pnt(1, 2, 3), gp_Pnt(4, 5, 7));
    const TopoDS_Wire wire = BRepBuilderAPI_MakeWire(edge);
    [[maybe_unused]] const SmallLimit limit;
    CountReplies count;
    const auto shapes = Part::transformed(wire, trsfs, true);
    EXPECT_EQ(count.replies, isolates() ? 2 : 0);
    ASSERT_EQ(shapes.size(), trsfs.size());
    for (std::size_t i : {std::size_t(0), trsfs.size() / 2 - 1, trsfs.size() / 2, trsfs.size() - 1}) {
        TopoDS_Vertex first, last;
        TopExp::Vertices(TopoDS::Wire(shapes[i]), first, last);
        EXPECT_LT(BRep_Tool::Pnt(first).Distance(gp_Pnt(1, 2, 3).Transformed(trsfs[i])), 1e-7) << i;
    }
}

TEST_F(OcctSolids, buildsHereIfOneRequestIsTooLarge)
{
    // The values after the axis are not used.
    Part::PrimitiveSpec params {Part::PrimitiveSpec::Box, {1, 2, 3, 0, 0, 0, 0, 0, 1}};
    params.values.resize(1000000, 1.0 / 3);
    [[maybe_unused]] const SmallLimit limit;
    CountReplies count;
    EXPECT_FALSE(Part::makePrimitive(params).IsNull());
    EXPECT_EQ(count.replies, 0);
}

TEST_F(OcctSolids, simpleShapesNeedNoRequest)
{
    Part::TopoShape edge(BRepBuilderAPI_MakeEdge(gp_Pnt(1, 2, 3), gp_Pnt(4, 5, 7)).Shape());
    Part::TopoShape vertex(TopExp::FirstVertex(TopoDS::Edge(edge.getShape())));
    Part::TopoShape box(BRepPrimAPI_MakeBox(1, 2, 3).Shape());
    gp_Trsf move;
    move.SetRotation(gp_Ax1(gp_Pnt(1, 2, 3), gp_Dir(1, 1, 2)), 0.7);
    CountReplies count;
    EXPECT_FALSE(edge.makeElementTransform(mirror(1)).isNull());
    EXPECT_FALSE(vertex.makeElementTransform(mirror(1)).isNull());
    EXPECT_FALSE(vertex.makeElementPrism(gp_Vec(0, 0, 1)).isNull());
    EXPECT_FALSE(box.makeElementTransform(move).isNull());
    EXPECT_EQ(box.makeElementTransforms({move, move}, {"a", "b"}).size(), 2);
    EXPECT_EQ(count.replies, 0);
    EXPECT_EQ(box.makeElementTransforms({mirror(1), move, mirror(2)}, {"a", "b", "c"}).size(), 3);
    EXPECT_EQ(count.replies, isolates() ? 1 : 0);
}

TEST_F(OcctSolids, transformsOfNullShape)
{
    const Part::TopoShape empty;
    const auto shapes = empty.makeElementTransforms({gp_Trsf()}, {"a"});
    ASSERT_EQ(shapes.size(), 1);
    EXPECT_TRUE(shapes[0].isNull());
    EXPECT_THROW(empty.makeElementTransforms({mirror(1)}, {"a"}), Part::NullShapeException);
    EXPECT_THROW(empty.makeElementTransforms({gp_Trsf()}, {}), Base::ValueError);
}

TEST_F(OcctSolids, cancelBetweenInstances)
{
    const Part::TopoShape box(BRepPrimAPI_MakeBox(1, 2, 3).Shape());
    struct: Base::SequencerBase
    {
        using SequencerBase::tryToCancel;
    } sequencer;
    Base::SequencerLauncher launcher("Cancel", 1);
    sequencer.tryToCancel();
    if (isolates()) {
        EXPECT_THROW(Part::transformed(box.getShape(), {mirror(1), mirror(2)}, true), Base::AbortException);
        return;
    }
    EXPECT_EQ(Part::transformed(box.getShape(), {mirror(1), mirror(2)}, true).size(), 1);
    EXPECT_TRUE(box.makeElementTransforms({mirror(1), mirror(2)}, {"a", "b"}).empty());
}
