// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "Protocol.h"

#include <array>
#include <optional>
#include <utility>
#include <vector>
#include <gp_Dir.hxx>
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
    // Pipe shell: one list with the first and the last section. General fuse: the images per operand.
    std::vector<Shapes> extra;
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

struct Loft
{
    bool solid;
    bool ruled = true;
    // Repeat the first profile at the end.
    bool closed = false;
    int maxDegree = 8;
};

enum class PipeMode { Default, Frenet, CorrectedFrenet, Fixed, Binormal, Auxiliary };

struct PipeShell
{
    PipeMode mode = PipeMode::Default;
    int transition = 0;
    // 3D, boundary and angular tolerance. Without them OCCT uses its own values.
    std::optional<std::array<double, 3>> tolerance;
    bool solid = false;
    // Also return the first and the last section of an open shell.
    bool ends = false;
    gp_Dir binormal;
    TopoDS_Shape auxiliary;
    bool curvilinear = false;
};

// Only Section uses the approximation flag.
Frame booleanRequest(std::uint64_t id, const Shapes& operands, BooleanOp op, double fuzzy,
                     bool approximation = false);
// The optional source only supplies the history. It must contain the edges of the wires.
Frame wireOffsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& wires,
                        const WireOffset& params);
// A loft through the profiles, in their order. If there are named shapes, they supply the history
// instead of the profiles and must contain the elements of the profiles.
Frame loftRequest(std::uint64_t id, const Shapes& named, const Shapes& profiles, const Loft& params);
// Without named shapes the reply has no history.
Frame pipeShellRequest(std::uint64_t id, const Shapes& named, const TopoDS_Shape& spine,
                       const Shapes& profiles, const PipeShell& params);
// Sweep a face along a wire with the Frenet mode. The reply has no history.
Frame pipeRequest(std::uint64_t id, const TopoDS_Shape& spine, const TopoDS_Shape& profile);
Frame thicknessRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces,
                       const Offset& params);
Frame generalFuseRequest(std::uint64_t id, const Shapes& operands, double fuzzy);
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
