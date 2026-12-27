// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2008 Werner Mayer <wmayer[at]users.sourceforge.net>     *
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

#include <BRepFilletAPI_MakeFillet.hxx>
#include <Precision.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Edge.hxx>
#include <TopTools_IndexedMapOfShape.hxx>


#include <App/ElementNamingUtils.h>
#include <Base/Exception.h>

#include "FeatureFillet.h"
#include "OcctFaultHandler.h"
#include "TopoShapeOpCode.h"

#ifdef FC_USE_OCCT_WORKER
# include <Mod/Part/Worker/PartBridge.h>
#endif


using namespace Part;

PROPERTY_SOURCE(Part::Fillet, Part::FilletBase)

Fillet::Fillet() = default;

App::DocumentObjectExecReturn* Fillet::execute()
{
    App::DocumentObject* link = Base.getValue();
    if (!link) {
        return new App::DocumentObjectExecReturn("No object linked");
    }


    try {
        TopoShape baseTopoShape
            = Feature::getTopoShape(link, ShapeOption::ResolveLink | ShapeOption::Transform);
        auto baseShape = baseTopoShape.getShape();
        TopTools_IndexedMapOfShape mapOfShape;
        TopExp::MapShapes(baseShape, TopAbs_EDGE, mapOfShape);
        TopTools_IndexedMapOfShape mapOfEdges;
        TopExp::MapShapes(baseShape, TopAbs_EDGE, mapOfEdges);
        std::vector<Part::FilletElement> edges = Edges.getValues();
        std::string fullErrMsg;
        std::vector<TopoShape> selected;

        const auto& vals = EdgeLinks.getSubValues(true);
        const auto& subs = EdgeLinks.getShadowSubs();
        if (subs.size() != (size_t)Edges.getSize()) {
            return new App::DocumentObjectExecReturn("Edge link size mismatch");
        }
        size_t i = 0;
        for (const auto& info : edges) {
            auto& sub = subs[i];
            auto& ref = sub.newName.empty() ? vals[i] : sub.newName;
            auto& oldName = sub.oldName.empty() ? "" : sub.oldName;
            ++i;

            if (Data::hasMissingElement(ref.c_str()) || Data::hasMissingElement(oldName.c_str())) {
                fullErrMsg.append("Missing edge link: ");
                fullErrMsg.append(ref);
                fullErrMsg.append("\n");

                auto removeIt = std::remove(edges.begin(), edges.end(), info);
                edges.erase(removeIt, edges.end());

                continue;
            }

            // Toponaming project March 2024:  Replaced this code because it wouldn't work:
            //            TopoDS_Shape edge;
            //            try {
            //                edge = baseTopoShape.getSubShape(ref.c_str());
            //            }catch(...){}
            auto id = Data::IndexedName(Data::oldElementName(ref.c_str()).c_str()).getIndex();
            const TopoDS_Edge& edge = TopoDS::Edge(mapOfEdges.FindKey(id));

            if (edge.IsNull()) {
                return new App::DocumentObjectExecReturn("Invalid edge link");
            }

            selected.emplace_back(edge);
        }

        if (!fullErrMsg.empty()) {
            return new App::DocumentObjectExecReturn(fullErrMsg);
        }
        Edges.setValues(edges);

#ifdef FC_USE_OCCT_WORKER
        if (OcctWorker::enabled(OcctWorker::Operation::Fillet)) {
            OcctWorker::Sizes sizes;
            for (const auto& info : edges) {
                sizes.emplace_back(info.radius1, info.radius2);
            }
            TopoShape res(0);
            OcctWorker::dressUp(
                res,
                baseTopoShape,
                selected,
                sizes,
                nullptr,
                "Part fillet",
                Part::OpCodes::Fillet
            );
            this->Shape.setValue(res);
            Base::Console().log("OCCT worker: Part fillet completed\n");
            return Part::FilletBase::execute();
        }
#endif

        BRepFilletAPI_MakeFillet mkFillet(baseShape);
        for (std::size_t n = 0; n < edges.size(); ++n) {
            mkFillet.Add(edges[n].radius1, edges[n].radius2, TopoDS::Edge(selected[n].getShape()));
        }
        TopoDS_Shape shape;
        Part::catchOcctFaults([&] { shape = mkFillet.Shape(); });
        if (shape.IsNull()) {
            return new App::DocumentObjectExecReturn("Resulting shape is null");
        }

        TopoShape res(0);
        this->Shape.setValue(res.makeElementShape(mkFillet, baseTopoShape, Part::OpCodes::Fillet));
        return Part::FilletBase::execute();
    }
    catch (const Base::AbortException&) {
        throw;
    }
    catch (const Base::Exception& e) {
        return new App::DocumentObjectExecReturn(e.what());
    }
    catch (Standard_Failure& e) {
        return new App::DocumentObjectExecReturn(e.GetMessageString());
    }
    catch (...) {
        return new App::DocumentObjectExecReturn("A fatal error occurred when making fillets");
    }
}
