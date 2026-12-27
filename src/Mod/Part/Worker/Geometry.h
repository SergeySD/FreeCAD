// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "Protocol.h"

#include <utility>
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

enum class BooleanOp { Cut, Fuse, Common, Section };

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

struct WireOffset
{
    double distance;
    int join;
    bool openResult = false;
    // Offset in the XY plane. A single line has no plane of its own.
    bool planar = false;
    // Use Part's workaround for a single edge with a placement.
    bool resetPlacement = true;
};

// Only Section uses the approximation flag.
Frame booleanRequest(std::uint64_t id, const Shapes& operands, BooleanOp op, double fuzzy,
                     bool approximation = false);
// The optional source only supplies the history. It must contain the edges of the wires.
Frame wireOffsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& wires,
                        const WireOffset& params);
// A ruled loft through the wires, in their order.
Frame loftRequest(std::uint64_t id, const Shapes& wires, bool solid);
Frame offsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Offset& params);

// One pair per selected edge, in millimetres. The second value of a chamfer by angle is in radians.
using Sizes = std::vector<std::pair<double, double>>;

struct Chamfer
{
    Shapes faces;  // One oriented, adjacent face per selected edge.
    bool byAngle;
};

Frame chamferRequest(std::uint64_t id, const TopoDS_Shape& base, const Shapes& edges,
                     const Sizes& sizes, const Chamfer& params);
Frame request(std::uint64_t id, const TopoDS_Shape& base, const Shapes& edges, const Sizes& radii);
Frame execute(const Frame& input);
Result decode(const Frame& reply, const Frame& input);
}  // namespace OcctWorker
