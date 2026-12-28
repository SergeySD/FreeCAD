// SPDX-License-Identifier: LGPL-2.1-or-later
// FreeCADCmd test module only. Scope the sequencer to one feature recompute.
#include <Python.h>
#include <Base/Console.h>
#include <Base/Sequencer.h>
#include <memory>
#include <string>

namespace
{
class CancelSequence final: public Base::SequencerBase, public Base::ILogger
{
public:
    CancelSequence(bool afterReply, const std::string& operation)
        : reply(operation + " reply received")
    {
        Base::Console().attachObserver(this);
        // As in a document recompute, nested progress must not reset the cancel request.
        launcher = std::make_unique<Base::SequencerLauncher>("Cancel", 1);
        if (!afterReply) {
            tryToCancel();
        }
    }

    ~CancelSequence() override
    {
        launcher.reset();
        Base::Console().detachObserver(this);
    }

    void sendLog(const std::string&, const std::string& message, Base::LogStyle,
                 Base::IntendedRecipient, Base::ContentType) override
    {
        if (message.find("OCCT worker: ") != std::string::npos
            && message.find(reply) != std::string::npos) {
            received = true;
            tryToCancel();
        }
    }

    bool received = false;

private:
    std::string reply;
    std::unique_ptr<Base::SequencerLauncher> launcher;
};

PyObject* cancelRecompute(PyObject*, PyObject* args)
{
    PyObject* feature;
    int afterReply;
    const char* operation = "";
    if (!PyArg_ParseTuple(args, "Op|s", &feature, &afterReply, &operation)) {
        return nullptr;
    }
    CancelSequence sequence(afterReply, operation);
    auto* result = PyObject_CallMethod(feature, "recompute", nullptr);
    if (!result) {
        return nullptr;
    }
    Py_DECREF(result);
    return PyBool_FromLong(sequence.received);
}

PyMethodDef methods[] = {
    {"cancelRecompute", cancelRecompute, METH_VARARGS, "Cancel before dispatch or on receipt (of the named operation)."},
    {nullptr, nullptr, 0, nullptr}
};
PyModuleDef module = {
    PyModuleDef_HEAD_INIT, "OcctWorkerCancel", nullptr, -1, methods, nullptr, nullptr, nullptr, nullptr
};
}  // namespace

PyMODINIT_FUNC PyInit_OcctWorkerCancel()
{
    return PyModule_Create(&module);
}
