// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Protocol.h"

#include <functional>
#include <memory>
#include <sstream>
#include <BinXCAFDrivers_DocumentStorageDriver.hxx>
#include <Standard_Failure.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <Mod/Import/App/DocumentReader.h>

namespace OcctWorker
{
std::string writeDocument(const Part::DocumentFile& file, const std::function<void()>& configure)
{
    const auto application = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) document;
    application->NewDocument(TCollection_ExtendedString("MDTV-CAF"), document);
    // A reused process must not keep the document.
    const std::shared_ptr<void> close(nullptr, [&](void*) { application->Close(document); });
    XCAFDoc_ShapeTool::SetAutoNaming(file.autoNaming);
    if (!Import::readFile(file, document, {}, configure)) {
        return {};
    }
    // The format needs a stream with positions, so check the size afterwards.
    std::ostringstream out;
    const Handle(BinXCAFDrivers_DocumentStorageDriver) driver = new BinXCAFDrivers_DocumentStorageDriver;
    driver->Write(document, out);
    if (!out || driver->IsError()) {
        throw Standard_Failure("Cannot store the document of the file");
    }
    return std::move(out).str();
}
}  // namespace OcctWorker
