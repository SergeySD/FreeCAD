// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Application side only. Never link the standalone worker to FreeCAD or Qt.
#include "Client.h"
#include <App/Application.h>
#include <Base/Console.h>
#include <Base/Exception.h>
#include <Base/Sequencer.h>
#include <Mod/Part/App/TopoShape.h>
#include <Mod/Part/App/TopoShapeOpCode.h>
#include <QDir>
#include <cstring>
#include <NCollection_IndexedMap.hxx>
#include <TopoDS_Iterator.hxx>
#include <TopTools_ShapeMapHasher.hxx>

namespace OcctWorker
{
enum class Operation { Fillet, Chamfer, Boolean, Offset };

// One policy for both Part and PartDesign, fixed when Part is loaded.
PartExport bool enabled(Operation operation);

PartExport Session* applicationSession();

inline Client applicationClient()
{
    const QDir home(QString::fromStdString(App::Application::getHomePath()));
    Client client {home.filePath(QStringLiteral("bin/FreeCADOcctWorker"))};
    client.session = applicationSession();
    client.cancelRequested = [] { return Base::Sequencer().wasCanceled(); };
    return client;
}

class HistoryMapper final: public Part::TopoShape::Mapper
{
public:
    explicit HistoryMapper(const std::vector<OcctWorker::History>& history)
        : rows(history)
    {
        for (const auto& row : rows) {
            indices.Add(row.source);
        }
        OcctWorker::require(static_cast<std::size_t>(indices.Extent()) == rows.size());
    }

    const OcctWorker::Shapes& modified(const TopoDS_Shape& source) const override
    {
        return lookup(source).modified;
    }

    const OcctWorker::Shapes& generated(const TopoDS_Shape& source) const override
    {
        return lookup(source).generated;
    }

private:
    const OcctWorker::History& lookup(const TopoDS_Shape& source) const
    {
        const int index = indices.FindIndex(source);
        OcctWorker::require(index > 0);
        return rows[index - 1];
    }

    const std::vector<OcctWorker::History>& rows;
    NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher> indices;
};

// Write the named shape to result only after a valid reply. Rebind source to the
// decoded copy that shares topology with it. The caller's name goes to the log.
inline void dressUp(
    Part::TopoShape& result,
    Part::TopoShape& source,
    const std::vector<Part::TopoShape>& edges,
    const Sizes& sizes,
    const Chamfer* chamfer,
    const char* caller,
    const char* op
)
{
    if (edges.empty()) {
        throw Base::CADKernelError("There are no suitable edges for chamfer or fillet");
    }
    Shapes selection;
    selection.reserve(edges.size());
    for (const auto& edge : edges) {
        selection.push_back(edge.getShape());
    }

    try {
        const auto client = applicationClient();
        const auto reply = chamfer ? client.chamfer(source.getShape(), selection, sizes, *chamfer)
                                   : client.fillet(source.getShape(), selection, sizes);
        // The decoder validated the indexed source table. Preserve FreeCAD's
        // original names, tag and string hasher on the decoded copy.
        source.setShape(reply.source, /*resetElementMap=*/false);
        const HistoryMapper history(reply.history);
        Part::TopoShape candidate(result.Tag, result.Hasher);
        candidate.makeShapeWithElementMap(reply.shape, history, {source}, op);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        result = candidate;
    }
    catch (const Error& error) {
        if (error.code == Failure::Cancelled) {
            throw Base::AbortException("User aborted");
        }
        // Do not repeat an operation that may have killed the child in FreeCAD.
        throw Base::CADKernelError(error.what());
    }
}

inline BooleanOp booleanOp(const char* code)
{
    if (std::strcmp(code, Part::OpCodes::Cut) == 0) {
        return BooleanOp::Cut;
    }
    if (std::strcmp(code, Part::OpCodes::Fuse) == 0) {
        return BooleanOp::Fuse;
    }
    if (std::strcmp(code, Part::OpCodes::Common) == 0) {
        return BooleanOp::Common;
    }
    if (std::strcmp(code, Part::OpCodes::Section) == 0) {
        return BooleanOp::Section;
    }
    throw Base::CADKernelError("Unknown boolean operation");
}

// Like dressUp, for two or more operands. Return the reply for callers that need its history.
inline Result boolean(
    Part::TopoShape& result,
    std::vector<Part::TopoShape>& inputs,
    BooleanOp operation,
    double fuzzy,
    bool approximation,
    const char* caller,
    const char* op,
    Part::ElementMapPolicy policy = Part::ElementMapPolicy::Propagate
)
{
    Shapes operands;
    operands.reserve(inputs.size());
    for (const auto& input : inputs) {
        operands.push_back(input.getShape());
    }
    try {
        const auto client = applicationClient();
        auto reply = client.booleanOperation(operands, operation, fuzzy, approximation);
        TopoDS_Iterator it(reply.source);
        for (auto& input : inputs) {
            require(it.More() && input.shapeType() == it.Value().ShapeType());
            input.setShape(it.Value(), /*resetElementMap=*/false);
            it.Next();
        }
        require(!it.More());
        const HistoryMapper history(reply.history);
        Part::TopoShape candidate(result.Tag, result.Hasher);
        candidate.makeShapeWithElementMap(reply.shape, history, inputs, op, policy);
        Base::Console().log("OCCT worker: {} reply received\n", caller);
        client.checkCancellation();
        result = candidate;
        return reply;
    }
    catch (const Error& error) {
        if (error.code == Failure::Cancelled) {
            throw Base::AbortException("User aborted");
        }
        throw Base::CADKernelError(error.what());
    }
}

}  // namespace OcctWorker
