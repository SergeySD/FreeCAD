// SPDX-License-Identifier: LGPL-2.1-or-later
#include "OcctRepair.h"

#include <BRepAlgo.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_MakeSolid.hxx>
#include <BRepBuilderAPI_NurbsConvert.hxx>
#include <BRepBuilderAPI_Sewing.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepFill_Generator.hxx>
#include <BRepLib.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Builder.hxx>
#include <Precision.hxx>
#include <ShapeBuild_ReShape.hxx>
#include <ShapeFix.hxx>
#include <ShapeFix_Face.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_ShapeTolerance.hxx>
#include <ShapeFix_Shell.hxx>
#include <ShapeFix_Solid.hxx>
#include <ShapeFix_Wire.hxx>
#include <ShapeUpgrade_RemoveInternalWires.hxx>
#include <ShapeUpgrade_ShellSewing.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Shell.hxx>
#include <TopoDS_Solid.hxx>

namespace Part::Occt
{
namespace
{
TopoDS_Shape removeSplitter(const TopoDS_Shape& source)
{
    if (source.ShapeType() == TopAbs_SOLID) {
        BRepBuilderAPI_MakeSolid mkSolid;
        for (TopExp_Explorer it(source, TopAbs_SHELL); it.More(); it.Next()) {
            const TopoDS_Shell& currentShell = TopoDS::Shell(it.Current());
            ModelRefine::FaceUniter uniter(currentShell);
            if (!uniter.process()) {
                throw Standard_Failure("Removing splitter failed");
            }
            mkSolid.Add(uniter.isModified() ? uniter.getShell() : currentShell);
        }
        return mkSolid.Solid();
    }
    if (source.ShapeType() == TopAbs_SHELL) {
        ModelRefine::FaceUniter uniter(TopoDS::Shell(source));
        if (!uniter.process()) {
            throw Standard_Failure("Removing splitter failed");
        }
        return uniter.getShell();
    }
    if (source.ShapeType() != TopAbs_COMPOUND) {
        return source;
    }

    BRep_Builder builder;
    TopoDS_Compound comp;
    builder.MakeCompound(comp);
    for (TopExp_Explorer xp(source, TopAbs_SOLID); xp.More(); xp.Next()) {
        BRepTools_ReShape reshape;
        for (TopExp_Explorer it(xp.Current(), TopAbs_SHELL); it.More(); it.Next()) {
            const TopoDS_Shell& currentShell = TopoDS::Shell(it.Current());
            ModelRefine::FaceUniter uniter(currentShell);
            if (uniter.process() && uniter.isModified()) {
                reshape.Replace(currentShell, uniter.getShell());
            }
        }
        builder.Add(comp, reshape.Apply(xp.Current()));
    }
    // free shells
    for (TopExp_Explorer xp(source, TopAbs_SHELL, TopAbs_SOLID); xp.More(); xp.Next()) {
        ModelRefine::FaceUniter uniter(TopoDS::Shell(xp.Current()));
        if (uniter.process()) {
            builder.Add(comp, uniter.getShell());
        }
    }
    // the rest
    for (auto type : {TopAbs_FACE, TopAbs_WIRE, TopAbs_EDGE, TopAbs_VERTEX}) {
        for (TopExp_Explorer xp(source, type, TopAbs_ShapeEnum(type - 1)); xp.More(); xp.Next()) {
            if (!xp.Current().IsNull()) {
                builder.Add(comp, xp.Current());
            }
        }
    }
    return comp;
}

TopoDS_Shape fix(const TopoDS_Shape& source, double precision, double minimum, double maximum)
{
    ShapeFix_Shape fix(source);
    fix.SetPrecision(precision);
    fix.SetMinTolerance(minimum);
    fix.SetMaxTolerance(maximum);
    fix.Perform();

    switch (source.ShapeType()) {
        case TopAbs_SOLID:
            fix.FixWireTool()->Perform();
            fix.FixFaceTool()->Perform();
            fix.FixShellTool()->Perform();
            fix.FixSolidTool()->Perform();
            return fix.FixSolidTool()->Shape();
        case TopAbs_SHELL:
            fix.FixWireTool()->Perform();
            fix.FixFaceTool()->Perform();
            fix.FixShellTool()->Perform();
            return fix.FixShellTool()->Shape();
        case TopAbs_FACE:
            fix.FixWireTool()->Perform();
            fix.FixFaceTool()->Perform();
            break;
        case TopAbs_WIRE:
            fix.FixWireTool()->Perform();
            break;
        default:
            break;
    }
    return fix.Shape();
}

// The history follows the rules of MapperSewing in Part.
class SewingMaker final: public BRepBuilderAPI_MakeShape
{
public:
    SewingMaker(const std::vector<TopoDS_Shape>& shapes, const std::vector<double>& values)
        : sewing(values.at(0), values.at(1) != 0, values.at(2) != 0, values.at(3) != 0, values.at(4) != 0)
    {
        if (values.at(5) != 0) {
            sewing.Load(shapes.at(0));
        }
        else {
            for (const auto& shape : shapes) {
                sewing.Add(shape);
            }
        }
        sewing.Perform();
        myShape = sewing.SewedShape();
        if (values.at(6) != 0 && !myShape.IsNull()) {
            myShape = solidFromClosedShell(myShape);
        }
        Done();
    }

