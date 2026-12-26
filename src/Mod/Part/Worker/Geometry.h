// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "Protocol.h"

#include <vector>
#include <TopoDS_Shape.hxx>

namespace OcctWorker
{
using Shapes = std::vector<TopoDS_Shape>;

struct History
{
    TopoDS_Shape source;
    Shapes modified;
    Shapes generated;
    bool unchanged;
    bool deleted;
    Shapes offsetEdges;
};

struct Result
{
    TopoDS_Shape source;
    TopoDS_Shape shape;
    std::vector<History> history;
};

enum class BooleanOp { Cut, Fuse, Common };

struct Offset
{
    double distance;
    double tolerance;
    bool intersection;
    bool selfIntersection;
    int mode;
    int join;
    bool fill = false;
};

Frame booleanRequest(std::uint64_t id, const Shapes& operands, BooleanOp op, double fuzzy);
Frame offsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Offset& params);

struct Chamfer
{
    Shapes faces;  // One oriented, adjacent face per selected edge.
    double distance;
    double second;  // Radians for AddDA, millimetres for Add.
    bool byAngle;
};

Frame chamferRequest(std::uint64_t id, const TopoDS_Shape& base, const Shapes& edges,
                     const Chamfer& params);
Frame request(std::uint64_t id, const TopoDS_Shape& base, const Shapes& edges, double radius);
Frame execute(const Frame& input);
Result decode(const Frame& reply, const Frame& input);
}  // namespace OcctWorker
