// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <string>
#include <vector>
#include <BRepTools_History.hxx>
#include <Message_ProgressRange.hxx>
#include <Precision.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS_Edge.hxx>
#include <TopoDS_Shape.hxx>

/// The algorithm of Part::WireJoiner without element names. The worker compiles it too.
namespace Part::Occt
{
struct JoinOptions
{
    double tolerance = Precision::Confusion();
    double angularTolerance = Precision::Angular();
    bool splitEdges = true;
    bool mergeEdges = true;
    bool outline = false;
    bool tightBound = true;
};

/// Progress and messages. FreeCAD has its own observer, the worker only sends the texts back.
class JoinObserver
{
public:
    virtual ~JoinObserver() = default;
    virtual void start(const char* /*text*/, std::size_t /*steps*/)
    {}
    virtual void next()
    {}
    virtual void stop()
    {}
    virtual void checkAbort()
    {}
    /// For the OCCT algorithms that accept one.
    virtual Message_ProgressRange range()
    {
        return {};
    }
    virtual void warn(const std::string& text)
    {
        warnings += text + '\n';
    }
    virtual void error(const std::string& text)
    {
        errors += text + '\n';
    }
    /// Output for developers, only with a log level above the default.
    virtual void log(const std::string& /*text*/)
    {}
    virtual void message(const std::string& /*text*/)
    {}
    virtual void show(const TopoDS_Shape& /*shape*/, const std::string& /*name*/)
    {}

    int firstIteration = 0;
    bool trace = false;
    bool traceHistory = false;
    std::string warnings;
    std::string errors;
};

struct JoinedWires
{
    TopoDS_Compound wires;
    /// Null without open wires.
    TopoDS_Compound openWires;
    /// The source edges, in the order of the input. An edge can have a new vertex. Null if the edge
    /// is already in the list.
    std::vector<TopoDS_Shape> edges;
    Handle(BRepTools_History) history;
};

JoinedWires joinWires(
    const std::vector<TopoDS_Edge>& edges,
    const JoinOptions& options,
    JoinObserver& observer
);
}  // namespace Part::Occt
