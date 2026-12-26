// SPDX-License-Identifier: LGPL-2.1-or-later
// Test executable only. No failure injection switches in the deployed worker.
#include "Geometry.h"

#include <csignal>
#include <iostream>
#include <unistd.h>

int main()
{
    using namespace OcctWorker;
    alarm(10);
    std::uint64_t id = 0;
    auto input = read(std::cin, Kind::Request, id);
    const auto mode = input.metadata.at("test").get<std::string>();
    if (mode == "hang") {
        sleep(8);
        return 1;
    }
    if (mode == "crash") {
        std::raise(SIGSEGV);
    }
    if (mode == "stderr") {
        std::cerr << std::string(1024 * 1024, 'x') << std::flush;
    }
    auto reply = execute(input);
    if (mode == "wrong-id") {
        ++reply.id;
    }
    if (mode == "bad-history") {
        reply.metadata["history"][0]["source"] = 0;
    }
    auto bytes = encode(reply, Kind::Reply);
    if (mode == "truncated") {
        bytes.pop_back();
    }
    if (mode == "trailing") {
        bytes.push_back('!');
    }
    if (mode == "limit") {
        bytes[27] = 1;
    }
    std::cout.write(bytes.data(), bytes.size()).flush();
    if (mode == "late-crash") {
        std::raise(SIGBUS);
    }
    return 0;
}