    const TopTools_ListOfShape& Modified(const TopoDS_Shape& source) override
    {
        myGenerated.Clear();
        auto image = sewing.Modified(source);
        if (image.IsNull() || image.IsSame(source)) {
            image = sewing.ModifiedSubShape(source);
        }
        if (!image.IsNull() && !image.IsSame(source)) {
            myGenerated.Append(image);
        }
        return myGenerated;
    }

private:
    BRepBuilderAPI_Sewing sewing;
};

class ShellMaker final: public BRepBuilderAPI_MakeShape
{
public:
    explicit ShellMaker(const std::vector<TopoDS_Shape>& wires)
    {
        for (const auto& wire : wires) {
            generator.AddWire(TopoDS::Wire(wire));
        }
        generator.Perform();
        myShape = generator.Shell();
        Done();
    }

    const TopTools_ListOfShape& Generated(const TopoDS_Shape& source) override
    {
        return generator.GeneratedShapes(source);
    }

private:
    BRepFill_Generator generator;
};
}  // namespace

std::vector<double> sewingValues(const Sewing& params)
{
    return {params.tolerance, double(params.sew), double(params.analysis), double(params.cutting),
            double(params.nonManifold), double(params.load), double(params.solid)};
}

RepairResult repair(
    Repair kind,
    const std::vector<TopoDS_Shape>& shapes,
    const std::vector<double>& values
)
{
    switch (kind) {
        case Repair::Classify:
            return {{}, infiniteStates(shapes)};
        case Repair::RemoveSplitter:
            return {removeSplitter(shapes.at(0)), {}};
        case Repair::Sew:
            return {SewingMaker(shapes, values).Shape(), {}};
        case Repair::SewSolid: {
            BRepBuilderAPI_MakeSolid mkSolid;
            mkSolid.Add(TopoDS::Shell(SewingMaker(shapes, values).Shape()));
            if (!mkSolid.IsDone()) {
                throw Standard_Failure("Error: Result is not a solid");
            }
            TopoDS_Shape solid = mkSolid.Shape();
            // check if the algorithm has confused the inside and outside of the solid
            if (infiniteStates({solid}).front() == TopAbs_IN) {
                solid.Reverse();
            }
            return {solid, {}};
        }
        case Repair::SewShell: {
            const auto& shell = shapes.at(0);
            if (BRepCheck_Analyzer(shell).IsValid()) {
                return {};
            }
            ShapeUpgrade_ShellSewing sewShell;
            return {sewShell.ApplySewing(shell), {1}};
        }
        case Repair::Fix:
            return {fix(shapes.at(0), values.at(0), values.at(1), values.at(2)), {}};
        case Repair::RemoveInternalWires: {
            ShapeUpgrade_RemoveInternalWires fix(shapes.at(0));
            fix.MinArea() = values.at(0);
            const bool done = fix.Perform();
            return {fix.GetResult(), {done}};
        }
        case Repair::RemoveSmallEdges: {
            TopoDS_Shape shape = shapes.at(0);
            Handle(ShapeBuild_ReShape) context = new ShapeBuild_ReShape();
            return {ShapeFix::RemoveSmallEdges(shape, values.at(0), context), {}};
        }
        case Repair::ToNurbs:
            return {BRepBuilderAPI_NurbsConvert(shapes.at(0)).Shape(), {}};
        case Repair::FindFixable: {
            std::vector<int> states;
            for (const auto& shape : shapes) {
                // The fix can change its input, even if it fails.
                const TopoDS_Shape copy = BRepBuilderAPI_Copy(shape).Shape();
                ShapeFix_Shape fix(copy);
                fix.Perform();
                states.push_back(
                    !fix.Shape().IsSame(copy) && BRepCheck_Analyzer(fix.Shape()).IsValid()
                );
            }
            return {{}, states};
        }
    }
    throw Standard_Failure("Unknown repair operation");
}

std::unique_ptr<BRepBuilderAPI_MakeShape> rebuild(
    Rebuild kind,
    const std::vector<TopoDS_Shape>& shapes,
    const std::vector<double>& values
)
{
    switch (kind) {
        case Rebuild::Sew:
            return std::make_unique<SewingMaker>(shapes, values);
        case Rebuild::ShellFromWires:
            return std::make_unique<ShellMaker>(shapes);
    }
    throw Standard_Failure("Unknown repair operation");
}

std::vector<TopoDS_Shape> bodies(const TopoDS_Shape& shape)
{
    std::vector<TopoDS_Shape> found;
    for (auto type : {TopAbs_SOLID, TopAbs_SHELL}) {
        for (TopExp_Explorer it(shape, type); it.More(); it.Next()) {
            found.push_back(it.Current());
        }
        if (!found.empty()) {
            break;
        }
    }
    return found;
}

std::vector<int> infiniteStates(const std::vector<TopoDS_Shape>& solids)
{
    std::vector<int> states;
    for (auto solid : solids) {
        if (solid.ShapeType() == TopAbs_SHELL) {
            solid = BRepBuilderAPI_MakeSolid(TopoDS::Shell(solid)).Solid();
        }
        BRepClass3d_SolidClassifier classifier(solid);
        classifier.PerformInfinitePoint(Precision::Confusion());
        states.push_back(classifier.State());
    }
    return states;
}

TopoDS_Shape solidFromClosedShell(const TopoDS_Shape& shape)
{
    if (shape.ShapeType() == TopAbs_SHELL && shape.Closed()) {
        BRepBuilderAPI_MakeSolid solidMaker(TopoDS::Shell(shape));
        if (solidMaker.IsDone()) {
            TopoDS_Solid temp = solidMaker.Solid();
            // contrary to the occ docs the return value OrientCloseSolid doesn't
            // indicate whether the shell was open or not. It returns true with an
            // open shell and we end up with an invalid solid.
            if (BRepLib::OrientClosedSolid(temp)) {
                return temp;
            }
        }
    }
    return shape;
}

void limitInvalid(const TopoDS_Shape& source, const TopoDS_Shape& result)
{
    TopTools_ListOfShape arguments;
    arguments.Append(source);
    if (!BRepAlgo::IsValid(arguments, result, Standard_False, Standard_False)) {
        ShapeFix_ShapeTolerance().LimitTolerance(
            result, Precision::Confusion(), Precision::Confusion(), TopAbs_SHAPE);
    }
}

TopoDS_Shape finishHelix(const TopoDS_Shape& sweep, double tolerance)
{
    TopoDS_Shape result = sweep;
    if (infiniteStates({result}).front() == TopAbs_IN) {
        result.Reverse();
    }
    // significant precision reduction due to helical approximation - needed to allow fusion
    // to succeed
    ShapeFix_ShapeTolerance().LimitTolerance(result, tolerance);
    // try to auto-fix possible invalid result
    ShapeFix_Solid fixer;
    fixer.Init(TopoDS::Solid(result));
    if (fixer.Perform()) {
        result = fixer.Solid();
    }
    return result;
}
}  // namespace Part::Occt
