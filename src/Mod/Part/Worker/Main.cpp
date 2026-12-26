// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Geometry.h"

#include <iostream>
#include <unistd.h>

int main()
{
    using namespace OcctWorker;
    // Independent upper bound if the parent disappears during a kernel call.
    alarm(60);
    std::uint64_t id = 0;
    try {
        std::string bytes;
        try {
            bytes = encode(execute(read(std::cin, Kind::Request, id)), Kind::Reply);
        }
        catch (const Error& error) {
            bytes = encode(failure(id, error.code), Kind::Reply);
        }
        std::cout.write(bytes.data(), bytes.size()).flush();
        return std::cout.good() ? 0 : 1;
    }
    catch (...) {
        return 1;
    }
}
