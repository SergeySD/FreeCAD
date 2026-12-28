// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "SurfaceAlgo.h"
#include "TopoShapeMapper.h"

namespace Part
{
/// The element history of a step. The step must live longer.
class SurfaceMapper: public TopoShape::Mapper
{
public:
    explicit SurfaceMapper(const SurfaceStep& step)
    {
        for (const auto& row : step.rows) {
            rows.emplace(row.source, &row);
        }
    }

    const std::vector<TopoDS_Shape>& modified(const TopoDS_Shape& source) const override
    {
        const auto it = rows.find(source);
        return it == rows.end() ? _res : it->second->modified;
    }

    const std::vector<TopoDS_Shape>& generated(const TopoDS_Shape& source) const override
    {
        const auto it = rows.find(source);
        return it == rows.end() ? _res : it->second->generated;
    }

private:
    std::unordered_map<TopoDS_Shape, const SurfaceStep::Row*, ShapeHasher, ShapeHasher> rows;
};

/// Put the copies of a reply into the named shapes. They are the shapes of the call from first.
inline void rebind(std::vector<TopoShape>& sources, const SurfaceReply& reply, std::size_t first = 0)
{
    for (auto& source : sources) {
        const auto& copy = reply.shapes[first++];
        if (!source.getShape().IsEqual(copy)) {
            source.setShape(copy, /*resetElementMap=*/false);
        }
    }
}

/// Put the elements of the call back into a named result of its reply. Later operations look for the
/// elements that shapes share, as after a local run. Do this after the names, which need the copies.
void restoreElements(TopoShape& result, const SurfaceCall& call, const SurfaceReply& reply);

inline std::vector<TopoDS_Shape> shapesOf(const std::vector<TopoShape>& sources)
{
    std::vector<TopoDS_Shape> shapes;
    shapes.reserve(sources.size());
    for (const auto& source : sources) {
        shapes.push_back(source.getShape());
    }
    return shapes;
}
}  // namespace Part
