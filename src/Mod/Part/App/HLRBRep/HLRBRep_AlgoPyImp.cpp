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

#include <algorithm>
#include <limits>

#include <gp_Ax2.hxx>
#include <gp_Pnt.hxx>
#include <HLRAlgo_Projector.hxx>
#include <Standard_OutOfRange.hxx>

#include <boost/math/special_functions/fpclassify.hpp>

#include <Base/GeometryPyCXX.h>
#include <Base/PyWrapParseTupleAndKeywords.h>
#include <Base/VectorPy.h>

#include "HLRBRep/HLRBRep_AlgoPy.h"
#include "HLRBRep/HLRBRep_AlgoPy.cpp"
#include "TopoShapePy.h"
#include "Tools.h"


using namespace Part;

namespace
{
// The computation starts with the first output. False means that the caller must also compute here.
// OCCT checks the indices of the shapes only between an update and the next change of the shapes.
bool record(OcctRecorder& recorder, const char* name, std::vector<Occt::Arg> args, int shapes = -1)
{
    const auto last = std::find_if(recorder.calls.rbegin(), recorder.calls.rend(), [](const auto& call) {
        return call.name == "update" || call.name == "add" || call.name == "remove";
    });
    if (shapes >= 0 && last != recorder.calls.rend() && last->name == "update") {
        const std::string text = name;
        const bool zeroIsAll = text != "selectEdge" && text != "selectFace";
        for (const auto& arg : args) {
            const int index = std::get<int>(arg);
            if (index < 1 && zeroIsAll) {
                break;
            }
            if (index < 1 || index > shapes) {
                throw Standard_OutOfRange((text + ": unknown shape").c_str());
            }
        }
    }
    recorder.add(name, std::move(args));
    recorder.result.reset();
    return recorder.active();
}
}  // namespace

PyObject* HLRBRep_AlgoPy::PyMake(struct _typeobject*, PyObject*, PyObject*)
{
    // create a new instance of HLRBRep_AlgoPy
    return new HLRBRep_AlgoPy(nullptr);
}

// constructor method
int HLRBRep_AlgoPy::PyInit(PyObject* /*args*/, PyObject* /*kwds*/)
{
    // The lifetime of the HLRBRep_Algo is controlled by the hAlgo handle
    HLRBRep_Algo* algo = new HLRBRep_Algo();
    hAlgo = algo;
    setTwinPointer(algo);
    recorder = std::make_shared<OcctRecorder>("hiddenLines");
    return 0;
}

// returns a string which represents the object e.g. when printed in python
std::string HLRBRep_AlgoPy::representation() const
{
    return {"<HLRBRep_Algo object>"};
}

