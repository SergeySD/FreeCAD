// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "Protocol.h"
#include "CallsWire.h"

#include <array>
#include <optional>
#include <utility>
#include <vector>
#include <gp_Dir.hxx>
#include <gp_Pln.hxx>
#include <TopoDS_Shape.hxx>
#include <Mod/Part/App/OcctAlgo.h>
#include <Mod/Part/App/OcctRepair.h>
#include <Mod/Part/App/OcctSolids.h>
#include <Mod/Part/App/SurfaceAlgo.h>

namespace OcctWorker
{
// The message for a repair that leaves nothing.
constexpr const char* nullShape = "Null shape";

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

// A refined shape. Without a shape the refinement failed with this error.
struct Refined
{
    TopoDS_Shape source;
    TopoDS_Shape shape;
    std::vector<History> history;
    // Images of intermediate shapes. The element names need them too.
    Shapes orphans;
    std::vector<int> states;
    std::string error;
};

// The answers to the steps of Part::FollowUp.
struct Followed
{
    std::optional<bool> valid;
    // A TopAbs_State for each of Occt::bodies().
    std::optional<std::vector<int>> states;
    std::optional<Refined> refined;
};

struct Result
{
    TopoDS_Shape source;
    TopoDS_Shape shape;
    std::vector<History> history;
    // Pipe shell: one list with the first and the last section. General fuse: the images per operand.
    // Prism: one list with the bottom faces. Plain operations: one list with all results.
    std::vector<Shapes> extra;
    // Warnings of OCCT for the user.
    std::string message;
    Followed followed;
    // Only for surface operations.
    Part::SurfaceReply surface = {};
    // The result of recorded calls.
    Part::Occt::Reply calls = {};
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

struct Draft
{
    gp_Dir direction;
    double angle;
    gp_Pln neutral;
    // Leave out the faces that OCCT rejects.
    bool retry;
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
// With a tolerance the worker also applies Occt::finishHelix().
Frame pipeRequest(std::uint64_t id, const TopoDS_Shape& spine, const TopoDS_Shape& profile,
                  std::optional<double> finish = {});
Frame thicknessRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces,
                       const Offset& params);
Frame generalFuseRequest(std::uint64_t id, const Shapes& operands, double fuzzy);
Frame offsetRequest(std::uint64_t id, const TopoDS_Shape& source, const Offset& params);
Frame draftRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces,
                   const Draft& params);
Frame defeaturingRequest(std::uint64_t id, const TopoDS_Shape& source, const Shapes& faces);
// Extrude the profile from the base up to a face. The support can be null.
Frame prismUntilRequest(std::uint64_t id, const Shapes& named, const TopoDS_Shape& base,
                        const TopoDS_Shape& profile, const TopoDS_Shape& support,
                        const TopoDS_Shape& upTo, const gp_Dir& direction, int mode);
// The named shapes supply the history and must contain the elements of the pieces.
Frame rebuildRequest(std::uint64_t id, const Shapes& named, const Shapes& pieces, Part::Rebuild kind,
                     const std::vector<double>& values);
// The reply has no other result than the refined shape.
Frame refineRequest(std::uint64_t id, const TopoDS_Shape& source);
// Join steps of Part::FollowUp to an operation with history.
void addSteps(Frame& input, int steps);

Frame sweepRequest(std::uint64_t id, const TopoDS_Shape& base, const Part::SweepSpec& params);

// Keep the nearest known OCCT exception type, and throw it again in the client.
Frame modelFailure(std::uint64_t id, const Standard_Failure& error);
[[noreturn]] void rethrow(const ModelError& error);

// Plain operations return neither the history nor the inputs.
Frame hiddenLinesRequest(std::uint64_t id, const TopoDS_Shape& shape,
                         const HLRAlgo_Projector& projector, const Part::HiddenLineOptions& options);
Frame splitFlatRequest(std::uint64_t id, const Shapes& shapes, double fuzzy, bool keepInputs);
Frame revolutionUntilRequest(std::uint64_t id, const Part::RevolutionUntil& params);
Frame repairRequest(std::uint64_t id, Part::Repair kind, const Shapes& shapes,
                    const std::vector<double>& values);
Frame primitiveRequest(std::uint64_t id, const Part::PrimitiveSpec& params);
// One result for each transform.
Frame transformRequest(std::uint64_t id, const TopoDS_Shape& shape, const std::vector<gp_Trsf>& trsfs,
                       bool copy);
Frame transformRequest(std::uint64_t id, const TopoDS_Shape& shape, const gp_GTrsf& trsf,
                       bool copySource, bool copy);
// The reply returns copies of the input shapes, because its history and its results refer to them.
Frame surfaceRequest(std::uint64_t id, const Part::SurfaceCall& call);
Frame callsRequest(std::uint64_t id, const std::string& algorithm, const Part::Occt::Calls& calls,
                   std::string document = {});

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
