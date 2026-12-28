// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2016 Victor Titov (DeepSOIC) <vv.titov@gmail.com>       *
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

#include "FaceMakerCheese.h"
#include "SurfaceAlgoImpl.h"
#include "SurfaceMapper.h"


using namespace Part;

TYPESYSTEM_SOURCE(Part::FaceMakerCheese, Part::FaceMakerPublic)


TopoDS_Face FaceMakerCheese::validateFace(const TopoDS_Face& face)
{
    return Occt::validateFace(face);
}

bool FaceMakerCheese::isInside(const TopoDS_Wire& wire1, const TopoDS_Wire& wire2)
{
    return Occt::isInside(wire1, wire2);
}

TopoDS_Shape FaceMakerCheese::makeFace(const std::vector<TopoDS_Wire>& wires)
{
    if (wires.empty()) {
        return {};
    }
    const SurfaceCall call {
        SurfaceOp::CheeseShape,
        {wires.begin(), wires.end()},
        {static_cast<int>(wires.size())},
        {}
    };
    const auto reply = surface(call, "face maker");
    TopoShape shape(reply.results.front().front());
    restoreElements(shape, call, reply);
    return shape.getShape();
}


std::string FaceMakerCheese::getUserFriendlyName() const
{
    return {tr("Cheese facemaker").toStdString()};
}

std::string FaceMakerCheese::getBriefExplanation() const
{
    return {tr("Supports making planar faces with holes, but no islands inside holes").toStdString()};
}

void FaceMakerCheese::Build_Essence()
{
    buildFaces(SurfaceOp::CheeseFaces, {this});
}
