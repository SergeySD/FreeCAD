// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <functional>
#include <BOPAlgo_Operation.hxx>
#include <Standard_Failure.hxx>
#include <TopTools_ListOfShape.hxx>
#include <TopoDS_Shape.hxx>
#include <Base/Exception.h>
#include <Mod/Part/PartGlobal.h>

namespace Part
{
/// The worker itself failed, not the model. Do not try again with other parameters.
class PartExport OcctWorkerError: public Base::CADKernelError
{
public:
    using CADKernelError::CADKernelError;
};

/// Update an object at once after a change of a property, which must not throw for a failed worker.
/// The object stays touched, so the next document recompute reports the failure.
PartExport void updateNow(const std::function<void()>& recompute);

/// The user cancelled a request of the worker. A new catch of this type leaves local runs unchanged.
class PartExport OcctWorkerAborted: public Base::AbortException
{
public:
    using AbortException::AbortException;
};

/// The same for callers that handle OCCT failures. A cancelled operation is one too.
class PartExport OcctWorkerFailure: public Standard_Failure
{
public:
    using Standard_Failure::Standard_Failure;
};

/// Build a Boolean operation without history in the OCCT worker. A null result is a modelling error.
/// Return false if the caller must build it: the policy, the inputs or the size exclude the worker.
bool isolatedBoolean(
    const TopTools_ListOfShape& arguments,
    const TopTools_ListOfShape& tools,
    BOPAlgo_Operation operation,
    double fuzzy,
    bool approximation,
    TopoDS_Shape& result
);
}  // namespace Part
