// SPDX-License-Identifier: LGPL-2.1-or-later

/***************************************************************************
 *   Copyright (c) 2016 Victor Titov (DeepSOIC) <vv.titov@gmail.com>       *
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

#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakeWire.hxx>
#include <TopExp.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <TopoDS.hxx>
#include <TopoDS_Builder.hxx>
#include <TopoDS_Iterator.hxx>
#include <QtGlobal>


#include <memory>

#include <Standard_DomainError.hxx>
#include <Standard_ProgramError.hxx>

#include "FaceMaker.h"
#include "FaceMakerBuildFace.h"
#include "FaceMakerBullseye.h"
#include "FaceMakerCheese.h"
#include "FaceMakerUnified.h"
#include <App/MappedElement.h>
#include "SurfaceAlgoImpl.h"
#include "SurfaceMapper.h"
#include "TopoShape.h"
#include "TopoShapeOpCode.h"


TYPESYSTEM_SOURCE_ABSTRACT(Part::FaceMaker, Base::BaseClass)
TYPESYSTEM_SOURCE_ABSTRACT(Part::FaceMakerPublic, Part::FaceMaker)

void Part::FaceMaker::addWire(const TopoDS_Wire& w)
{
    this->addShape(w);
}

void Part::FaceMaker::addShape(const TopoDS_Shape& sh)
{
    addTopoShape(sh);
}

void Part::FaceMaker::addTopoShape(const TopoShape& shape)
{
    const TopoDS_Shape& sh = shape.getShape();
    if (sh.IsNull()) {
        throw Base::ValueError("Input shape is null.");
    }
    switch (sh.ShapeType()) {
        case TopAbs_COMPOUND:
            this->myCompounds.push_back(TopoDS::Compound(sh));
            break;
        case TopAbs_WIRE:
            this->myWires.push_back(TopoDS::Wire(sh));
            this->myTopoWires.push_back(shape);
            break;
        case TopAbs_EDGE:
            this->myWires.push_back(BRepBuilderAPI_MakeWire(TopoDS::Edge(sh)).Wire());
            this->myTopoWires.push_back(shape);
            this->myTopoWires.back().setShape(this->myWires.back(), false);
            break;
        case TopAbs_FACE:
            this->myInputFaces.push_back(sh);
            break;
        case TopAbs_VERTEX:
            // This is a special case, since this is generally a stand-alone point in a sketch.  We
            // need to ignore it rather than throw an error
            break;
        default:
            throw Base::TypeError(
                tr("Shape must be a wire, edge or compound. Something else was supplied.").toStdString()
            );
            break;
    }
    this->mySourceShapes.push_back(shape);
}

void Part::FaceMaker::useCompound(const TopoDS_Compound& comp)
{
    TopoDS_Iterator it(comp);
    for (; it.More(); it.Next()) {
        this->addShape(it.Value());
    }
}

void Part::FaceMaker::useTopoCompound(const TopoShape& comp)
{
    for (auto& s : comp.getSubTopoShapes()) {
        this->addTopoShape(s);
    }
}

const TopoDS_Face& Part::FaceMaker::Face()
{
    return TopoDS::Face(TopoFace().getShape());
}

const Part::TopoShape& Part::FaceMaker::TopoFace() const
{
    if (this->myTopoShape.isNull()) {
        throw NullShapeException("Part::FaceMaker: result shape is null.");
    }
    if (this->myTopoShape.getShape().ShapeType() != TopAbs_FACE) {
        throw Base::TypeError("Part::FaceMaker: return shape is not a single face.");
    }
    return this->myTopoShape;
}

const Part::TopoShape& Part::FaceMaker::getTopoShape() const
{
    if (this->myTopoShape.isNull()) {
        throw NullShapeException("Part::FaceMaker: result shape is null.");
    }
    return this->myTopoShape;
}

namespace
{
// Subclasses of other modules can have their own algorithm, so accept only the exact types.
std::optional<Part::SurfaceOp> operationOf(const Base::Type& type)
{
    using Part::SurfaceOp;
    if (type == Part::FaceMakerSimple::getClassTypeId()) {
        return SurfaceOp::SimpleFaces;
    }
    if (type == Part::FaceMakerCheese::getClassTypeId()) {
        return SurfaceOp::CheeseFaces;
    }
    if (type == Part::FaceMakerBullseye::getClassTypeId()) {
        return SurfaceOp::BullseyeFaces;
    }
    if (type == Part::FaceMakerRing::getClassTypeId()) {
        return SurfaceOp::RingFaces;
    }
    if (type == Part::FaceMakerBuildFace::getClassTypeId()) {
        return SurfaceOp::BuildFaces;
    }
    if (type == Part::FaceMakerUnified::getClassTypeId()) {
        return SurfaceOp::UnifiedFaces;
    }
    return {};
}
}  // namespace

void Part::FaceMaker::expandCompounds(std::vector<FaceMaker*>& makers)
{
    this->myShapesToReturn = this->myInputFaces;
    this->myNested.clear();
    makers.push_back(this);
    for (const TopoDS_Compound& cmp : this->myCompounds) {
        auto& nested = this->myNested.emplace_back(ConstructFromType(this->getTypeId()));
        nested->useCompound(cmp);
        nested->expandCompounds(makers);
    }
}

void Part::FaceMaker::buildFaces(SurfaceOp op, const std::vector<FaceMaker*>& makers)
{
    auto& call = this->myCall;
    auto& reply = this->myReply;
    call = {op, shapesOf(this->mySourceShapes), {}, {}};
    for (const auto* maker : makers) {
        const auto& faces = maker->myInputFaces;
        const auto& wires = maker->myWires;
        call.shapes.insert(call.shapes.end(), faces.begin(), faces.end());
        call.shapes.insert(call.shapes.end(), wires.begin(), wires.end());
        call.integers.push_back(static_cast<int>(faces.size() + wires.size()));
    }
    if (this->myPlane) {
        Occt::writePlane(*this->myPlane, call.reals);
    }

    try {
        reply = surface(call, "face maker");
    }
    // Errors of derived types come from OCCT and keep their type.
    catch (const Standard_DomainError& e) {
        if (typeid(e) != typeid(Standard_DomainError)) {
            throw;
        }
        throw Base::ValueError(e.GetMessageString());
    }
    catch (const Standard_ProgramError& e) {
        if (typeid(e) != typeid(Standard_ProgramError)) {
            throw;
        }
        throw Base::RuntimeError(e.GetMessageString());
    }

    for (std::size_t i = 0; i < makers.size(); ++i) {
        auto& shapes = makers[i]->myShapesToReturn;
        shapes.erase(shapes.begin(), shapes.begin() + makers[i]->myInputFaces.size());
        shapes.insert(shapes.begin(), reply.results[i].begin(), reply.results[i].end());
    }
    if (op == SurfaceOp::RingFaces) {
        addJoinedHoles(reply, makers.size());
    }
    else {
        this->mySteps = std::move(reply.steps);
    }
    rebind(this->mySourceShapes, reply);
}

// Name the edges of joined holes, so that the faces around them get names too.
void Part::FaceMaker::addJoinedHoles(const SurfaceReply& reply, std::size_t next)
{
    if (reply.steps.empty()) {
        return;
    }
    const auto first = this->mySourceShapes.size() + this->myInputFaces.size();
    // The edges are in the copies of the reply, the names in the sources.
    const std::vector<TopoShape> copies(
        reply.shapes.begin() + first,
        reply.shapes.begin() + first + this->myTopoWires.size()
    );
    std::vector<TopoShape> holeEdges;
    for (const auto& step : reply.steps) {
        const auto& edges = reply.results[next++];
        const auto& finalEdges = reply.results[next++];
        const auto& wire = reply.results[next++].front();
        std::vector<TopoShape> sources;
        for (std::size_t i = 0; i < edges.size(); ++i) {
            if (finalEdges[i].IsNull()) {
                continue;
            }
            for (std::size_t j = 0; j < copies.size(); ++j) {
                if (const int index = copies[j].findShape(edges[i])) {
                    sources.push_back(this->myTopoWires[j].getSubTopoShape(TopAbs_EDGE, index));
                    sources.back().setShape(finalEdges[i], false);
                    break;
                }
            }
        }
        TopoShape hole;
        hole.makeShapeWithElementMap(step.shape, SurfaceMapper(step), sources, "");
        for (const auto& edge : TopoShape(wire).getSubShapes(TopAbs_EDGE)) {
            if (hole.findShape(edge) > 0) {
                continue;
            }
            for (const auto& shared : hole.findSubShapesWithSharedVertex(edge)) {
                holeEdges.push_back(shared);
            }
        }
    }
    this->myJoinedEdges = std::move(holeEdges);
}

#if OCC_VERSION_HEX >= 0x070600
void Part::FaceMaker::Build(const Message_ProgressRange&)
#else
void Part::FaceMaker::Build()
#endif
{
    this->NotDone();
    this->myGenerated.Clear();
    this->mySteps.clear();
    this->myJoinedEdges.clear();
    this->myCall = {};
    this->myReply = {};
    const auto sources = this->mySourceShapes;

    std::vector<FaceMaker*> makers;
    expandCompounds(makers);
    // Build the faces of all nested compounds at once, not one compound after the other.
    if (const auto op = operationOf(this->getTypeId())) {
        buildFaces(*op, makers);
    }
    else {
        for (auto* maker : makers) {
            maker->Build_Essence();  // adds stuff to myShapesToReturn
        }
        connectNested(makers);
    }
    this->mySourceShapes.insert(
        this->mySourceShapes.end(),
        this->myJoinedEdges.begin(),
        this->myJoinedEdges.end()
    );
    assemble();
    postBuild();
    restoreElements(this->myTopoShape, this->myCall, this->myReply);
    this->myShape = this->myTopoShape.getShape();
    this->mySourceShapes = sources;
}

// A maker of another module can inherit a built-in algorithm. Then each maker has its own copies.
void Part::FaceMaker::connectNested(const std::vector<FaceMaker*>& makers)
{
    TopTools_IndexedMapOfShape from, to;
    for (std::size_t i = 0; i < this->myReply.shapes.size(); ++i) {
        TopExp::MapShapes(this->myCall.shapes[i], from);
        TopExp::MapShapes(this->myReply.shapes[i], to);
    }
    for (auto* maker : makers) {
        if (maker == this || maker->myReply.shapes.empty()) {
            continue;
        }
        auto call = maker->myCall;
        for (auto& shape : call.shapes) {
            if (const int index = from.FindIndex(shape)) {
                shape = to(index).Oriented(shape.Orientation());
            }
        }
        for (auto& shape : maker->myShapesToReturn) {
            TopoShape result(shape);
            restoreElements(result, call, maker->myReply);
            shape = result.getShape();
        }
    }
}

void Part::FaceMaker::assemble()
{
    for (const auto& nested : this->myNested) {
        nested->assemble();
        const TopoDS_Shape& subfaces = nested->myShape;
        if (subfaces.IsNull()) {
            continue;
        }
        if (subfaces.ShapeType() == TopAbs_COMPOUND) {
            this->myShapesToReturn.push_back(subfaces);
        }
        else {
            // result is not a compound (probably, a face)... but we want to follow compounding
            // structure of input, so wrap it into compound.
            TopoDS_Builder builder;
            TopoDS_Compound cmp_res;
            builder.MakeCompound(cmp_res);
            builder.Add(cmp_res, subfaces);
            this->myShapesToReturn.push_back(cmp_res);
        }
    }

    if (this->myShapesToReturn.empty()) {
        // nothing to do, null shape will be returned.
        this->myShape = TopoDS_Shape();
    }
    else if (this->myShapesToReturn.size() == 1) {
        this->myShape = this->myShapesToReturn[0];
    }
    else {
        TopoDS_Builder builder;
        TopoDS_Compound cmp_res;
        builder.MakeCompound(cmp_res);
        for (TopoDS_Shape& sh : this->myShapesToReturn) {
            builder.Add(cmp_res, sh);
        }
        this->myShape = cmp_res;
    }
}

struct ElementName
{
    long tag;
    Data::MappedName name;
    Data::ElementIDRefs sids;

    ElementName(long t, const Data::MappedName& n, const Data::ElementIDRefs& sids)
        : tag(t)
        , name(n)
        , sids(sids)
    {}

    inline bool operator<(const ElementName& other) const
    {
        if (tag < other.tag) {
            return true;
        }
        if (tag > other.tag) {
            return false;
        }
        return Data::ElementNameComparator()(name, other.name);
    }
};

void Part::FaceMaker::postBuild()
{
    this->myTopoShape.setShape(this->myShape);
    if (this->MyElementMapPolicy == ElementMapPolicy::Drop) {
        this->myTopoShape.dropElementNaming();
        this->Done();
        return;
    }

    this->myTopoShape.Hasher = this->MyHasher;
    this->myTopoShape.mapSubElement(this->mySourceShapes);

    // Some makers (FaceMakerBuildFace) modify the source shapes by splitting edges apart,
    // so we need to run makeShapeWithElementMap for proper history tracking. If we don't,
    // the face mapper loop below will make unstable names. A maker can split in more steps, and
    // the names of the last step trace back through all of them to the source shapes.
    std::vector<TopoShape> splitShapes = mySourceShapes;
    for (const auto& step : mySteps) {
        TopoShape splitShape(myTopoShape.Tag);
        splitShape.makeShapeWithElementMap(step.shape, SurfaceMapper(step), splitShapes);
        splitShapes = {splitShape};
    }
    if (!mySteps.empty()) {
        myTopoShape.mapSubElement(splitShapes.front());
    }
    int index = 0;
    const char* op = this->MyOp;
    if (!op) {
        op = Part::OpCodes::Face;
    }
    const auto& faces = this->myTopoShape.getSubTopoShapes(TopAbs_FACE);
    std::set<Data::MappedName> namesUsed;
    // name the face using the edges of its outer wire
    for (auto& face : faces) {
        ++index;
        TopoShape wire = face.splitWires();
        wire.mapSubElement(face);
        std::set<ElementName> edgeNames;
        int count = wire.countSubShapes(TopAbs_EDGE);
        for (int index2 = 1; index2 <= count; ++index2) {
            Data::ElementIDRefs sids;
            Data::MappedName name
                = face.getMappedName(Data::IndexedName::fromConst("Edge", index2), false, &sids);
            if (!name) {
                continue;
            }
            edgeNames.emplace(wire.getElementHistory(name), name, sids);
        }
        if (edgeNames.empty()) {
            continue;
        }

        std::vector<Data::MappedName> names;
        Data::ElementIDRefs sids;
        // To avoid name collision, we keep track of any used names to make sure
        // to use at least 'minElementNames' number of unused element names to
        // generate the face name.
        int nameCount = 0;
        for (const auto& e : edgeNames) {
            names.push_back(e.name);
            sids += e.sids;
            if (namesUsed.insert(e.name).second) {
                if (++nameCount >= minElementNames) {
                    break;
                }
            }
        }
        this->myTopoShape.setElementComboName(
            Data::IndexedName::fromConst("Face", index),
            names,
            op,
            nullptr,
            &sids
        );
    }
    this->myTopoShape.initCache(true);
    this->Done();
}

std::unique_ptr<Part::FaceMaker> Part::FaceMaker::ConstructFromType(const char* className)
{
    Base::Type fmType = Base::Type::fromName(className);
    if (fmType.isBad()) {
        std::stringstream ss;
        ss << "Class '" << className << "' not found.";
        throw Base::TypeError(ss.str().c_str());
    }
    return Part::FaceMaker::ConstructFromType(fmType);
}

std::unique_ptr<Part::FaceMaker> Part::FaceMaker::ConstructFromType(Base::Type type)
{
    if (!type.isDerivedFrom(Part::FaceMaker::getClassTypeId())) {
        std::stringstream ss;
        ss << "Class '" << type.getName() << "' is not derived from Part::FaceMaker.";
        throw Base::TypeError(ss.str().c_str());
    }
    std::unique_ptr<FaceMaker> instance(static_cast<Part::FaceMaker*>(type.createInstance()));
    if (!instance) {
        std::stringstream ss;
        ss << "Cannot create FaceMaker from abstract type '" << type.getName() << "'";
        throw Base::TypeError(ss.str().c_str());
    }
    return instance;
}

void Part::FaceMaker::throwNotImplemented()
{
    throw Base::NotImplementedError("Not implemented yet...");
}


//----------------------------------------------------------------------------------------

TYPESYSTEM_SOURCE(Part::FaceMakerSimple, Part::FaceMakerPublic)


std::string Part::FaceMakerSimple::getUserFriendlyName() const
{
    return {tr("Simple").toStdString()};
}

std::string Part::FaceMakerSimple::getBriefExplanation() const
{
    return {tr("Makes separate plane face from every wire independently. No support for holes; "
               "wires can be on different planes.")
                .toStdString()};
}

void Part::FaceMakerSimple::Build_Essence()
{
    buildFaces(SurfaceOp::SimpleFaces, {this});
}
