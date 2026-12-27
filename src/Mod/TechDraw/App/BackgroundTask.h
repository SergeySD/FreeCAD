// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <exception>
#include <string>
#include <utility>
#include <QFuture>
#include <QtConcurrentRun>
#include <Standard_Failure.hxx>
#include <Base/Console.h>
#include <Base/Exception.h>

namespace TechDraw
{
// QFuture rethrows the error of a task in waitForFinished(). The views call that in their
// destructors, where an exception ends FreeCAD.
template<class Task>
QFuture<bool> runInBackground(Task task, std::string view)
{
    return QtConcurrent::run([task = std::move(task), view = std::move(view)] {
        try {
            task();
            return true;
        }
        catch (const Base::Exception& e) {
            Base::Console().error("{}: {}\n", view, e.what());
        }
        catch (const Standard_Failure& e) {
            Base::Console().error("{}: {}\n", view, e.GetMessageString());
        }
        catch (const std::exception& e) {
            Base::Console().error("{}: {}\n", view, e.what());
        }
        catch (...) {
            Base::Console().error("{}: unknown background error\n", view);
        }
        return false;
    });
}
}  // namespace TechDraw
