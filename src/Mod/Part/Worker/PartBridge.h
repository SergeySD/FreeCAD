// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Application side only. Never link the standalone worker to FreeCAD or Qt.
#include "Client.h"
#include <App/Application.h>
#include <Base/Console.h>
#include <Base/Exception.h>
#include <Base/Sequencer.h>
#include <Mod/Part/App/TopoShape.h>
#include <QDir>
#include <NCollection_IndexedMap.hxx>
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

}  // namespace OcctWorker
