// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <functional>
#include <Message_ProgressRange.hxx>
#include <TDocStd_Document.hxx>
#include <Mod/Part/App/OcctCalls.h>

/// Only OCCT code, because the OCCT worker compiles it too.
namespace Import
{
/// Call configure after the start of the readers. Return false if OCCT cannot read the file.
bool readFile(
    const Part::DocumentFile& file,
    const Handle(TDocStd_Document) & document,
    const Message_ProgressRange& progress = {},
    const std::function<void()>& configure = {}
);
}  // namespace Import
