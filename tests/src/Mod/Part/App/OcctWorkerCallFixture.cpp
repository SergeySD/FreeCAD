// SPDX-License-Identifier: LGPL-2.1-or-later
// Test executable only. The real worker, but it fails one kind of request.
#include "Geometry.h"

#include <csignal>
#include <iostream>
#include <string>
#include <string_view>
#include <unistd.h>

// Usage: crash|limit NAME [--persistent]. NAME is an operation, an algorithm or the last recorded call.
int main(int argc, char** argv)
{
    using namespace OcctWorker;
    if (argc < 3) {
        return 1;
    }
    alarm(30);
    // Keep library diagnostics out of the reply stream.
    const int output = dup(STDOUT_FILENO);
    if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        return 1;
    }
    const std::string_view rule = argv[1];
    const std::string name = argv[2];
    const bool persistent = argc > 3;
    std::uint64_t id = 0;
    const auto input = read(std::cin, Kind::Request, id, persistent);
    const auto& data = input.metadata;
    const bool selected = data.at("operation") == name || data.value("algorithm", "") == name
        || (data.contains("calls") && data.at("calls").back().at(0) == name);
    if (selected && rule == "crash") {
        std::raise(SIGSEGV);
    }
    auto bytes = encode(selected ? failure(id, Failure::Limit) : execute(input), Kind::Reply);
    if (persistent) {
        bytes += 'D';
    }
    for (std::string_view rest = bytes; !rest.empty();) {
        const auto count = write(output, rest.data(), rest.size());
        if (count <= 0) {
            return 1;
        }
        rest.remove_prefix(count);
    }
    return 0;
}
