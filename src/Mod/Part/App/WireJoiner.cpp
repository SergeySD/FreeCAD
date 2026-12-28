// SPDX-License-Identifier: LGPL-2.1-or-later

/****************************************************************************
 *   Copyright (c) 2022 Zheng Lei (realthunder) <realthunder.dev@gmail.com> *
 *                                                                          *
 *   This file is part of the FreeCAD CAx development system.               *
 *                                                                          *
 *   This library is free software; you can redistribute it and/or          *
 *   modify it under the terms of the GNU Library General Public            *
 *   License as published by the Free Software Foundation; either           *
 *   version 2 of the License, or (at your option) any later version.       *
 *                                                                          *
 *   This library  is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of         *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the          *
 *   GNU Library General Public License for more details.                   *
 *                                                                          *
 *   You should have received a copy of the GNU Library General Public      *
 *   License along with this library; see the file COPYING.LIB. If not,     *
 *   write to the Free Software Foundation, Inc., 59 Temple Place,          *
 *   Suite 330, Boston, MA  02111-1307, USA                                 *
 *                                                                          *
 ****************************************************************************/

#include <BRepTools_History.hxx>
#include <Standard_ProgramError.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS.hxx>
#include <TopTools_IndexedMapOfShape.hxx>

#include <App/Application.h>
#include <Base/Exception.h>

#include "WireJoiner.h"

#include "SurfaceMapper.h"

using namespace Part;

class WireJoiner::WireJoinerP
{
public:
    const int firstIteration = static_cast<int>(
        App::GetApplication()
            .GetParameterGroupByPath("User parameter:BaseApp/Preferences/WireJoiner")
            ->GetInt("Iteration", 0)
    );
    Occt::JoinOptions options;
    std::vector<TopoShape> sourceEdgeArray;
    // The same edges, as the last run returned them.
    std::vector<TopoShape> joinedEdgeArray;
    // The source edges without duplicates, with their final vertices.
    std::vector<TopoShape> sourceEdges;
    SurfaceStep step;
    TopoDS_Shape openWires;
    Handle(BRepTools_History) aHistory = new BRepTools_History;

    void build()
    {
        const SurfaceCall call {
            SurfaceOp::JoinWires,
            shapesOf(sourceEdgeArray),
            {options.splitEdges, options.mergeEdges, options.outline, options.tightBound},
            {options.tolerance, options.angularTolerance}
        };
        SurfaceReply reply;
        try {
            reply = surface(call, "wire joiner", firstIteration);
        }
        catch (const Standard_ProgramError& e) {
            throw Base::RuntimeError(e.GetMessageString());
        }
        step = std::move(reply.steps.front());
        openWires = reply.results[0][0];
        sourceEdges.clear();
        const auto& finalEdges = reply.results[1];
        for (std::size_t i = 0; i < finalEdges.size(); ++i) {
            if (!finalEdges[i].IsNull()) {
                sourceEdges.push_back(sourceEdgeArray[i]);
                sourceEdges.back().setShape(finalEdges[i], false);
            }
        }
        recordHistory(call.shapes, reply.shapes);
        joinedEdgeArray = sourceEdgeArray;
        rebind(joinedEdgeArray, reply);
    }

    // The caller asks with the edges that it added, not with the copies of the worker.
    void recordHistory(const std::vector<TopoDS_Shape>& originals, const std::vector<TopoDS_Shape>& copies)
    {
        TopTools_IndexedMapOfShape from;
        TopTools_IndexedMapOfShape to;
        for (auto type : {TopAbs_VERTEX, TopAbs_EDGE}) {
            for (std::size_t i = 0; i < originals.size(); ++i) {
                TopExp::MapShapes(originals[i], type, from);
                TopExp::MapShapes(copies[i], type, to);
            }
        }
        aHistory = new BRepTools_History;
        for (const auto& row : step.rows) {
            const int index = to.FindIndex(row.source);
            const auto& source = index > 0 ? from(index) : row.source;
            for (const auto& shape : row.modified) {
                aHistory->AddModified(source, shape);
            }
            for (const auto& shape : row.generated) {
                aHistory->AddGenerated(source, shape);
            }
            if (row.deleted) {
                aHistory->Remove(source);
            }
        }
    }

