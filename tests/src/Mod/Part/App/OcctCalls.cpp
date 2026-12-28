// SPDX-License-Identifier: LGPL-2.1-or-later
#include <gtest/gtest.h>

#include <BRepAdaptor_Surface.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <TopoDS.hxx>
#include <gp_Pln.hxx>
#include <Mod/Part/App/OcctCalls.h>
#include <src/App/InitApplication.h>

// These run in the worker or in this process, as FREECAD_OCCT_WORKER says.
class OcctCallsTest: public ::testing::Test
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }

    static TopoDS_Shape square(double x, double y, double size, bool reversed = false)
    {
        const gp_Pnt a(x, y, 0), b(x + size, y, 0), c(x + size, y + size, 0), d(x, y + size, 0);
        return reversed ? BRepBuilderAPI_MakePolygon(a, d, c, b, true).Shape()
                        : BRepBuilderAPI_MakePolygon(a, b, c, d, true).Shape();
    }

    static GProp_GProps area(const TopoDS_Shape& face)
    {
        GProp_GProps props;
        BRepGProp::SurfaceProperties(face, props);
        return props;
    }
};

TEST_F(OcctCallsTest, planarFaceWithHole)
{
    const auto face = Part::planarFace({square(10, 20, 10), square(12, 22, 2, true)}, true);
    ASSERT_FALSE(face.IsNull());
    EXPECT_NEAR(area(face).Mass(), 96, 1e-9);
    const auto plane = BRepAdaptor_Surface(TopoDS::Face(face)).Plane();
    EXPECT_NEAR(plane.Location().Distance(gp_Pnt(0, 0, 0)), 0, 1e-12);
    EXPECT_NEAR(plane.Axis().Direction().Z(), 1, 1e-12);

    auto bent = BRepBuilderAPI_MakePolygon(gp_Pnt(0, 0, 0), gp_Pnt(5, 0, 0), gp_Pnt(5, 5, 4), gp_Pnt(0, 5, 0), true);
    EXPECT_TRUE(Part::planarFace({bent.Shape()}).IsNull());
}

TEST_F(OcctCallsTest, projectFacesKeepsHolesAndInvertsY)
{
    const auto face = Part::planarFace({square(10, 20, 10), square(12, 22, 2, true)});
    // A view along Y sees only the edge of the first face.
    const TopoDS_Shape edgeOn
        = BRepBuilderAPI_MakeFace(gp_Pln(gp_Pnt(0, 0, 0), gp_Dir(1, 0, 0)), 0, 5, 0, 5).Shape();
    const HLRAlgo_Projector top(gp_Ax2(gp_Pnt(0, 0, 0), gp_Dir(0, 0, 1), gp_Dir(1, 0, 0)));
    const auto faces = Part::projectFaces({face, edgeOn, face}, top, 0.0002);
    ASSERT_EQ(faces.size(), 3);
    EXPECT_TRUE(faces[1].IsNull());
    for (const auto& result : {faces[0], faces[2]}) {
        ASSERT_FALSE(result.IsNull());
        const auto props = area(result);
        EXPECT_NEAR(props.Mass(), 96, 1e-6);
        // The hole at (13, 23) moves the centre away from (15, 25).
        EXPECT_NEAR(props.CentreOfMass().X(), (15 * 100 - 13 * 4) / 96.0, 1e-6);
        EXPECT_NEAR(props.CentreOfMass().Y(), -(25 * 100 - 23 * 4) / 96.0, 1e-6);
    }
}
