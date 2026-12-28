// SPDX-License-Identifier: LGPL-2.1-or-later
#include "Geometry.h"

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <sys/resource.h>
#include <unistd.h>

namespace OcctWorker
{
std::string writeDocument(const Part::DocumentFile& file, const std::function<void()>& configure);
bool exportDocument(const std::string& bytes, const Part::DocumentTarget& target,
                    const std::function<void()>& configure);
}

namespace
{
bool belowMemoryLimit()
{
    // A high-water mark for recycling between calls, not an allocation limit.
    rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        return false;
    }
#ifdef __APPLE__
    return usage.ru_maxrss < 256L * 1024 * 1024;
#else
    return usage.ru_maxrss < 256L * 1024;
#endif
}

bool sendBytes(int output, std::string_view remaining)
{
    while (!remaining.empty()) {
        const auto n = write(output, remaining.data(), remaining.size());
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return false;
        }
        remaining.remove_prefix(n);
    }
    return true;
}
}

int main(int argc, char** argv)
{
    using namespace OcctWorker;
    const bool persistent = argc == 2 && std::string_view(argv[1]) == "--persistent";
    if (argc != 1 && !persistent) {
        return 1;
    }
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGALRM);
    if (std::signal(SIGALRM, SIG_DFL) == SIG_ERR
        || sigprocmask(SIG_UNBLOCK, &signals, nullptr) != 0) {
        return 1;
    }
    // Allow the background client's ten-minute deadline to expire before the watchdog.
    const unsigned watchdog = std::getenv("FCOW_LONG_REQUEST") ? 630 : 60;
    alarm(watchdog);

    // Keep library diagnostics out of the reply stream.
    const int output = dup(STDOUT_FILENO);
    if (output < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0) {
        return 1;
    }
    Part::Occt::documentReader = writeDocument;
    Part::Occt::documentWriter = exportDocument;
    try {
        for (unsigned count = 1; ; ++count) {
            if (count > 1) {
                if (std::cin.peek() == std::char_traits<char>::eof()) {
                    return std::cin.bad() ? 1 : 0;
                }
                alarm(watchdog);  // Independent watchdog for each computation.
            }
            std::uint64_t id = 0;
            bool success = false;
            {
                std::string bytes;
                try {
                    auto reply = execute(read(std::cin, Kind::Request, id, persistent));
                    bytes = encode(reply, Kind::Reply);
                    success = reply.metadata.at("status") == "OK";
                }
                catch (const Error& error) {
                    bytes = encode(failure(id, error.code), Kind::Reply);
                }
                if (!sendBytes(output, bytes)) {
                    return 1;
                }
            }
            if (!persistent) {
                return 0;
            }
            // Commit only after request-local objects have been destroyed.
            const bool reuse = success && count < maxRequests && belowMemoryLimit();
            if (!sendBytes(output, reuse ? "R" : "D")) {
                return 1;
            }
            if (!reuse) {
                return 0;
            }
            alarm(35);  // Client expires its idle slot earlier.
        }
    }
    catch (...) {
        return 1;
    }
}
