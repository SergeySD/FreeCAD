// SPDX-License-Identifier: LGPL-2.1-or-later
// Test executable only. The real algorithms, but with a small limit or a fault by rule.
#include <iostream>
#include <string>
#include <unistd.h>
#include <Standard_Failure.hxx>
#include <Mod/Part/App/OcctRepair.h>
#include <Mod/Part/Worker/Geometry.h>
#include <Mod/Part/Worker/Protocol.h>

namespace
{
std::size_t testLimit = OcctWorker::maxMetadata;
bool constructionFails = false;
bool historyFails = false;
}  // namespace

namespace Part::Occt
{
class FaultyRefineMaker: public RefineMaker
{
public:
    explicit FaultyRefineMaker(const TopoDS_Shape& shape)
        : RefineMaker(shape)
    {
        if (constructionFails) {
            throw Standard_Failure("Test: refine failed");
        }
    }

    const TopTools_ListOfShape& Modified(const TopoDS_Shape& source) override
    {
        if (historyFails) {
            throw Standard_Failure("Test: history failed");
        }
        return RefineMaker::Modified(source);
    }
};
}  // namespace Part::Occt

// This copy replaces the one of the library, so the linker does not take that one.
#define maxMetadata (::testLimit)
#define RefineMaker FaultyRefineMaker
#include <Mod/Part/Worker/Geometry.cpp>
#undef RefineMaker
#undef maxMetadata

// Usage: RULE [OPERATION]
int main(int argc, char** argv)
{
    using namespace OcctWorker;
    if (argc < 2) {
        return 1;
    }
    alarm(20);
    // Keep library diagnostics out of the reply stream.
    const int output = dup(STDOUT_FILENO);
    if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        return 1;
    }
    const std::string rule = argv[1];
    std::uint64_t id = 0;
    const auto input = read(std::cin, Kind::Request, id, false);
    const auto operation = input.metadata.at("operation").get<std::string>();
    const bool selected = argc < 3 || operation == argv[2];
    Frame reply;
    if (rule == "limit" && selected) {
        reply = failure(id, Failure::Limit);
    }
    else if (rule == "model" && selected) {
        reply = failure(id, Failure::Model);
    }
    else if (rule == "tight") {
        // The smallest budget that holds the operation. Its refinement then has no room.
        testLimit = 0;
        do {
            testLimit += 500;
            reply = execute(input);
        } while (reply.metadata.at("status") == "LIMIT_EXCEEDED" && testLimit < maxMetadata);
    }
    else {
        constructionFails = rule == "refine";
        historyFails = rule == "history" && operation != "refine";
        reply = execute(input);
    }
    const auto bytes = encode(reply, Kind::Reply);
    std::string_view rest = bytes;
    while (!rest.empty()) {
        const auto count = write(output, rest.data(), rest.size());
        if (count <= 0) {
            return 1;
        }
        rest.remove_prefix(count);
    }
    return 0;
}
