// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

// Application side only. Never link the standalone worker to FreeCAD or Qt.
#include "Client.h"
#include <App/Application.h>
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

}  // namespace OcctWorker
