// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2019 Manuel Apeltauer, direkt cnc-systeme GmbH          *
 *   Copyright (c) 2024 Werner Mayer <wmayer[at]users.sourceforge.net>     *
 *                                                                         *
 *   This file is part of FreeCAD.                                         *
 *                                                                         *
 *   FreeCAD is free software: you can redistribute it and/or modify it    *
 *   under the terms of the GNU Lesser General Public License as           *
 *   published by the Free Software Foundation, either version 2.1 of the  *
 *   License, or (at your option) any later version.                       *
 *                                                                         *
 *   FreeCAD is distributed in the hope that it will be useful, but        *
 *   WITHOUT ANY WARRANTY; without even the implied warranty of            *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU      *
 *   Lesser General Public License for more details.                       *
 *                                                                         *
 *   You should have received a copy of the GNU Lesser General Public      *
 *   License along with FreeCAD. If not, see                               *
 *   <https://www.gnu.org/licenses/>.                                      *
 *                                                                         *
 **************************************************************************/

#include <Precision.hxx>
#include <Standard_Failure.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Builder.hxx>


#include "FeatureProjectOnSurface.h"
#include "SurfaceAlgoImpl.h"
#include <Base/Exception.h>


using namespace Part;

PROPERTY_SOURCE(Part::ProjectOnSurface, Part::Feature)
static std::array<const char*, 4> modes = {"All", "Faces", "Edges", nullptr};  // NOLINT

ProjectOnSurface::ProjectOnSurface()
{
    ADD_PROPERTY_TYPE(Mode, (0L), "Projection", App::Prop_None, "Projection mode");
    Mode.setEnums(modes.data());
    ADD_PROPERTY_TYPE(Height, (0.0), "Projection", App::Prop_None, "Extrusion height");
    ADD_PROPERTY_TYPE(Offset, (0.0), "Projection", App::Prop_None, "Offset of solid");
    ADD_PROPERTY_TYPE(
        Direction,
        (Base::Vector3d(0, 0, 1)),
        "Projection",
        App::Prop_None,
        "Direction of projection"
    );
    ADD_PROPERTY_TYPE(SupportFace, (nullptr), "Projection", App::Prop_None, "Support faceo");
    ADD_PROPERTY_TYPE(
        Projection,
        (nullptr),
        "Projection",
        App::Prop_None,
        "Shapes to project onto support face"
    );
}

App::DocumentObjectExecReturn* ProjectOnSurface::execute()
{
    try {
        tryExecute();
        return App::DocumentObject::StdReturn;
    }
    catch (const Standard_Failure& error) {
        throw Base::ValueError(error.GetMessageString());
    }
}

void ProjectOnSurface::tryExecute()
{
    TopoDS_Face supportFace = getSupportFace();

    std::vector<TopoDS_Shape> shapes = getProjectionShapes();
    const auto& vec = Direction.getValue();

    shapes.insert(shapes.begin(), supportFace);
    const double height = Mode.getValue() == 0L ? Height.getValue() : 0.0;
    const auto reply = surface(
        {SurfaceOp::ProjectOnSurface, shapes, {1}, {vec.x, vec.y, vec.z, height}},
        "projection on surface"
    );

    std::vector<TopoDS_Shape> results;
    for (std::size_t i = 0; i < reply.results.size(); i += 3) {
        const auto& projected = reply.results[i];
        const auto& faces = reply.results[i + 1];
        const auto& solids = reply.results[i + 2];
        const bool hasFace = !faces.empty() && !faces.front().IsNull();
        const auto& best = !solids.empty() ? solids : hasFace ? faces : projected;
        results.insert(results.end(), best.begin(), best.end());
    }

    results = filterShapes(results);
    auto currentPlacement = Placement.getValue();
    Shape.setValue(createCompound(results));
    Placement.setValue(currentPlacement);
}

TopoDS_Face ProjectOnSurface::getSupportFace() const
{
    auto support = SupportFace.getValue<Part::Feature*>();
    if (!support) {
        throw Base::ValueError("No support face specified");
    }

    std::vector<std::string> subStrings = SupportFace.getSubValues();
    if (subStrings.size() != 1) {
        throw Base::ValueError("Expect exactly one support face");
    }

    auto topoSupport = Feature::getTopoShape(
        support,
        ShapeOption::NeedSubElement | ShapeOption::ResolveLink | ShapeOption::Transform,
        subStrings[0].c_str()
    );
    return TopoDS::Face(topoSupport.getShape());
}

std::vector<TopoDS_Shape> ProjectOnSurface::getProjectionShapes() const
{
    std::vector<TopoDS_Shape> shapes;
    auto objects = Projection.getValues();
    auto subvalues = Projection.getSubValues();
    if (objects.size() != subvalues.size()) {
        throw Base::ValueError("Number of objects and sub-names differ");
    }

    for (std::size_t index = 0; index < objects.size(); index++) {
        auto topoSupport = Feature::getTopoShape(
            objects[index],
            ShapeOption::NeedSubElement | ShapeOption::ResolveLink | ShapeOption::Transform,
            subvalues[index].c_str()
        );
        shapes.push_back(topoSupport.getShape());
    }

    return shapes;
}

std::vector<TopoDS_Shape> ProjectOnSurface::filterShapes(const std::vector<TopoDS_Shape>& shapes) const
{
    std::vector<TopoDS_Shape> filtered;
    const char* mode = Mode.getValueAsString();
    if (strcmp(mode, "All") == 0) {
        for (const auto& it : shapes) {
            if (!it.IsNull()) {
                filtered.push_back(it);
            }
        }
    }
    else if (strcmp(mode, "Faces") == 0) {
        for (const auto& it : shapes) {
            if (!it.IsNull() && it.ShapeType() == TopAbs_FACE) {
                filtered.push_back(it);
            }
        }
    }
    else if (strcmp(mode, "Edges") == 0) {
        for (const auto& it : shapes) {
            if (it.IsNull()) {
                continue;
            }
            if (it.ShapeType() == TopAbs_EDGE || it.ShapeType() == TopAbs_WIRE) {
                filtered.push_back(it);
            }
            else if (it.ShapeType() == TopAbs_FACE) {
                auto wires = Occt::faceWires(TopoDS::Face(it));
                for (const auto& jt : wires) {
                    filtered.push_back(jt);
                }
            }
        }
    }

    return filtered;
}

TopoDS_Shape ProjectOnSurface::createCompound(const std::vector<TopoDS_Shape>& shapes)
{
    TopLoc_Location loc = getOffsetPlacement();
    bool isIdentity = loc.IsIdentity();
    TopoDS_Compound aCompound;
    if (!shapes.empty()) {
        TopoDS_Builder aBuilder;
        aBuilder.MakeCompound(aCompound);
        for (const auto& it : shapes) {
            if (isIdentity) {
                aBuilder.Add(aCompound, it);
            }
            else {
                aBuilder.Add(aCompound, it.Moved(loc));
            }
        }
    }
    return {std::move(aCompound)};
}

TopLoc_Location ProjectOnSurface::getOffsetPlacement() const
{
    double offset = Offset.getValue();
    if (offset == 0) {
        return {};
    }

    auto vec = Direction.getValue();
    vec.Normalize();
    vec.Scale(offset, offset, offset);
    Base::Matrix4D mat;
    mat.move(vec);
    gp_Trsf move = TopoShape::convert(mat);
    return TopLoc_Location(move);
}

const char* ProjectOnSurface::getViewProviderName() const
{
    return "PartGui::ViewProviderProjectOnSurface";
}
