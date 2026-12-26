// SPDX-License-Identifier: LGPL-2.1-or-later
// Use production Main.cpp and protocol. Only the kernel call is replaced.
#include "Geometry.h"

#include <iostream>
#include <unistd.h>

OcctWorker::Frame OcctWorker::execute(const Frame& input)
{
    require(input.metadata.at("operation") == "fillet" && !input.geometry.empty());
    std::cerr << getpid() << std::endl;
    for (;;) {
        pause();
    }
}