    bool getOpenWires(TopoShape& shape, const char* op, bool noOriginal)
    {
        if (openWires.IsNull()) {
            shape.setShape(TopoShape());
            return false;
        }
        auto comp = openWires;
        if (noOriginal) {
            TopoShape source(-1);
            source.makeElementCompound(joinedEdgeArray);
            auto wires = TopoShape(openWires, -1).getSubTopoShapes(TopAbs_WIRE);
            bool touched = false;
            for (auto it = wires.begin(); it != wires.end();) {
                bool purge = true;
                for (const auto& edge : it->getSubShapes(TopAbs_EDGE)) {
                    if (source.findSubShapesWithSharedVertex(TopoShape(edge, -1)).empty()) {
                        purge = false;
                        break;
                    }
                }
                if (purge) {
                    it = wires.erase(it);
                    touched = true;
                }
                else {
                    ++it;
                }
            }
            if (touched) {
                if (wires.empty()) {
                    shape.setShape(TopoShape());
                    return false;
                }
                comp = TopoShape(-1).makeElementCompound(wires).getShape();
            }
        }
        shape.makeShapeWithElementMap(comp, SurfaceMapper(step), sourceEdges, op);
        return true;
    }

    bool getResultWires(TopoShape& shape, const char* op)
    {
        shape.makeShapeWithElementMap(step.shape, SurfaceMapper(step), sourceEdges, op);
        return true;
    }
};


WireJoiner::WireJoiner()
    : pimpl(new WireJoinerP())
{}

WireJoiner::~WireJoiner() = default;

void WireJoiner::addShape(const TopoShape& shape)
{
    NotDone();
    for (auto& edge : shape.getSubTopoShapes(TopAbs_EDGE)) {
        pimpl->sourceEdgeArray.push_back(edge);
    }
}

void WireJoiner::addShape(const std::vector<TopoShape>& shapes)
{
    NotDone();
    for (const auto& shape : shapes) {
        for (auto& edge : shape.getSubTopoShapes(TopAbs_EDGE)) {
            pimpl->sourceEdgeArray.push_back(edge);
        }
    }
}

void WireJoiner::addShape(const std::vector<TopoDS_Shape>& shapes)
{
    NotDone();
    for (const auto& shape : shapes) {
        for (TopExp_Explorer xp(shape, TopAbs_EDGE); xp.More(); xp.Next()) {
            pimpl->sourceEdgeArray.emplace_back(TopoDS::Edge(xp.Current()), -1);
        }
    }
}

void WireJoiner::setOutline(bool enable)
{
    if (enable != pimpl->options.outline) {
        NotDone();
        pimpl->options.outline = enable;
    }
}

void WireJoiner::setTightBound(bool enable)
{
    if (enable != pimpl->options.tightBound) {
        NotDone();
        pimpl->options.tightBound = enable;
    }
}

void WireJoiner::setSplitEdges(bool enable)
{
    if (enable != pimpl->options.splitEdges) {
        NotDone();
        pimpl->options.splitEdges = enable;
    }
}

void WireJoiner::setMergeEdges(bool enable)
{
    if (enable != pimpl->options.splitEdges) {
        NotDone();
        pimpl->options.mergeEdges = enable;
    }
}

void WireJoiner::setTolerance(double tol, double atol)
{
    if (tol >= 0 && tol != pimpl->options.tolerance) {
        NotDone();
        pimpl->options.tolerance = tol;
    }
    if (atol >= 0 && atol != pimpl->options.angularTolerance) {
        NotDone();
        pimpl->options.angularTolerance = atol;
    }
}

#if OCC_VERSION_HEX < 0x070600
void WireJoiner::Build()
{
#else
void WireJoiner::Build(const Message_ProgressRange& theRange)
{
    (void)theRange;
#endif
    if (IsDone()) {
        return;
    }
    pimpl->build();
    if (pimpl->step.shape.NbChildren() > 0) {
        myShape = pimpl->step.shape;
    }
    else {
        myShape.Nullify();
    }
    Done();
}

bool WireJoiner::getOpenWires(TopoShape& shape, const char* op, bool noOriginal)
{
    Build();
    return pimpl->getOpenWires(shape, op, noOriginal);
}

bool WireJoiner::getResultWires(TopoShape& shape, const char* op)
{
    Build();
    return pimpl->getResultWires(shape, op);
}

const TopTools_ListOfShape& WireJoiner::Generated(const TopoDS_Shape& SThatGenerates)
{
    Build();
    return pimpl->aHistory->Generated(SThatGenerates);
}

const TopTools_ListOfShape& WireJoiner::Modified(const TopoDS_Shape& SThatModifies)
{
    Build();
    return pimpl->aHistory->Modified(SThatModifies);
}

Standard_Boolean WireJoiner::IsDeleted(const TopoDS_Shape& SDeleted)
{
    Build();
    return pimpl->aHistory->IsRemoved(SDeleted);
}
