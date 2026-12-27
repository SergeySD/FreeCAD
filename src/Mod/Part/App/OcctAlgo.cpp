// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctAlgo.h"

#include <sstream>
#include <BOPAlgo_Builder.hxx>
#include <BRepFeat_MakeRevol.hxx>
#include <BRepLib.hxx>
#include <BRepMesh_IncrementalMesh.hxx>
#include <HLRBRep_Algo.hxx>
#include <HLRBRep_HLRToShape.hxx>
#include <HLRBRep_PolyAlgo.hxx>
#include <HLRBRep_PolyHLRToShape.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Face.hxx>
#include <gp_Ax1.hxx>

namespace Part::Occt
{
HiddenLines hiddenLines(
    const TopoDS_Shape& shape,
    const HLRAlgo_Projector& projector,
    const HiddenLineOptions& options
)
{
    HiddenLines lines;
    if (options.polygon) {
        // The algorithm needs a mesh of the whole shape, not only of its faces.
        BRepMesh_IncrementalMesh(shape, 0.10);
        Handle(HLRBRep_PolyAlgo) algo = new HLRBRep_PolyAlgo();
        algo->Load(shape);
        algo->Projector(projector);
        algo->Update();
        HLRBRep_PolyHLRToShape result;
        result.Update(algo);
        lines.visible = {
            result.VCompound(), result.Rg1LineVCompound(), result.RgNLineVCompound(),
            result.OutLineVCompound(), {}
        };
        lines.hidden = {
            result.HCompound(), result.Rg1LineHCompound(), result.RgNLineHCompound(),
            result.OutLineHCompound(), {}
        };
    }
    else {
        Handle(HLRBRep_Algo) algo = new HLRBRep_Algo();
        algo->Add(shape, options.isoCount);
        algo->Projector(projector);
        algo->Update();
        algo->Hide();
        HLRBRep_HLRToShape result(algo);
        lines.visible = {
            result.VCompound(), result.Rg1LineVCompound(), result.RgNLineVCompound(),
            result.OutLineVCompound(), result.IsoLineVCompound()
        };
        lines.hidden = {
            result.HCompound(), result.Rg1LineHCompound(), result.RgNLineHCompound(),
            result.OutLineHCompound(), result.IsoLineHCompound()
        };
    }
    if (options.curves) {
        for (auto* group : {&lines.visible, &lines.hidden}) {
            for (const auto& edges : *group) {
                if (!edges.IsNull()) {
                    BRepLib::BuildCurves3d(edges);
                }
            }
        }
    }
    return lines;
}

TopoDS_Shape splitFlat(
    const std::vector<TopoDS_Shape>& shapes,
    double fuzzy,
    bool keepInputs,
    std::string& warnings
)
{
    BOPAlgo_Builder builder;
    builder.SetFuzzyValue(fuzzy);
    builder.SetNonDestructive(keepInputs);
    builder.SetGlue(BOPAlgo_GlueOff);
    builder.SetCheckInverted(Standard_False);  // No solids
    builder.SetUseOBB(Standard_True);
    builder.SetRunParallel(Standard_True);
    for (const auto& shape : shapes) {
        builder.AddArgument(shape);
    }
    builder.Perform();
    std::ostringstream report;
    if (builder.HasErrors()) {
        builder.DumpErrors(report);
        throw Standard_Failure(report.str().c_str());
    }
    if (builder.HasWarnings()) {
        builder.DumpWarnings(report);
        warnings = report.str();
    }
    return builder.Shape();
}

TopoDS_Shape revolutionUntil(const RevolutionUntil& params)
{
    const auto& p = params.location;
    const auto& d = params.direction;
    const gp_Ax1 axis(gp_Pnt(p[0], p[1], p[2]), gp_Dir(d[0], d[1], d[2]));
    auto result = params.base;
    auto mode = params.mode;
    for (const auto& face : params.faces) {
        BRepFeat_MakeRevol maker;
        maker.Init(result, face, TopoDS::Face(params.support), axis, mode, params.modify);
        maker.Perform(params.upTo);
        if (!maker.IsDone()) {
            throw Standard_Failure("Revolution: Up to face: Could not revolve the sketch!");
        }
        result = maker.Shape();
        if (mode == 2) {
            mode = 1;  // Fuse the next faces with the first result.
        }
    }
    return result;
}
}  // namespace Part::Occt
