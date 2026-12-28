// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include "Geometry.h"

#include <QDeadlineTimer>
#include <QProcess>
#include <QString>
#include <memory>
#include <atomic>

namespace OcctWorker
{
// Owned by a single calling thread. Never share a QProcess between threads.
class Session
{
public:
    ~Session();
    void reset();
    qint64 pid() const { return idle ? idle->processId() : 0; }

private:
    friend struct Client;
    std::unique_ptr<QProcess> idle;
    std::unique_ptr<QObject> listener;
    std::uint64_t device = 0;
    std::uint64_t inode = 0;
    QDeadlineTimer expires;
};

// The application supplies the absolute path from its own distribution.
struct Client
{
    QString executable;
    int timeoutMs = 30000;
    const std::atomic_bool* cancelled = nullptr;

    bool (*cancelRequested)() = nullptr;

    // For a request above largeRequest bytes, which can take minutes.
    int largeTimeoutMs = 0;
    bool (*largeCancelRequested)() = nullptr;

    Session* session = nullptr;

    // Steps of Part::FollowUp for each operation with history.
    int steps = 0;

    void checkCancellation() const;
    Frame exchange(const Frame& input) const;
    Result booleanOperation(const Shapes& operands, BooleanOp op, double fuzzy,
                            bool approximation = false) const;
    Result wireOffset(const TopoDS_Shape& source, const Shapes& wires, const WireOffset& params) const;
    Result loft(const Shapes& named, const Shapes& profiles, const Loft& params) const;
    Result pipeShell(const Shapes& named, const TopoDS_Shape& spine, const Shapes& profiles,
                     const PipeShell& params) const;
    Result pipe(const TopoDS_Shape& spine, const TopoDS_Shape& profile,
                std::optional<double> finish = {}) const;
    Result rebuild(const Shapes& named, const Shapes& pieces, Part::Rebuild kind,
                   const std::vector<double>& values) const;
    Result refine(const TopoDS_Shape& source) const;
    Part::RepairResult repair(Part::Repair kind, const Shapes& shapes,
                              const std::vector<double>& values) const;
    Result thickness(const TopoDS_Shape& source, const Shapes& faces, const Offset& params) const;
    Result generalFuse(const Shapes& operands, double fuzzy) const;
    Result draft(const TopoDS_Shape& source, const Shapes& faces, const Draft& params) const;
    Result defeaturing(const TopoDS_Shape& source, const Shapes& faces) const;
    Result prismUntil(const Shapes& named, const TopoDS_Shape& base, const TopoDS_Shape& profile,
                      const TopoDS_Shape& support, const TopoDS_Shape& upTo, const gp_Dir& direction,
                      int mode) const;
    Part::HiddenLines hiddenLines(const TopoDS_Shape& shape, const HLRAlgo_Projector& projector,
                                  const Part::HiddenLineOptions& options) const;
    TopoDS_Shape splitFlat(const Shapes& shapes, double fuzzy, bool keepInputs,
                           std::string& warnings) const;
    TopoDS_Shape revolutionUntil(const Part::RevolutionUntil& params) const;
    TopoDS_Shape primitive(const Part::PrimitiveSpec& params) const;
    Shapes transform(const TopoDS_Shape& shape, const std::vector<gp_Trsf>& trsfs, bool copy) const;
    TopoDS_Shape transform(const TopoDS_Shape& shape, const gp_GTrsf& trsf, bool copySource,
                           bool copy) const;
    Result sweep(const TopoDS_Shape& base, const Part::SweepSpec& params) const;
    Part::SurfaceReply surface(const Part::SurfaceCall& call) const;
    // Only document writers send a document. It then replaces the shapes.
    Part::Occt::Reply calls(const std::string& algorithm, const Part::Occt::Calls& calls,
                            std::string document = {}) const;
    Result offset(const TopoDS_Shape& source, const Offset& params) const;
    Result chamfer(const TopoDS_Shape& base, const Shapes& edges, const Sizes& sizes,
                   const Chamfer& params) const;
    Result fillet(const TopoDS_Shape& base, const Shapes& edges, const Sizes& radii) const;

private:
    Result compute(Frame input) const;
};
}  // namespace OcctWorker
