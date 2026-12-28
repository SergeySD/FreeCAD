// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2007 Werner Mayer <wmayer[at]users.sourceforge.net>     *
 *                                                                         *
 *   This file is part of the FreeCAD CAx development system.              *
 *                                                                         *
 *   This library is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU Library General Public           *
 *   License as published by the Free Software Foundation; either          *
 *   version 2 of the License, or (at your option) any later version.      *
 *                                                                         *
 *   This library  is distributed in the hope that it will be useful,      *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU Library General Public License for more details.                  *
 *                                                                         *
 *   You should have received a copy of the GNU Library General Public     *
 *   License along with this library; see the file COPYING.LIB. If not,    *
 *   write to the Free Software Foundation, Inc., 59 Temple Place,         *
 *   Suite 330, Boston, MA  02111-1307, USA                                *
 *                                                                         *
 ***************************************************************************/

#include <FCConfig.h>

#include <memory>

#include <Mod/Part/App/FCBRepAlgoAPI_BooleanOperation.h>
#include <BRepCheck_Analyzer.hxx>
#include <Standard_Failure.hxx>

#include <App/Application.h>
#include <Base/Exception.h>
#include <Base/Parameter.h>
#include <Base/ProgramVersion.h>

#include "FeaturePartBoolean.h"
#include "FeaturePartSection.h"
#include "ShapeRepair.h"
#include "TopoShapeOpCode.h"
#include "modelRefine.h"

#ifdef FC_USE_OCCT_WORKER
# include <Mod/Part/Worker/PartBridge.h>
#endif


using namespace Part;

namespace Part
{
int checkModelStep()
{
    Base::Reference<ParameterGrp> hGrp = App::GetApplication()
                                             .GetUserParameter()
                                             .GetGroup("BaseApp")
                                             ->GetGroup("Preferences")
                                             ->GetGroup("Mod/Part/Boolean");
    return hGrp->GetBool("CheckModel", true) ? FollowUp::Check : FollowUp::None;
}

void throwIfInvalidIfCheckModel(const TopoDS_Shape& shape)
{
    if (checkModelStep() != FollowUp::None && !isValidResult(shape)) {
        throw Base::RuntimeError("Resulting shape is invalid");
    }
}

bool getRefineModelParameter()
{
    Base::Reference<ParameterGrp> hGrp = App::GetApplication()
                                             .GetUserParameter()
                                             .GetGroup("BaseApp")
                                             ->GetGroup("Preferences")
                                             ->GetGroup("Mod/Part/Boolean");
    return hGrp->GetBool("RefineModel", true);
}

}  // namespace Part

PROPERTY_SOURCE_ABSTRACT(Part::Boolean, Part::Feature)


Boolean::Boolean()
{
    ADD_PROPERTY(Base, (nullptr));
    ADD_PROPERTY(Tool, (nullptr));
    ADD_PROPERTY_TYPE(
        History,
        (ShapeHistory()),
        "Boolean",
        (App::PropertyType)(App::Prop_Output | App::Prop_Transient | App::Prop_Hidden),
        "Shape history"
    );
    History.setSize(0);

    ADD_PROPERTY_TYPE(
        Refine,
        (0),
        "Boolean",
        (App::PropertyType)(App::Prop_None),
        "Refine shape (clean up redundant edges) after this boolean operation"
    );

    this->Refine.setValue(getRefineModelParameter());
}

short Boolean::mustExecute() const
{
    if (Base.getValue() && Tool.getValue()) {
        if (Base.isTouched()) {
            return 1;
        }
        if (Tool.isTouched()) {
            return 1;
        }
    }
    return 0;
}

const char* Boolean::opCode() const
{
    return Part::OpCodes::Boolean;
}

