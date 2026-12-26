// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <chrono>
#include <future>
#include <memory>
#include <mutex>
#include <vector>
#include <QProcess>
#include <QThread>

namespace OcctWorker::detail
{
// Retain asynchronous jobs until complete, including at module unload.
// Neither the caller nor the adopted worker thread needs a Qt event loop.
template<class Launch>
void reapWith(std::unique_ptr<QProcess> process, Launch launch)
{
    static std::mutex mutex;
    static std::vector<std::future<void>> jobs;
    try {
        std::promise<std::unique_ptr<QProcess>> transfer;
        std::lock_guard lock(mutex);
        std::erase_if(jobs, [](const auto& job) {
            return job.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
        });
        jobs.reserve(jobs.size() + 1);
        jobs.push_back(launch([pending = transfer.get_future()]() mutable {
            if (auto child = pending.get()) {
                // Qt permits pulling a parentless object with no thread affinity.
                child->moveToThread(QThread::currentThread());
                child->kill();
                child->waitForFinished(-1);
            }
        }));
        process->moveToThread(nullptr);
        if (!process->thread()) {
            transfer.set_value(std::move(process));
            return;
        }
        transfer.set_value(nullptr);
    }
    catch (const std::system_error&) {
        // Thread creation failed before ownership changed.
    }
    // Last resort if launch or the affinity change failed.
    process->kill();
    process->waitForFinished(-1);
}

inline void reapAsync(std::unique_ptr<QProcess> process)
{
    reapWith(std::move(process), [](auto task) {
        return std::async(std::launch::async, std::move(task));
    });
}
}  // namespace OcctWorker::detail
