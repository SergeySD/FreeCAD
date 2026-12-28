// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2021 Werner Mayer <wmayer[at]users.sourceforge.net>     *
 *                                                                         *
 *   This file is part of the FreeCAD CAx development system.              *
 *                                                                         *
 *   This library is free software; you can redistribute it and/or         *
 *   modify it under the terms of the GNU Library General Public           *
 *   License as published by the Free Software Foundation; either          *
 *   version 2 of the License, or (at your option) any later version.      *
 *                                                                         *
 *   This library  is distributed in the hope that it will be useful,      *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU Library General Public License for more details.                  *
 *                                                                         *
 *   You should have received a copy of the GNU Library General Public     *
 *   License along with this library; see the file COPYING.LIB. If not,    *
 *   write to the Free Software Foundation, Inc., 59 Temple Place,         *
 *   Suite 330, Boston, MA  02111-1307, USA                                *
 *                                                                         *
 ***************************************************************************/

#include <Mod/Part/PartGlobal.h>

#include <Base/PyWrapParseTupleAndKeywords.h>

#include "HLRBRep/HLRToShapePy.h"
#include "HLRBRep/HLRToShapePy.cpp"
#include "HLRBRep/HLRBRep_AlgoPy.h"
#include "TopoShapePy.h"


using namespace Part;

namespace
{
// The model is too large for the worker. The local object has the inputs, but no result.
void computeHere(HLRBRep_Algo& algo, const OcctRecorder& recorder)
{
    while (algo.NbShapes() > 0) {
        algo.Remove(1);
    }
    Occt::applyHiddenLines(algo, recorder.calls);
}
}  // namespace

bool HLRToShapePy::recording()
{
    return recorder && recorder->active();
}

std::optional<TopoDS_Shape> HLRToShapePy::output(int index, const TopoDS_Shape* shape)
{
    if (!recording()) {
        return {};
    }
    if (shape) {
        if (const auto reply = recorder->ask("outputOf", {*shape})) {
            return reply->shapes.at(index);
        }
    }
    else if (recorder->result || recorder->compute("outputs")) {
        return recorder->result->shapes.at(index);
    }
    computeHere(*algo, *recorder);
    return {};
}

PyObject* HLRToShapePy::PyMake(struct _typeobject*, PyObject*, PyObject*)
{
    // create a new instance of HLRBRep_AlgoPy
    return new HLRToShapePy(nullptr);
}

// constructor method
int HLRToShapePy::PyInit(PyObject* args, PyObject* /*kwds*/)
{
    PyObject* algo;
    if (!PyArg_ParseTuple(args, "O!", &Part::HLRBRep_AlgoPy::Type, &algo)) {
        return -1;
    }

    HLRBRep_AlgoPy* py = static_cast<HLRBRep_AlgoPy*>(algo);
    setTwinPointer(new HLRBRep_HLRToShape(py->handle()));
    this->algo = py->handle();
    recorder = py->recorder;

    return 0;
}

// returns a string which represents the object e.g. when printed in python
std::string HLRToShapePy::representation() const
{
    return {"<HLRBRep_HLRToShape object>"};
}

PyObject* HLRToShapePy::vCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(0, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->VCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(0);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->VCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::Rg1LineVCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(1, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->Rg1LineVCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(1);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->Rg1LineVCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::RgNLineVCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(2, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->RgNLineVCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(2);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->RgNLineVCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::outLineVCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(3, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->OutLineVCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(3);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->OutLineVCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::outLineVCompound3d(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }

    const auto remote = output(4);
    TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->OutLineVCompound3d();
    return new TopoShapePy(new TopoShape(result));
}

PyObject* HLRToShapePy::isoLineVCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(5, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->IsoLineVCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(5);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->IsoLineVCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::hCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(6, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->HCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(6);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->HCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::Rg1LineHCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(7, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->Rg1LineHCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(7);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->Rg1LineHCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::RgNLineHCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(8, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->RgNLineHCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(8);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->RgNLineHCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::outLineHCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(9, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->OutLineHCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(9);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->OutLineHCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::isoLineHCompound(PyObject* args)
{
    PyObject* shape = nullptr;
    if (!PyArg_ParseTuple(args, "|O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        const auto remote = output(10, &input);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->IsoLineHCompound(input);
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        const auto remote = output(10);
        TopoDS_Shape result = remote ? *remote : getHLRBRep_HLRToShapePtr()->IsoLineHCompound();
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::compoundOfEdges(PyObject* args, PyObject* kwds)
{
    int type;
    PyObject* visible = nullptr;
    PyObject* in3d = nullptr;
    PyObject* shape = nullptr;

    static const std::array<const char*, 5> keywords {"Type", "Visible", "In3D", "Shape", nullptr};
    if (!Base::Wrapped_ParseTupleAndKeywords(
            args,
            kwds,
            "iO!O!|O!",
            keywords,
            &type,
            &PyBool_Type,
            &visible,
            &PyBool_Type,
            &in3d,
            &Part::TopoShapePy::Type,
            &shape
        )) {
        return nullptr;
    }

    if (recording()) {
        std::vector<Occt::Arg> values {type, Base::asBoolean(visible), Base::asBoolean(in3d)};
        if (shape) {
            values.emplace_back(static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape());
        }
        if (const auto reply = recorder->ask("edges", std::move(values))) {
            return new TopoShapePy(new TopoShape(reply->shapes.at(0)));
        }
        computeHere(*algo, *recorder);
    }

    if (shape) {
        TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
        TopoDS_Shape result = getHLRBRep_HLRToShapePtr()->CompoundOfEdges(
            input,
            static_cast<HLRBRep_TypeOfResultingEdge>(type),
            Base::asBoolean(visible),
            Base::asBoolean(in3d)
        );
        return new TopoShapePy(new TopoShape(result));
    }
    else {
        TopoDS_Shape result = getHLRBRep_HLRToShapePtr()->CompoundOfEdges(
            static_cast<HLRBRep_TypeOfResultingEdge>(type),
            Base::asBoolean(visible),
            Base::asBoolean(in3d)
        );
        return new TopoShapePy(new TopoShape(result));
    }
}

PyObject* HLRToShapePy::getCustomAttributes(const char* /*attr*/) const
{
    return nullptr;
}

int HLRToShapePy::setCustomAttributes(const char* /*attr*/, PyObject* /*obj*/)
{
    return 0;
}
