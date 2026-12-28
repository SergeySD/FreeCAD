// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Protocol.h"

#include <functional>
#include <memory>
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
    return Import::storeDocument(document);
}

bool exportDocument(
    const std::string& bytes,
    const Part::DocumentTarget& target,
    const std::function<void()>& configure
)
{
    const auto application = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) document;
    application->NewDocument(TCollection_ExtendedString("MDTV-CAF"), document);
    const std::shared_ptr<void> close(nullptr, [&](void*) { application->Close(document); });
    if (!Import::loadDocument(bytes, document)) {
        throw Error(Failure::Invalid, "Malformed document");
    }
    return Import::writeFile(target, document, configure);
}
}  // namespace OcctWorker
