// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <functional>
#include <string>
#include <Message_ProgressRange.hxx>
#include <TDocStd_Document.hxx>
#include <Mod/Part/App/OcctCalls.h>

/// The readers and writers of documents. Only OCCT code, because the OCCT worker compiles it too.
namespace Import
{
/// Call configure after the start of the readers. Return false if OCCT cannot read the file.
bool readFile(
    const Part::DocumentFile& file,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress = {},
    const std::function<void()>& configure = {}
);
/// Call configure after the start of the writers. Return false if OCCT cannot write the file.
bool writeFile(
    const Part::DocumentTarget& target,
    const Handle(TDocStd_Document) & document,
    const std::function<void()>& configure = {}
);
/// The bytes of a document in the binary format of OCCT, with the meshes for a writer.
std::string storeDocument(const Handle(TDocStd_Document) & document, bool meshes = false);
/// The reverse of storeDocument(). Return false if the bytes are not a document.
bool loadDocument(
    const std::string& bytes,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress = {}
);
}  // namespace Import
