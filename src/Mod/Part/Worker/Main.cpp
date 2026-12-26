// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Geometry.h"

#include <cerrno>
#include <csignal>
#include <iostream>
#include <unistd.h>

int main()
{
    using namespace OcctWorker;
    // Independent upper bound if the parent disappears during a kernel call.
    // An embedding application can ignore or block SIGALRM before exec.
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGALRM);
    if (std::signal(SIGALRM, SIG_DFL) == SIG_ERR
        || sigprocmask(SIG_UNBLOCK, &signals, nullptr) != 0) {
        return 1;
    }
    alarm(60);

    // Reserve the original pipe for frames. Libraries may write diagnostics
    // through either std::cout or printf, including on a successful operation.
    const int output = dup(STDOUT_FILENO);
    if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        return 1;
    }
    std::uint64_t id = 0;
    try {
        std::string bytes;
        try {
            bytes = encode(execute(read(std::cin, Kind::Request, id)), Kind::Reply);
        }
        catch (const Error& error) {
            bytes = encode(failure(id, error.code), Kind::Reply);
        }
        std::string_view remaining(bytes);
        while (!remaining.empty()) {
            const auto n = write(output, remaining.data(), remaining.size());
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n <= 0) {
                return 1;
            }
            remaining.remove_prefix(n);
        }
        return 0;
    }
    catch (...) {
        return 1;
    }
}