PyObject* HLRBRep_AlgoPy::add(PyObject* args)
{
    PyObject* shape;
    int nbIso = 0;
    if (!PyArg_ParseTuple(args, "O!|i", &Part::TopoShapePy::Type, &shape, &nbIso)) {
        return nullptr;
    }

    TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
    getHLRBRep_AlgoPtr()->Add(input, nbIso);
    record(*recorder, "add", {input, nbIso});
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::remove(PyObject* args)
{
    int index;
    if (!PyArg_ParseTuple(args, "i", &index)) {
        return nullptr;
    }

    getHLRBRep_AlgoPtr()->Remove(index);
    record(*recorder, "remove", {index});
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::index(PyObject* args)
{
    PyObject* shape;
    if (!PyArg_ParseTuple(args, "O!", &Part::TopoShapePy::Type, &shape)) {
        return nullptr;
    }

    TopoDS_Shape input = static_cast<TopoShapePy*>(shape)->getTopoShapePtr()->getShape();
    int value = getHLRBRep_AlgoPtr()->Index(input);
    return Py_BuildValue("i", value);
}

PyObject* HLRBRep_AlgoPy::outLinedShapeNullify(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    if (record(*recorder, "nullify", {})) {
        Py_Return;
    }

    getHLRBRep_AlgoPtr()->OutLinedShapeNullify();
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::setProjector(PyObject* args, PyObject* kwds)
{
    PyObject* ps = nullptr;
    PyObject* zd = nullptr;
    PyObject* xd = nullptr;
    double focus = std::numeric_limits<double>::quiet_NaN();

    static const std::array<const char*, 5> kwlist {"Origin", "ZDir", "XDir", "focus", nullptr};
    if (Base::Wrapped_ParseTupleAndKeywords(
            args,
            kwds,
            "|O!O!O!d",
            kwlist,
            &Base::VectorPy::Type,
            &ps,
            &Base::VectorPy::Type,
            &zd,
            &Base::VectorPy::Type,
            &xd,
            &focus
        )) {
        std::vector<Occt::Arg> vectors;
        if (ps && zd) {
            for (PyObject* object : {ps, zd, xd}) {
                if (object) {
                    const auto v = Py::Vector(object, false).toVector();
                    vectors.emplace_back(Occt::Triple {v.x, v.y, v.z});
                }
            }
        }
        const gp_Ax2 ax2 = Occt::projectorAxes(vectors);

        if (boost::math::isnan(focus)) {
            getHLRBRep_AlgoPtr()->Projector(HLRAlgo_Projector(ax2));
            record(*recorder, "projector", vectors);
        }
        else {
            getHLRBRep_AlgoPtr()->Projector(HLRAlgo_Projector(ax2, focus));
            vectors.insert(vectors.begin(), focus);
            record(*recorder, "perspective", vectors);
        }
        Py_Return;
    }

    return nullptr;
}

PyObject* HLRBRep_AlgoPy::nbShapes(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }

    int num = getHLRBRep_AlgoPtr()->NbShapes();
    return Py_BuildValue("i", num);
}

PyObject* HLRBRep_AlgoPy::showAll(PyObject* args)
{
    int i = -1;
    if (!PyArg_ParseTuple(args, "|i", &i)) {
        return nullptr;
    }
    if (record(*recorder, "showAll", {i}, getHLRBRep_AlgoPtr()->NbShapes())) {
        Py_Return;
    }

    if (i < 1) {
        getHLRBRep_AlgoPtr()->ShowAll();
    }
    else {
        getHLRBRep_AlgoPtr()->ShowAll(i);
    }
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::hide(PyObject* args)
{
    int i = -1, j = -1;
    if (!PyArg_ParseTuple(args, "|ii", &i, &j)) {
        return nullptr;
    }
    if (record(*recorder, "hide", {i, j}, getHLRBRep_AlgoPtr()->NbShapes())) {
        Py_Return;
    }

    if (i < 1) {
        getHLRBRep_AlgoPtr()->Hide();
    }
    else if (j < 1) {
        getHLRBRep_AlgoPtr()->Hide(i);
    }
    else {
        getHLRBRep_AlgoPtr()->Hide(i, j);
    }
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::hideAll(PyObject* args)
{
    int i = -1;
    if (!PyArg_ParseTuple(args, "|i", &i)) {
        return nullptr;
    }
    if (record(*recorder, "hideAll", {i}, getHLRBRep_AlgoPtr()->NbShapes())) {
        Py_Return;
    }

    if (i < 1) {
        getHLRBRep_AlgoPtr()->HideAll();
    }
    else {
        getHLRBRep_AlgoPtr()->HideAll(i);
    }
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::partialHide(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    if (record(*recorder, "partialHide", {})) {
        Py_Return;
    }

    getHLRBRep_AlgoPtr()->PartialHide();
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::select(PyObject* args)
{
    int i = -1;
    if (!PyArg_ParseTuple(args, "|i", &i)) {
        return nullptr;
    }
    if (record(*recorder, "select", {i}, getHLRBRep_AlgoPtr()->NbShapes())) {
        Py_Return;
    }

    if (i < 1) {
        getHLRBRep_AlgoPtr()->Select();
    }
    else {
        getHLRBRep_AlgoPtr()->Select(i);
    }
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::selectEdge(PyObject* args)
{
    int index;
    if (!PyArg_ParseTuple(args, "i", &index)) {
        return nullptr;
    }
    if (record(*recorder, "selectEdge", {index}, getHLRBRep_AlgoPtr()->NbShapes())) {
        Py_Return;
    }

    getHLRBRep_AlgoPtr()->SelectEdge(index);
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::selectFace(PyObject* args)
{
    int index;
    if (!PyArg_ParseTuple(args, "i", &index)) {
        return nullptr;
    }
    if (record(*recorder, "selectFace", {index}, getHLRBRep_AlgoPtr()->NbShapes())) {
        Py_Return;
    }

    getHLRBRep_AlgoPtr()->SelectFace(index);
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::initEdgeStatus(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    if (record(*recorder, "initEdgeStatus", {})) {
        Py_Return;
    }

    getHLRBRep_AlgoPtr()->InitEdgeStatus();
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::update(PyObject* args)
{
    if (!PyArg_ParseTuple(args, "")) {
        return nullptr;
    }
    if (record(*recorder, "update", {})) {
        Py_Return;
    }

    getHLRBRep_AlgoPtr()->Update();
    Py_Return;
}

PyObject* HLRBRep_AlgoPy::getCustomAttributes(const char* /*attr*/) const
{
    return nullptr;
}

int HLRBRep_AlgoPy::setCustomAttributes(const char* /*attr*/, PyObject* /*obj*/)
{
    return 0;
}
