// SPDX-License-Identifier: LGPL-2.1-or-later
// FreeCADCmd test module only. Scope the sequencer to one feature recompute.
#include <Python.h>
#include <Base/Console.h>
#include <Base/Sequencer.h>
#include <memory>

namespace
{
class CancelSequence final: public Base::SequencerBase, public Base::ILogger
{
public:
    explicit CancelSequence(bool afterReply)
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
            && message.find(" reply received") != std::string::npos) {
            received = true;
            tryToCancel();
        }
    }

    bool received = false;

private:
    std::unique_ptr<Base::SequencerLauncher> launcher;
};

PyObject* cancelRecompute(PyObject*, PyObject* args)
{
    PyObject* feature;
    int afterReply;
    if (!PyArg_ParseTuple(args, "Op", &feature, &afterReply)) {
        return nullptr;
    }
    CancelSequence sequence(afterReply);
    auto* result = PyObject_CallMethod(feature, "recompute", nullptr);
    if (!result) {
        return nullptr;
    }
    Py_DECREF(result);
    return PyBool_FromLong(sequence.received);
}

PyMethodDef methods[] = {
    {"cancelRecompute", cancelRecompute, METH_VARARGS, "Cancel before dispatch or on receipt."},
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
