// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <memory>
#include <vector>
#include <TopoDS_Shape.hxx>
#include "OcctRepair.h"
#include "TopoShape.h"

/// Repair and assembly of shapes in the OCCT worker or, if its policy excludes them, in this process.
namespace Part
{
struct FollowUpState;

/// Says what the caller does with the next named result of the worker, so that one request does all of
/// it. The answers stay valid for this scope and apply only to the shapes that they describe.
class PartExport FollowUp: public FollowUpStep
{
public:
    explicit FollowUp(int steps = None);
    ~FollowUp();
    FollowUp(const FollowUp&) = delete;
    FollowUp& operator=(const FollowUp&) = delete;

    /// True if the worker does this step. The policy can exclude it.
    bool includes(int step) const;

private:
    std::unique_ptr<FollowUpState> outer;
};

/// A failure of OCCT is a Standard_Failure, as from the algorithm itself.
PartExport RepairResult repair(
    Repair kind,
    const std::vector<TopoDS_Shape>& shapes,
    const std::vector<double>& values = {}
);
PartExport TopoDS_Shape sew(const std::vector<TopoDS_Shape>& shapes, const Sewing& params);
/// Return the shell itself if it is valid.
PartExport TopoDS_Shape sewInvalidShell(const TopoDS_Shape& shell);
/// A solid whose infinite point is inside is reversed.
PartExport bool isInsideOut(const TopoDS_Shape& solid);
PartExport std::vector<int> infiniteStates(const std::vector<TopoDS_Shape>& solids);
PartExport bool isValidResult(const TopoDS_Shape& shape);

/// Sew the pieces. The named shapes contain them and supply the element names.
PartExport void sewNamed(
    TopoShape& result,
    const std::vector<TopoShape>& named,
    const std::vector<TopoDS_Shape>& pieces,
    const Sewing& params,
    const char* op
);
}  // namespace Part
