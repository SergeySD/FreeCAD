// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <cerrno>
#include <chrono>
#include <csignal>
#include <thread>
#include <unistd.h>

namespace OcctWorker::Test
{
// Exchange latency and asynchronous cleanup have separate bounds.
inline bool waitForExit(pid_t pid)
{
    using namespace std::chrono_literals;
    if (pid <= 0) {
        return false;
    }
    const auto end = std::chrono::steady_clock::now() + 2s;
    do {
        if (kill(pid, 0) == -1 && errno == ESRCH) {
            return true;
        }
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() < end);
    return false;
}
}
