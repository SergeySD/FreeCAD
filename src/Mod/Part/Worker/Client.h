// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once
#include "Geometry.h"

#include <QString>
#include <atomic>

namespace OcctWorker
{
// The application supplies the absolute path from its own distribution.
struct Client
{
    QString executable;
    int timeoutMs = 30000;
    const std::atomic_bool* cancelled = nullptr;

    bool (*cancelRequested)() = nullptr;

    void checkCancellation() const;
    Frame exchange(const Frame& input) const;
    Result booleanOperation(const Shapes& operands, BooleanOp op, double fuzzy) const;
    Result offset(const TopoDS_Shape& source, const Offset& params) const;
    Result chamfer(const TopoDS_Shape& base, const Shapes& edges, const Chamfer& params) const;
    Result fillet(const TopoDS_Shape& base, const Shapes& edges, double radius) const;
};
}  // namespace OcctWorker