App::DocumentObjectExecReturn* Boolean::execute()
{
    try {
        auto base = Base.getValue();
        auto tool = Tool.getValue();

        if (!base || !tool) {
            return new App::DocumentObjectExecReturn("Linked object is not a Part object");
        }
        std::vector<TopoShape> shapes;
        shapes.reserve(2);
        // Now, let's get the TopoDS_Shape
        shapes.push_back(
            Feature::getTopoShape(Base.getValue(), ShapeOption::ResolveLink | ShapeOption::Transform)
        );
        auto BaseShape = shapes[0].getShape();
        if (BaseShape.IsNull()) {
            throw NullShapeException("Base shape is null");
        }
        shapes.push_back(
            Feature::getTopoShape(Tool.getValue(), ShapeOption::ResolveLink | ShapeOption::Transform)
        );
        auto ToolShape = shapes[1].getShape();
        if (ToolShape.IsNull()) {
            throw NullShapeException("Tool shape is null");
        }

#ifdef FC_USE_OCCT_WORKER
        if (OcctWorker::enabled(OcctWorker::Operation::Boolean)) {
            const auto operation = OcctWorker::booleanOp(opCode());
            const auto section = freecad_cast<Part::Section*>(this);
            if (!section) {
                if (!BRepCheck_Analyzer(BaseShape).IsValid()) {
                    Base::Console().warning("Base shape is not valid for boolean operation");
                }
                if (!BRepCheck_Analyzer(ToolShape).IsValid()) {
                    Base::Console().warning("Tool shape is not valid for boolean operation");
                }
            }
            // Never built. It only computes the same tolerance as the local operation.
            BRepAlgoAPI_BooleanOperation tolerance;
            TopTools_ListOfShape arguments, tools;
            arguments.Append(BaseShape);
            tools.Append(ToolShape);
            tolerance.SetArguments(arguments);
            tolerance.SetTools(tools);
            FCBRepAlgoAPIHelper::setAutoFuzzy(&tolerance);

            const FollowUp next(checkModelStep() | (Refine.getValue() ? FollowUp::Refine : 0));
            TopoShape res(0);
            OcctWorker::boolean(
                res,
                shapes,
                operation,
                tolerance.FuzzyValue(),
                section && section->Approximation.getValue(),
                "Part boolean",
                opCode()
            );
            throwIfInvalidIfCheckModel(res.getShape());
            if (this->Refine.getValue()) {
                res = res.makeElementRefine();
            }
            this->Shape.setValue(res);
            Base::Console().log("OCCT worker: Part boolean completed\n");
            copyMaterial(base);
            return Part::Feature::execute();
        }
#endif

        std::unique_ptr<BRepAlgoAPI_BooleanOperation> mkBool(makeOperation(BaseShape, ToolShape));
        if (!mkBool->IsDone()) {
            std::stringstream error;
            error << "Boolean operation failed";
            if (BaseShape.ShapeType() != TopAbs_SOLID) {
                error << std::endl << base->Label.getValue() << " is not a solid";
            }
            if (ToolShape.ShapeType() != TopAbs_SOLID) {
                error << std::endl << tool->Label.getValue() << " is not a solid";
            }
            return new App::DocumentObjectExecReturn(error.str());
        }
        TopoDS_Shape resShape = mkBool->Shape();
        if (resShape.IsNull()) {
            return new App::DocumentObjectExecReturn("Resulting shape is null");
        }

        throwIfInvalidIfCheckModel(resShape);

        TopoShape res(0);
        res.makeElementShape(*mkBool, shapes, opCode());
        if (this->Refine.getValue()) {
            res = res.makeElementRefine();
        }
        this->Shape.setValue(res);
        copyMaterial(base);
        return Part::Feature::execute();
    }
    catch (const Base::AbortException&) {
        throw;
    }
    catch (const Base::Exception& e) {
        return new App::DocumentObjectExecReturn(e.what());
    }
    catch (...) {
        return new App::DocumentObjectExecReturn(
            "A fatal error occurred when running boolean operation"
        );
    }
}

void Boolean::Restore(Base::XMLReader& reader)
{
    ExtensionContainer::Restore(reader);

    // The Refine property was added in FreeCAD 0.17, so any file before that will not have it set.
    // For these files, the appropriate default value is false.
    if (Base::getVersion(reader.ProgramVersion) < Base::Version::v0_17) {
        Refine.setValue(false);
    }
}
