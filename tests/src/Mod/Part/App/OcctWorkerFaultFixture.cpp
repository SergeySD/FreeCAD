// SPDX-License-Identifier: LGPL-2.1-or-later
// Test executable only. No failure injection switches in the deployed worker.
#include "Geometry.h"

#include <BRepPrimAPI_MakeBox.hxx>
#include <TopExp_Explorer.hxx>
#include <string_view>
#include <csignal>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <unistd.h>

int main(int argc, char** argv)
{
    using namespace OcctWorker;
    alarm(10);
    if (argc == 2 && std::string_view(argv[1]) == "--request") {
        auto box = BRepPrimAPI_MakeBox(10, 10, 10).Shape();
        auto input = request(1, box, {TopExp_Explorer(box, TopAbs_EDGE).Current()}, {{1, 1}});
        std::cout << encode(input, Kind::Request);
        return 0;
    }
    // Fill the diagnostics pipe before consuming stdin. The duplex test also
    // sends a request larger than a pipe, so sequential I/O would deadlock.
    std::cerr << std::string(256 * 1024, 'd') << std::flush;
    std::uint64_t id = 0;
    const bool persistent = argc == 2 && std::string_view(argv[1]) == "--persistent";
    auto input = read(std::cin, Kind::Request, id, persistent);
    if (persistent && input.metadata.value("test", "") == "warm") {
        Frame ready {id, {{"status", "OK"}}, {}};
        std::cout << encode(ready, Kind::Reply) << 'R' << std::flush;
        input = read(std::cin, Kind::Request, id, true);
    }
    // The document test substitutes this executable for a single normal request.
    // Crash only after the entire frame has reached the child.
    if (!input.metadata.contains("test")) {
        std::raise(SIGSEGV);
        return 1;
    }
    const auto mode = input.metadata.at("test").get<std::string>();
    if (mode == "env") {
        const char* locale = std::getenv("LC_ALL");
        if (!locale || std::string(locale) != "C" || std::getenv("FCOW_TEST_MARKER")) {
            return 2;
        }
    }
    if (mode == "duplex") {
        input.metadata.erase("padding");
    }
    if (mode == "hang") {
        if (input.metadata.contains("ready")) {
            std::ofstream(input.metadata.at("ready").get<std::string>()) << getpid() << '\n';
        }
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
    if (mode == "wrong-id" || mode == "wrong-id-hold") {
        ++reply.id;
    }
    if (mode == "bad-history") {
        reply.metadata["history"][0]["source"] = 0;
    }
    auto bytes = encode(reply, Kind::Reply);
    if (mode == "wrong-id-hold" || mode == "late-overflow") {
        std::cout.write(bytes.data(), headerSize).flush();
        if (mode == "late-overflow") {
            usleep(100000);
            std::cout.write(bytes.data() + headerSize, bytes.size() - headerSize);
            std::cout << '!' << std::flush;
        }
        sleep(8);
        return 1;
    }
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
