// SPDX-License-Identifier: LGPL-2.1-or-later

#include <gtest/gtest.h>

#include "Mod/Part/App/FuzzyHelper.h"
#include "Mod/Part/App/FeaturePartImportBrep.h"
#include <src/App/InitApplication.h>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <Message_ProgressIndicator.hxx>
#include <Mod/Part/App/OcctAlgo.h>
#include <Mod/Part/App/FCBRepAlgoAPI_Cut.h>
#include <Mod/Part/App/FCBRepAlgoAPI_Section.h>
#include <Standard_ConstructionError.hxx>
#include <TopExp_Explorer.hxx>
#include <BOPAlgo_ArgumentAnalyzer.hxx>
#include "PartTestHelpers.h"


class FuzzyBooleanTest: public ::testing::Test, public PartTestHelpers::PartTestHelperClass
{
protected:
    static void SetUpTestSuite()
    {
        tests::initApplication();
    }

    void SetUp() override
    {
        createTestDoc();
        std::string testPath = App::Application::getHomePath() + "/tests/brepfiles/";
        _fuse = _doc->addObject<Part::Fuse>();
        _cylinder1 = _doc->addObject<Part::ImportBrep>();
        _cylinder1->FileName.setValue(testPath + "cylinder1.brep");
        _helix1 = _doc->addObject<Part::ImportBrep>();
        _helix1->FileName.setValue(testPath + "helix1.brep");

        // Load
        _cylinder1->execute();
        _helix1->execute();

        // Arrange
        _fuse->Base.setValue(_cylinder1);
        _fuse->Tool.setValue(_helix1);
    }

    void TearDown() override
    {}

    Part::Fuse* _fuse = nullptr;             // NOLINT Can't be private in a test framework
    Part::ImportBrep* _cylinder1 = nullptr;  // NOLINT Can't be private in a test framework
    Part::ImportBrep* _helix1 = nullptr;     // NOLINT Can't be private in a test framework
};

TEST_F(FuzzyBooleanTest, cancelledRebuildInvalidatesPreviousResult)
{
    class Cancelled final: public Message_ProgressIndicator
    {
        bool UserBreak() override { return true; }
        void Show(const Message_ProgressScope&, bool) override {}
    };
    Handle(Message_ProgressIndicator) progress = new Cancelled;
    const auto base = BRepPrimAPI_MakeBox(10, 10, 10).Shape();
    const auto tool = BRepPrimAPI_MakeBox(gp_Pnt(5, 5, 5), 10, 10, 10).Shape();
    auto check = [&](auto& builder) {
        ASSERT_TRUE(builder.IsDone());
        ASSERT_FALSE(builder.Shape().IsNull());
        EXPECT_THROW(builder.Build(progress->Start()), Standard_ConstructionError);
        EXPECT_FALSE(builder.IsDone());
        EXPECT_TRUE(builder.Shape().IsNull());
        builder.Build();
        EXPECT_TRUE(builder.IsDone());
    };
    FCBRepAlgoAPI_Cut cut(base, tool);
    check(cut);
    FCBRepAlgoAPI_Section section(base, tool);
    check(section);
}

TEST_F(FuzzyBooleanTest, failedCutDoesNotExposePreviousSolid)
{
    const auto base = BRepPrimAPI_MakeBox(10, 10, 10).Shape();
    const auto tool = BRepPrimAPI_MakeBox(gp_Pnt(5, 5, 5), 10, 10, 10).Shape();
    FCBRepAlgoAPI_Cut cut(base, tool);
    ASSERT_TRUE(cut.IsDone());
    // A lower-dimensional tool cannot be subtracted from a solid.
    TopTools_ListOfShape tools;
    tools.Append(TopExp_Explorer(tool, TopAbs_EDGE).Current());
    cut.SetTools(tools);
    cut.Build();
    EXPECT_TRUE(cut.HasErrors());
    EXPECT_FALSE(cut.IsDone());
    EXPECT_TRUE(cut.Shape().IsNull());
}

TEST_F(FuzzyBooleanTest, projectionAboveWorkerLimitFallsBackLocally)
{
    const auto box = BRepPrimAPI_MakeBox(10, 10, 10).Shape();
    const HLRAlgo_Projector projector(gp_Ax2(gp::Origin(), gp_Dir(1, 2, 3)));
    const auto lines = Part::hiddenLines(box, projector, {.isoCount = 1001});
    EXPECT_FALSE(lines.visible[Part::HiddenLines::Sharp].IsNull());
}

TEST_F(FuzzyBooleanTest, testLoadedCorrectly)
{

    EXPECT_NEAR(PartTestHelpers::getVolume(_cylinder1->Shape.getValue()), 125.6, 1.0);
    EXPECT_NEAR(PartTestHelpers::getVolume(_helix1->Shape.getValue()), 33.32, 1.0);
}

