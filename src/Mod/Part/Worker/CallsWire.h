// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include "Protocol.h"

#include <vector>
#include <TopoDS_Shape.hxx>
#include <Mod/Part/App/OcctCalls.h>

namespace OcctWorker
{
using Shapes = std::vector<TopoDS_Shape>;

// The recorded calls of one algorithm as metadata. The shapes go into the geometry block.
Json encodeCalls(const std::string& algorithm, const Part::Occt::Calls& calls, Shapes& shapes);
// Worker side: run the calls and add their values to the reply. The document is that of the request,
// and then that of the reply.
Shapes runCalls(const Json& data, const Shapes& shapes, Json& reply, std::string& document);
Part::Occt::Reply decodeCalls(const Json& data, Shapes shapes);
}  // namespace OcctWorker
