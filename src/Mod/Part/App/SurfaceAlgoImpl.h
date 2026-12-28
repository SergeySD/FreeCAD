// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "SurfaceAlgo.h"

#include <BRepBuilderAPI_MakeShape.hxx>
#include <Standard_ConstructionError.hxx>

namespace Part::Occt
{
/// Reject arguments that do not fit the operation.
inline void need(bool condition)
{
    if (!condition) {
        throw Standard_ConstructionError("Invalid arguments of a surface operation");
    }
}

const char* failureText(const Standard_Failure& failure);

using SurfaceRows = std::vector<SurfaceStep::Row>;
SurfaceRows historyRows(const BRepTools_History& history, const std::vector<TopoDS_Shape>& sources);
/// Ignore a failure of single queries, as the mappers of FreeCAD do.
SurfaceRows makerRows(BRepBuilderAPI_MakeShape& maker, const std::vector<TopoDS_Shape>& sources);

/// A plane as ten reals: location, direction, X direction, handedness.
void writePlane(const gp_Pln& plane, std::vector<double>& reals);
gp_Pln readPlane(const SurfaceCall& call);

/// The outer wire first.
std::vector<TopoDS_Wire> faceWires(const TopoDS_Face& face);
TopoDS_Face validateFace(const TopoDS_Face& face);
bool isInside(const TopoDS_Wire& outer, const TopoDS_Wire& inner);
void makeFaces(const SurfaceCall& call, JoinObserver& observer, SurfaceReply& reply);
void fixFaces(const SurfaceCall& call, SurfaceReply& reply);
}  // namespace Part::Occt