TEST_F(FuzzyBooleanTest, testDefaultFuzzy)
{

    // Act
    _fuse->execute();

    // Verify
    EXPECT_NEAR(
        PartTestHelpers::getVolume(_fuse->Shape.getValue()),
        PartTestHelpers::getVolume(_helix1->Shape.getValue())
            + PartTestHelpers::getVolume(_cylinder1->Shape.getValue()),
        0.1
    );

    // Analyse
    Part::TopoShape ts = _fuse->Shape.getValue();
    ASSERT_FALSE(ts.isNull());
    TopoDS_Shape BOPCopy = BRepBuilderAPI_Copy(ts.getShape()).Shape();
    BOPAlgo_ArgumentAnalyzer BOPCheck;
    BOPCheck.SetShape1(BOPCopy);
    BOPCheck.SelfInterMode() = Standard_True;

    BOPCheck.Perform();
    // Assert
    EXPECT_FALSE(BOPCheck.HasFaulty());
}

TEST_F(FuzzyBooleanTest, testGoodFuzzy)
{

    // Act
    double oldFuzzy = Part::FuzzyHelper::getBooleanFuzzy();
    Part::FuzzyHelper::setBooleanFuzzy(10.0);
    _fuse->execute();
    EXPECT_FLOAT_EQ(Part::FuzzyHelper::getBooleanFuzzy(), 10.0);
    Part::FuzzyHelper::setBooleanFuzzy(oldFuzzy);

    // Verify
    EXPECT_NEAR(
        PartTestHelpers::getVolume(_fuse->Shape.getValue()),
        PartTestHelpers::getVolume(_helix1->Shape.getValue())
            + PartTestHelpers::getVolume(_cylinder1->Shape.getValue()),
        0.1
    );

    // Analyse
    Part::TopoShape ts = _fuse->Shape.getValue();
    ASSERT_FALSE(ts.isNull());
    TopoDS_Shape BOPCopy = BRepBuilderAPI_Copy(ts.getShape()).Shape();
    BOPAlgo_ArgumentAnalyzer BOPCheck;
    BOPCheck.SetShape1(BOPCopy);
    BOPCheck.SelfInterMode() = Standard_True;

    BOPCheck.Perform();
    // Assert
    int result = BOPCheck.HasFaulty();
    EXPECT_FALSE(result);
}

TEST_F(FuzzyBooleanTest, testFailsTooSmallFuzzy)
{

    // Act
    double oldFuzzy = Part::FuzzyHelper::getBooleanFuzzy();
    Part::FuzzyHelper::setBooleanFuzzy(0.01);
    _fuse->execute();
    EXPECT_DOUBLE_EQ(Part::FuzzyHelper::getBooleanFuzzy(), 0.01);
    Part::FuzzyHelper::setBooleanFuzzy(oldFuzzy);

    // Verify
    // EXPECT_NEAR(PartTestHelpers::getVolume(_fuse->Shape.getValue()),PartTestHelpers::getVolume(_helix1->Shape.getValue())+PartTestHelpers::getVolume(_cylinder1->Shape.getValue()),0.1);
    // // fails on OCCT 7.3 - ignore

    // Analyse
    Part::TopoShape ts = _fuse->Shape.getValue();
    ASSERT_FALSE(ts.isNull());
    TopoDS_Shape BOPCopy = BRepBuilderAPI_Copy(ts.getShape()).Shape();
    BOPAlgo_ArgumentAnalyzer BOPCheck;
    BOPCheck.SetShape1(BOPCopy);
    BOPCheck.SelfInterMode() = Standard_True;

    BOPCheck.Perform();
    // Assert
    int result = BOPCheck.HasFaulty();
    EXPECT_TRUE(result);
}

TEST_F(FuzzyBooleanTest, testCompletelyFailsTooBigFuzzy)
{

    // Act
    double oldFuzzy = Part::FuzzyHelper::getBooleanFuzzy();
    Part::FuzzyHelper::setBooleanFuzzy(1e10);
    int failed = 0;
    Part::TopoShape ts;
    try {
        _fuse->execute();
        ts = _fuse->Shape.getValue();
        if (ts.isNull()) {
            failed = 1;
        }
        else {
            TopoDS_Shape BOPCopy = BRepBuilderAPI_Copy(ts.getShape()).Shape();
            BOPAlgo_ArgumentAnalyzer BOPCheck;
            BOPCheck.SetShape1(BOPCopy);
            BOPCheck.SelfInterMode() = Standard_True;

            BOPCheck.Perform();
            // Assert
            if (BOPCheck.HasFaulty()) {
                failed = 1;
            }
        }
    }
    catch (...) {
        failed = 1;
    }
    Part::FuzzyHelper::setBooleanFuzzy(oldFuzzy);
    EXPECT_EQ(failed, 1);
}
