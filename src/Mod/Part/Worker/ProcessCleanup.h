// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <memory>
#include <QProcess>
#include <QThread>

namespace OcctWorker::detail
{
// Internal handoff, also exercised directly when a normal kill is too fast
// to trigger the fallback deterministically.
inline void reapAsync(std::unique_ptr<QProcess> process)
{
    // Destroying a running QProcess waits for exit. Keep the object and its
    // final wait on the same background thread, without any caller callbacks.
    auto* reaper = QThread::create([child = process.get()] {
        std::unique_ptr<QProcess> owner(child);
        child->kill();
        child->waitForFinished(-1);
    });
    QObject::connect(reaper, &QThread::finished, reaper, &QObject::deleteLater);
    process->moveToThread(reaper);
    process.release();
    reaper->start();
}
}  // namespace OcctWorker::detail
