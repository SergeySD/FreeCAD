# SPDX-License-Identifier: LGPL-2.1-or-later
"""Callers outside the Part features: file import, Python algorithm classes, TechDraw tools, Sketcher.

OcctWorkerIntegration.py runs this in each of its cases and supplies its helper functions.
"""
import contextlib
import hashlib
import io
import json
import os
import re
import shlex
import tempfile
import traceback
import zipfile
from pathlib import Path


def outline(shape):
    """The geometry without element names, because these results have none."""
    if shape.isNull():
        return "null"
    return [shape.ShapeType, shape.Orientation, len(shape.Solids), len(shape.Faces),
            [[edge.Length, edge.Orientation, *([*v.Point] for v in edge.Vertexes)] for edge in shape.Edges],
            [[face.Area, *face.CenterOfMass] for face in shape.Faces],
            sum(solid.Volume for solid in shape.Solids)]


def written(path):
    """The content of an exported file without its name and date."""
    if path.suffix in (".stl", ".gltf", ".bin"):
        return hashlib.sha256(path.read_bytes()).hexdigest()
    text = path.read_text(errors="replace")
    if path.suffix == ".igs":
        # The global section has the name and the date. The order of the names in a document is random.
        lines = [line for line in text.splitlines() if line[72:73] == "P"]
        return sorted(re.sub(r"(,\d+)*;.*", "", line) for line in lines)
    text = re.sub(r"FILE_NAME\(.*?\);", "", text, flags=re.S)
    # OCCT counts the products of a process.
    return re.sub(r"STEP translator [\d. ]+", "", text).splitlines()


def write_files(folder):
    """The run without the worker writes the files for the other cases."""
    import FreeCAD as App
    import Part

    solids = Part.Compound([Part.makeBox(10, 20, 30), Part.makeCylinder(4, 9, App.Vector(40, 0, 0))])
    names = {}
    for kind, call in (("step", solids.exportStep), ("iges", solids.exportIges),
                       ("brep", solids.exportBrep)):
        # The name also checks the text encoding of the request.
        names[kind] = str(folder / f"m\u00f6del \u6a21.{kind}")
        call(names[kind])
    names["json"] = str(folder / "inputs.json")
    Path(names["json"]).write_text(json.dumps(write_inputs()))
    return names


def write_inputs():
    """The shapes that need the worker themselves."""
    import FreeCAD as App
    import Part

    V = App.Vector
    rod = Part.makeCylinder(3, 8, V(5, 5, 12))
    return {name: shape.exportBrepToString() for name, shape in dict(
        box=Part.makeBox(10, 10, 10),
        rod=rod,
        crumb=Part.makeBox(1, 1, 1, V(30, 0, 0)),
        side=Part.makePlane(10, 10),
        shell=Part.makePolygon([V(0, 0, 0), V(5, 0, 0), V(10, 0, 0)]).extrude(V(0, 0, 10)),
        # The hole has the orientation of the outer wire.
        holed=Part.Face([Part.makePolygon([V(-s, -s, 0), V(s, -s, 0), V(s, s, 0), V(-s, s, 0), V(-s, -s, 0)])
                         for s in (3, 1)]),
        rings=Part.Compound([rod, rod.translated(V(20, 0, 0)), Part.makeTorus(5, 2), Part.makeCircle(4)]),
        crossed=Part.Compound([Part.makeBox(5, 5, 5), Part.makeBox(5, 5, 5, V(3, 3, 3))]),
        triangle=Part.Face(Part.makePolygon([V(3, 3, 10), V(6, 3, 10), V(6, 6, 10), V(3, 3, 10)])),
    ).items()}


def algorithms(files):
    """Each entry uses the worker on its own. Its inputs come from a file, so that they do not."""
    import FreeCAD as App
    import Part

    V = App.Vector
    inputs = {}
    for name, text in json.loads(Path(files["json"]).read_text()).items():
        inputs[name] = Part.Shape()
        inputs[name].importBrepFromString(text)
    box, rod, shell, triangle, crumb, side, crossed, holed, rings = (
        inputs[name] for name in ("box", "rod", "shell", "triangle", "crumb", "side", "crossed", "holed", "rings"))
    spine = Part.Wire([Part.makeLine((0, 0, 0), (0, 0, 10)),
                       Part.Arc(V(0, 0, 10), V(6 - 18**0.5, 0, 10 + 18**0.5), V(6, 0, 16)).toShape()])
    square = Part.makePolygon([V(-1, -1, 0), V(1, -1, 0), V(1, 1, 0), V(-1, 1, 0), V(-1, -1, 0)])
    result = {}

    def algorithm(function):
        result[function.__name__] = function
        return function

    for kind, path in files.items():
        if kind == "json":
            continue

        def read(path=path):
            shape = Part.Shape()
            shape.read(path)
            return outline(shape)

        result["read " + kind] = read

    @algorithm
    def pipe_shell():
        maker = Part.BRepOffsetAPI.MakePipeShell(spine)
        maker.setFrenetMode(True)
        maker.setTolerance(1e-4, 1e-4, 1e-2)
        maker.setTransitionMode(1)
        maker.add(square, False, False)
        assert maker.isReady()
        maker.build()
        found = [maker.getStatus(), outline(maker.shape()), outline(maker.firstShape()),
                  outline(maker.lastShape())]
        images = [maker.generated(s) for s in (*square.Edges, *square.Vertexes, *spine.Edges, spine, box)]
        assert images[0] and not images[-1]
        found.append([[outline(s) for s in shapes] for shapes in images])
        assert maker.makeSolid()
        found += [outline(maker.shape()), outline(maker.firstShape())]
        assert len(maker.shape().Solids) == 1
        return found

    @algorithm
    def pipe_shell_sections():
        # OCCT cannot build the same local object after this call.
        maker = Part.BRepOffsetAPI.MakePipeShell(spine)
        maker.add(square)
        sections = maker.simulate(3)
        assert len(sections) == 3
        return [outline(s) for s in sections]

    @algorithm
    def pipe_shell_shape():
        maker = Part.BRepOffsetAPI.MakePipeShell(spine)
        maker.setBiNormalMode(V(0, 2, 0))
        maker.add(square)
        return outline(maker.shape())

    @algorithm
    def pipe_shell_settings():
        maker = Part.BRepOffsetAPI.MakePipeShell(Part.Wire(Part.makeLine((0, 0, 0), (0, 0, 10))))
        maker.setTrihedronMode(V(0, 0, 0), V(0, 0, 1))
        maker.setMaxDegree(8)
        maker.setMaxSegments(20)
        maker.setForceApproxC1(True)
        other = square.translated(V(0, 0, 10))
        maker.add(square)
        maker.add(other)
        maker.remove(other)
        maker.build()
        # Later inputs must not change the result of the build.
        maker.setTransitionMode(2)
        maker.add(other.scaled(2, V(0, 0, 10)))
        assert maker.makeSolid()
        assert abs(maker.shape().Volume - 40) < 1e-6, maker.shape().Volume
        return outline(maker.shape())

    @algorithm
    def pipe_shell_guide():
        maker = Part.BRepOffsetAPI.MakePipeShell(Part.Wire(Part.makeLine((0, 0, 0), (0, 0, 10))))
        maker.setAuxiliarySpine(Part.Wire(Part.makeLine((5, 0, 0), (4, 3, 10))), True, 0)
        maker.add(square, Part.Vertex(0, 0, 0))
        maker.build()
        return outline(maker.shape())

    @algorithm
    def filling():
        points = [V(0, 0, 0), V(10, 0, 0), V(10, 10, 3), V(0, 10, 0)]
        maker = Part.BRepOffsetAPI.MakeFilling(Degree=3, NbPtsOnCur=12)
        maker.setConstrParam(Tol3d=0.001)
        assert not maker.isDone()
        for start, end in zip(points, points[1:] + points[:1]):
            maker.add(Part.makeLine(start, end), 0)
        maker.add(V(5, 5, 5))
        maker.build()
        assert maker.isDone()
        try:
            single = maker.G0Error(1)
        except RuntimeError as error:  # OCCT 8.0.2 refuses each index.
            single = str(error)
            assert "ChangeValue" in single, single
        return [outline(maker.shape()), maker.G0Error(), maker.G1Error(), maker.G2Error(), single]

    @algorithm
    def filling_rebuild():
        # The errors belong to the last build, not to the first one.
        maker = Part.BRepOffsetAPI.MakeFilling()
        for edge in box.Faces[5].Edges:
            maker.add(edge, 0)
        maker.build()
        maker.add(V(5, 5, 12))
        found = [maker.G0Error()]
        maker.build()
        found += [maker.G0Error(), outline(maker.shape())]
        assert found[1] > found[0], found
        return found

    @algorithm
    def filling_supports():
        top = box.Faces[5]
        found = []
        for order in (0, 1):
            maker = Part.BRepOffsetAPI.MakeFilling()
            maker.setResolParam(Degree=3, NbPtsOnCur=10, NbIter=2, Anisotropy=False)
            maker.setApproxParam(MaxDegree=8, MaxSegments=9)
            maker.loadInitSurface(top)
            for edge in top.Edges:
                side = next(f for f in box.ancestorsOfType(edge, Part.Face) if not f.isSame(top))
                maker.add(edge, side, order)
            maker.build()
            found.append(outline(maker.shape()))
        maker = Part.BRepOffsetAPI.MakeFilling()
        for edge in top.Edges:
            maker.add(edge, 0)
        maker.add(5.0, 5.0, top, 0)
        maker.build()
        return [*found, outline(maker.shape())]

    @algorithm
    def unify_settings():
        common = next(e for e in shell.Edges if len(shell.ancestorsOfType(e, Part.Face)) == 2)
        maker = Part.ShapeUpgrade.UnifySameDomain(shell)
        maker.allowInternalEdges(False)
        maker.setSafeInputMode(True)
        maker.setAngularTolerance(1e-3)
        maker.keepShape(common)
        maker.build()
        assert len(maker.shape().Faces) == 2
        # A new model forgets the kept edge.
        maker.initialize(shell)
        maker.build()
        assert len(maker.shape().Faces) == 1
        return outline(maker.shape())

    @algorithm
    def unify():
        # Two coplanar faces with one common edge.
        keep = next(e for e in shell.Edges if len(shell.ancestorsOfType(e, Part.Face)) == 2)
        found = []
        for kept in (False, True):
            maker = Part.ShapeUpgrade.UnifySameDomain(shell)
            maker.setLinearTolerance(1e-5)
            assert len(maker.shape().Faces) == 2
            if kept:
                maker.keepShapes([keep])
            maker.build()
            maker.build()
            found.append(outline(maker.shape()))
        assert found[0][3] == 1 and found[1][3] == 2
        maker.initialize(box)
        assert len(maker.shape().Faces) == 6
        return found

    @algorithm
    def feature_prism():
        top = box.Faces[5]
        found = []
        for perform in ((lambda m: m.perform(4)), (lambda m: m.performThruAll()),
                        (lambda m: m.perform(Until=box.Faces[4])), (lambda m: m.performUntilEnd()),
                        (lambda m: m.performUntilHeight(box.Faces[4], 3))):
            maker = Part.BRepFeat.MakePrism(box, triangle, top, V(0, 0, -1), 0, False)
            perform(maker)
            found.append(outline(maker.shape()))
            curve = maker.barycCurve()
            found.append(curve and curve.TypeId)
            curves = maker.curves()
            found.append([[item.TypeId, *item.value(0)] for item in curves])
        assert 0 < found[0][-1] < 1000
        return found

    @algorithm
    def hidden_lines_selection():
        found = []
        for steps in ((("hide", 1),), (("hide", 2, 1),), (("hideAll",), ("showAll", 1)),
                      (("select", 1), ("hide",)), (("select",), ("partialHide",)),
                      (("initEdgeStatus",), ("selectEdge", 1), ("selectFace", 1), ("showAll",))):
            algo = Part.HLRBRep.Algo()
            algo.add(box)
            algo.add(rod)
            algo.setProjector(Origin=V(0, 0, 0), ZDir=V(1, 2, 3))
            algo.hide(5)  # OCCT ignores the index before the update.
            algo.update()
            for name in ("showAll", "hideAll", "hide", "select", "selectEdge", "selectFace"):
                try:
                    getattr(algo, name)(3)
                except Exception as error:
                    assert "unknown" in str(error), (name, str(error))
                else:
                    raise AssertionError(name + " accepted a wrong index")
            algo.add(box)
            algo.select(99)  # OCCT also ignores the index after a change of the shapes.
            algo.remove(3)
            algo.update()
            for name, *args in steps:
                getattr(algo, name)(*args)
            lines = Part.HLRBRep.HLRToShape(algo)
            found += [outline(shape) for shape in (
                lines.vCompound(), lines.hCompound(), lines.Rg1LineHCompound(), lines.RgNLineHCompound(),
                lines.compoundOfEdges(5, True, False, rod))]
        return found

    @algorithm
    def hidden_lines():
        found = []
        for focus in (None, 100):
            algo = Part.HLRBRep.Algo()
            algo.add(box, 2)
            algo.add(rod)
            axes = {"Origin": V(0, 0, 0), "ZDir": V(1, 2, 3), "XDir": V(2, -1, 0)}
            algo.setProjector(**axes, **({"focus": focus} if focus else {}))
            assert algo.nbShapes() == 2 and algo.index(box) == 1
            algo.update()
            algo.hide()
            lines = Part.HLRBRep.HLRToShape(algo)
            for name in ("vCompound", "Rg1LineVCompound", "RgNLineVCompound", "outLineVCompound",
                         "isoLineVCompound", "hCompound", "outLineHCompound", "isoLineHCompound"):
                found.append(outline(getattr(lines, name)()))
                found.append(outline(getattr(lines, name)(box)))
            found.append(outline(lines.outLineVCompound3d()))
            found.append(outline(lines.compoundOfEdges(5, True, True)))
            algo.remove(2)
            algo.update()
            algo.hide()
            found.append(outline(lines.hCompound()))
        return found

    corner = Part.makePolygon([V(0, 0, 0), V(10, 0, 0), V(10, 10, 0)])
    plane = Part.Plane()

    @algorithm
    def fillets_2d():
        found = []
        for name in ("FilletAPI", "FilletAlgo", "AnaFilletAlgo"):
            maker = getattr(Part.ChFi2d, name)(corner, plane)
            at = () if name == "AnaFilletAlgo" else (V(10, 0, 0),)
            assert maker.perform(2.0), name
            if at:
                assert maker.numberOfResults(*at) == 1, name
            found += [outline(shape) for shape in maker.result(*at)]
            assert abs(found[-3][4][0][0] - 3.1415926) < 1e-3, found[-3]
            maker.init(*corner.Edges, plane)
            maker.perform(1.0)
            found += [outline(shape) for shape in maker.result(*at)]
        return found

    def document(kind):
        """The import with names, colours and structure."""
        import Import

        doc = App.newDocument("Structure")
        try:
            Import.insert(files[kind], doc.Name, useLinkGroup=True)
            assert doc.Objects
            return [[item.Label, item.TypeId, outline(item.Shape)] for item in doc.Objects
                    if hasattr(item, "Shape")]
        finally:
            App.closeDocument(doc.Name)

    result["document step"] = lambda: document("step")
    result["document iges"] = lambda: document("iges")

    @algorithm
    def chamfer_2d():
        maker = Part.ChFi2d.ChamferAPI(corner)
        assert maker.perform()
        found = [outline(shape) for shape in maker.result(1, 2)]
        assert abs(found[0][4][0][0] - 5**0.5) < 1e-9, found
        return found

    @algorithm
    def pipe_along():
        shape = spine
        return outline(shape.makePipe(square))

    @algorithm
    def pipe_shell_along():
        shape = spine
        found = [outline(shape.makePipeShell([square], solid, frenet, transition))
                 for solid, frenet, transition in ((True, False, 0), (False, True, 1), (True, True, 2))]
        assert [item[2] for item in found] == [1, 0, 1]
        return found

    @algorithm
    def project_onto():
        shape = rod
        image = shape.project([Part.makeLine(V(20, 4, 14), V(20, 6, 18)), square])
        assert image.Edges
        return outline(image)

    @algorithm
    def offset_faces():
        shape = box.Solids[0]
        found = [shape.offsetFaces([box.Faces[0], box.Faces[5]], 2.0), shape.offsetFaces({box.Faces[1]: -1.0})]
        assert [round(item.Volume) for item in found] == [1440, 900]
        return [outline(item) for item in found]

    @algorithm
    def offset_wire():
        shape = square
        return outline(shape.makeOffset(0.5))

    @algorithm
    def validate():
        shape = holed.copy()
        assert not shape.isValid()
        shape.validate()
        assert shape.isValid()
        return outline(shape)

    @algorithm
    def mesh_faces():
        shape = Part.Shape()
        shape.makeShapeFromMesh(([V(), V(4, 0, 0), V(0, 4, 0), V(0, 0, 4)],
                                 [(0, 2, 1), (0, 1, 3), (0, 3, 2), (1, 2, 3)]), 1e-3, False)
        assert len(shape.Faces) == 4
        return outline(shape)

    @algorithm
    def boolean_check():
        shape = box
        assert shape.check(True) is None
        shape = crossed
        try:
            shape.check(True)
        except ValueError as error:
            assert "SelfIntersect" in str(error), error
            return str(error)
        raise AssertionError("no error")

    def export(kind):
        def write():
            shape = Part.Compound([box, rod])
            path = f"plain.{kind}"
            if kind == "step":
                shape.exportStep(path)
            elif kind == "igs":
                shape.exportIges(path)
            else:
                shape.exportStl(path)
            return written(Path(path))
        return write

    def export_document(kind):
        shapes = []

        def write():
            import Import

            doc = App.newDocument("Export")
            try:
                part = doc.addObject("App::Part", "Assembly")
                # The copies have no mesh from earlier calls. The glTF writer needs one. Keep it, so
                # that a later crash happens in the writer.
                if len(shapes) < 2:
                    shapes[:] = box.copy(), rod.copy()
                    for shape in shapes if kind == "gltf" else ():
                        try:
                            shape.tessellate(0.1)
                        except Exception:
                            shapes.clear()
                            raise
                for name, shape in zip(("Box", "Rod"), shapes):
                    item = doc.addObject("Part::Feature", name)
                    item.Shape = shape
                    part.addObject(item)
                link = doc.addObject("App::Link", "Copy")
                link.LinkedObject = part
                link.Placement.Base.x = 50
                Import.export([part, link], f"document.{kind}")
            finally:
                App.closeDocument(doc.Name)
            found = [written(Path(f"document.{kind}"))]
            if kind == "gltf":
                assert Path("document.bin").stat().st_size > 1000
                found.append(written(Path("document.bin")))
            return found
        return write

    def tessellate():
        # Seams, two faces with one mesh, free edges, and a finer mesh in place of the first one.
        found = []
        shape = rings.copy()
        for accuracy in (0.5, 0.05):
            points, facets = shape.tessellate(accuracy)
            found.append([[tuple(p) for p in points], facets])
            found.append([float(x) for x in re.findall(r"-?\d+\.?\d*(?:e-?\d+)?", shape.writeInventor(1, accuracy))])
        return found

    result["tessellate"] = tessellate
    for kind in ("step", "igs", "stl"):
        result["write " + kind] = export(kind)
    for kind in ("step", "igs", "gltf"):
        result["save document " + kind] = export_document(kind)

    # The worker only tests the next ones. FreeCAD repeats them, so that the shapes keep their identity.
    @algorithm
    def replace_shape():
        shape = box
        less = shape.removeShape([box.Faces[0]])
        assert [face.isSame(old) for face, old in zip(less.Faces, box.Faces[1:])] == [True] * 5
        shape = Part.Compound([box, rod])
        return [outline(less), outline(shape.replaceShape([(rod, crumb)]))]

    @algorithm
    def split_shape():
        shape = box
        cut = Part.makeLine(V(0, 5, 10), V(10, 5, 10))
        top = max(shape.Faces, key=lambda face: face.CenterOfMass.z)
        maker = Part
        left = maker.makeSplitShape(shape, [(cut, top)])
        assert left[0] and left[1]
        # The order of the faces in the second group is random.
        return [sorted((outline(item) for item in group), key=str) for group in left]

    @algorithm
    def shape_tools():
        # Fresh shapes, because these tools change them in place.
        shape = box.copy()
        fix = Part.ShapeFix
        found = [fix.sameParameter(shape, True, 1e-4), fix.encodeRegularity(shape),
                 fix.fixVertexPosition(shape, 1e-3)]
        shape.fixTolerance(1e-4)
        found += [shape.getTolerance(1), shape.limitTolerance(1e-5, 1e-3), shape.getTolerance(1)]
        return [*found, outline(shape)]

    @algorithm
    def tolerance():
        shape = box.copy()
        shape.fixTolerance(1e-4)
        return shape.getTolerance(1)

    @algorithm
    def fix_wire():
        shape = Part.Wire([Part.makeLine(V(), V(5, 0, 0)), Part.makeLine(V(5, 0, 0), V(5, 5, 0)),
                           Part.makeLine(V(5, 5, 0), V())])
        old = shape.Edges
        shape.fixWire()
        assert all(edge.isSame(other) for edge, other in zip(shape.Edges, old))
        shape.fixWire(side.Faces[0], 1e-3)
        return outline(shape)

    @algorithm
    def plate():
        maker = Part.GeomPlate.BuildPlateSurface(plane, 3, 10, 3)
        maker.add(Part.GeomPlate.PointConstraint(V(5, 5, 2), 0))
        for edge in side.Edges:
            maker.add(Part.GeomPlate.CurveConstraint(
                Part.LineSegment(*(vertex.Point for vertex in edge.Vertexes)), 0))
        maker.perform()
        shape = maker.surface()
        approx = shape.makeApprox(Tol3d=0.01, MaxSegments=9, MaxDegree=8, MaxDistance=0.1, CritOrder=0,
                                  Continuity="C1", EnlargeCoeff=1.1)
        return [maker.isDone(), maker.G0Error(), [*shape.value(5, 5)], [*approx.value(5, 5)]]

    @algorithm
    def poly_lines():
        shape = box.copy()
        shape.tessellate(0.1)
        maker = Part.HLRBRep.PolyAlgo(shape)
        maker.setProjector(Origin=V(0, 0, 0), ZDir=V(1, 1, 1))
        maker.update()
        lines = Part.HLRBRep.PolyHLRToShape()
        lines.update(maker)
        found = [outline(lines.vCompound()), outline(lines.hCompound())]
        assert found[0] != "null" and found[1] != "null", found
        return found

    def fixer(function):
        """Fresh shapes for each run, because these tools change them in place."""
        result["fix " + function.__name__] = lambda: [
            outline(item) if hasattr(item, "Edges") else item
            for item in function(box.copy(), rod.copy(), triangle.copy().Faces[0])]
        return function

    fix = Part.ShapeFix

    @fixer
    def whole_shape(box, rod, region):
        found = []
        for source in (box, rod, region):
            maker = fix.Shape(source)
            maker.fixFaceTool().FixMissingSeamMode = False
            found += [maker.perform(), maker.shape()]
        return found

    @fixer
    def wire(box, rod, region):
        maker = fix.Wire(region.OuterWire, region, 1e-3)
        maker.setMaxTailWidth(0.1)
        found = [getattr(maker, name)() for name in ("fixReorder", "fixConnected", "fixTails", "perform")]
        return found + [maker.fixSmall(1, True, 1e-3), maker.wire()]

    @fixer
    def solid_and_shell(box, rod, region):
        maker = fix.Solid()
        maker.init(box)
        found = [maker.perform(), maker.solid(), maker.solidFromShell(box.Shells[0])]
        maker = fix.Shell(box.Shells[0])
        maker.setNonManifoldFlag(True)
        return found + [maker.perform(), maker.shell()]

    @fixer
    def face(box, rod, region):
        maker = fix.Face(rod.Faces[0])
        found = [maker.fixOrientation(), maker.fixLoopWire()[0], maker.perform(), maker.face()]
        maker = fix.Face(plane, 1e-5, True)
        maker.add(region.OuterWire)
        return found + [maker.perform(), maker.result()]

    @fixer
    def edge(box, rod, region):
        shape = region
        maker = fix.Edge()
        place = App.Placement()
        found = []
        for name, *args in (("fixRemovePCurve", shape), ("fixAddPCurve", shape, False),
                            ("fixAddPCurve", shape.Surface, place, False), ("fixReversed2d", shape),
                            ("fixVertexTolerance",), ("fixVertexTolerance", shape),
                            ("fixSameParameter",), ("fixSameParameter", shape), ("fixRemoveCurve3d",),
                            ("fixAddCurve3d",)):
            found.append(getattr(maker, name)(shape.Edges[0], *args))
        return found + [shape]

    @fixer
    def small_parts(box, rod, region):
        shape = Part.Compound([box, crumb])
        maker = fix.FixSmallSolid()
        maker.setFixMode(2)
        maker.setVolumeThreshold(5.0)
        found = [maker.remove(shape)]
        assert len(found[0].Solids) == 1
        maker = fix.FixSmallFace()
        maker.init(box)
        maker.perform()
        found += [maker.fixShape(), maker.fixFace(region)]
        maker = fix.Wireframe(box)
        found += [maker.fixWireGaps(), maker.fixSmallEdges(), maker.shape()]
        maker = fix.SplitCommonVertex()
        maker.init(box)
        maker.perform()
        return found + [maker.shape()]

    @fixer
    def connections(box, rod, region):
        first, second = Part.makeLine(V(0, 0, 0), V(1, 0, 0)), Part.makeLine(V(1, 1e-4, 0), V(1, 1, 0))
        maker = fix.EdgeConnect()
        maker.add(first, second)
        maker.build()
        shape = box.Shells[0]
        maker = fix.FaceConnect()
        maker.add(shape.Faces[0], shape.Faces[2])
        found = [first, second, maker.build(shape, 1e-3, 1e-3)]
        maker = fix.ShapeTolerance()
        maker.setTolerance(shape, 0.01)
        assert abs(shape.getTolerance(0) - 0.01) < 1e-9
        maker = fix.SplitTool()
        side = region.Edges[0]
        middle = sum(side.ParameterRange) / 2
        return found + [*maker.splitEdge(side, middle, Part.Vertex(side.valueAt(middle)), region, 1e-3, 1e-3)]

    @fixer
    def free_bounds(box, rod, region):
        return [fix.FreeBounds(shell, 1e-3, 1e-3, True, True).closedWires(),
                fix.FreeBounds(shell, 1e-3, True, True).closedWires()]

    return result


def edge_walker():
    """The wires in a pile of edges: two squares side by side, and their outline."""
    import FreeCAD as App
    import Part
    import TechDraw

    points = [(0, 0), (5, 0), (5, 5), (0, 5), (0, 0)]
    edges = [edge for shift in (0, 5) for edge in Part.makePolygon(
        [App.Vector(x + shift, y, 0) for x, y in points]).Edges]
    found = TechDraw.edgeWalker(edges[:7], True)
    assert len(found) == 3, found
    return [outline(shape) for shape in found]


def refused(call):
    """The message of a call that fails in the tested class, and not in one of its inputs."""
    try:
        call()
    except Exception as error:
        line = traceback.extract_tb(error.__traceback__)[-1].line
        assert re.search(r"\b(maker|m|lines|shape|fix|Import)\.\w+\(|getattr\((lines|maker), name\)", line), line
        return str(error)
    raise AssertionError("no error")


def model_errors():
    """The same errors with and without the worker."""
    import FreeCAD as App
    import Part

    folder = Path.cwd()
    bad = folder / "bad.step"
    bad.write_text("no model")
    maker = Part.BRepOffsetAPI.MakePipeShell(Part.Wire(Part.makeLine((0, 0, 0), (0, 0, 10))))

    def read(path):
        shape = Part.Shape()
        shape.read(str(path))
        assert not shape.isNull(), "null shape"

    def section():
        Part.HLRBRep.HLRToShape(Part.HLRBRep.Algo()).vCompound()

    def failed(call):
        try:
            call()
        except Exception as error:
            return f"{type(error).__name__}: {error}"
        return "no error"

    corrupt = folder / "bad.brep"
    corrupt.write_text("no model")
    # The messages have the private folder of the case in them.
    return [message.replace(str(folder), "") for message in (
        failed(lambda: read(bad)), failed(lambda: read(corrupt)), failed(maker.makeSolid),
        failed(section))]


def check_settings():
    """The reader settings are global in FreeCAD, and a reused worker must not keep old ones."""
    import Part

    Part.makeCylinder(4, 9).exportStep("relative.step")

    def radius():
        shape = Part.Shape()
        shape.read("relative.step")
        return max(edge.Curve.Radius for edge in shape.Edges if isinstance(edge.Curve, Part.Circle))

    assert abs(radius() - 4) < 1e-9
    Part.setStaticValue("xstep.cascade.unit", "M")
    try:
        assert abs(radius() - 0.004) < 1e-9
    finally:
        Part.setStaticValue("xstep.cascade.unit", "MM")
    assert abs(radius() - 4) < 1e-9


def drawing(doc, tools):
    """Views that use each TechDraw tool, and a sketch with projected external edges."""
    import FreeCAD as App
    import Part

    V = App.Vector
    block = doc.addObject("Part::Feature", "Block")
    corners = [V(0, 0, 0), V(100, 0, 0), V(100, 30, 0), V(60, 30, 0), V(60, 40, 0), V(0, 40, 0)]
    block.Shape = Part.Face([Part.makePolygon(corners + corners[:1]),
                             Part.Wire(Part.makeCircle(6, V(20, 20, 0), V(0, 0, -1)))]).extrude(V(0, 0, 25))
    assert block.Shape.isValid() and block.Shape.Volume > 0
    page = doc.addObject("TechDraw::DrawPage", "Page")
    page.Template = doc.addObject("TechDraw::DrawSVGTemplate", "Template")
    views = {}

    def view(name, kind, **properties):
        item = views[name] = doc.addObject("TechDraw::" + kind, name)
        page.addView(item)
        for key, value in properties.items():
            setattr(item, key, value)
        return item

    axes = {"Direction": (0, 0, 1), "XDirection": (1, 0, 0)}
    top = view("Top", "DrawViewPart", Source=[block], **axes)
    doc.recompute()
    breaks = doc.addObject("Part::Feature", "Break")
    breaks.Shape = Part.makeLine((70, 20, 0), (85, 20, 0))
    view("Broken", "DrawBrokenView", Source=[block], Breaks=[breaks], Gap=5, **axes)
    path = doc.addObject("Part::Feature", "Path")
    path.Shape = Part.makePolygon([V(-10, 20, 0), V(40, 20, 0), V(40, 10, 0), V(120, 10, 0)])
    loop = doc.addObject("Part::Feature", "Loop")
    loop.Shape = Part.makePolygon([V(10, -5, 0), V(50, -5, 0), V(50, 20, 0), V(10, 20, 0), V(10, -5, 0)])
    cut = {"Source": [block], "BaseView": top, "SectionNormal": (0, -1, 0), "Direction": (0, -1, 0),
           "XDirection": (1, 0, 0), "SectionOrigin": (50, 20, 12), "SectionDirection": "Down"}
    for name, profile, strategy in (("Stepped", path, 0), ("Aligned", path, 1), ("Closed", loop, 0)):
        view(name, "DrawComplexSection", CuttingToolWireObject=profile, ProjectionStrategy=strategy, **cut)
    view("Section", "DrawViewSection", **cut)
    view("Round", "DrawViewDetail", BaseView=top, Source=[block], AnchorPoint=(20, 0, 0), Radius=12, **axes)
    doc.recompute()
    hatch = doc.addObject("TechDraw::DrawGeomHatch", "Hatch")
    hatch.Source = (top, ["Face0"])
    sketch = doc.addObject("Sketcher::SketchObject", "External")
    sketch.Placement = App.Placement(V(0, 0, 5), App.Rotation(V(1, 1, 0), 25))
    curve = doc.addObject("Part::Feature", "Curve")
    curve.Shape = Part.makeHelix(5, 5, 8)
    sketch.addExternal("Curve", "Edge1", False, False)
    doc.recompute()
    return views, hatch, sketch


def check(case, folder, tools):
    import FreeCAD as App
    import TechDraw  # noqa: F401

    raised, same = tools["raised"], tools["same"]
    if case == "off":
        (folder / "files").mkdir()
        files = write_files(folder / "files")
    else:
        files = {p.suffix[1:]: str(p) for p in (folder / "files").iterdir()}
    calls = algorithms(files)
    if case == "missing":
        for name, call in calls.items():
            assert "Cannot start OCCT worker" in refused(call), name
        return
    if case == "crash":
        expected = {name: call() for name, call in calls.items()}
        doc = App.newDocument("Drawing")
        views, _, sketch = drawing(doc, tools)
        with tools["crashing_helper"]():
            for name, call in calls.items():
                assert "OCCT worker exited abnormally" in refused(call), name
            for name, item in views.items():
                item.touch()
                item.recompute()
                assert not item.isValid(), name
            sketch.touch()
            sketch.recompute()
            sketch_state = [sketch.isValid(), len(sketch.ExternalGeo)]
        sketch.touch()
        sketch.recompute()
        assert sketch.isValid() and len(sketch.ExternalGeo) > 2, sketch_state
        for name, call in calls.items():
            assert same(call(), expected[name], 1e-6), name
        for name, item in views.items():
            item.touch()
            item.recompute()
            assert item.isValid(), (name, item.getStatusString())
        App.closeDocument(doc.Name)
        return

    found = {name: call() for name, call in calls.items()}
    assert any(found["feature_prism"][2::3]), found["feature_prism"]
    assert found["read step"][2] == found["read brep"][2] == 2
    found["errors"] = model_errors()
    found["edge walker"] = edge_walker()
    check_settings()
    for kind in ("step", "iges"):
        import Part

        doc = App.newDocument("Opened")
        Part.insert(files[kind], doc.Name)
        found["open " + kind] = [[item.Label, outline(item.Shape)] for item in doc.Objects]
        assert found["open " + kind], kind
        App.closeDocument(doc.Name)
    doc = App.newDocument("Drawing")
    views, hatch, sketch = drawing(doc, tools)
    for name, item in views.items():
        assert item.isValid(), (name, item.getStatusString())
        found[name] = tools["view_edges"](item.getVisibleEdges())
        assert found[name], name
    xs = [v.X for edge in views["Broken"].getVisibleEdges() for v in edge.Vertexes]
    # The break removes 15 of 100 and leaves a gap of 5.
    assert abs(max(xs) - min(xs) - 90) < 1e-6, (min(xs), max(xs))
    for item in (hatch, sketch):
        assert item.isValid(), (item.Name, item.getStatusString())
    found["sketch"] = tools["view_edges"]([item.toShape() for item in sketch.ExternalGeo[2:]
                                          if item.TypeId != "Part::GeomPoint"])
    assert found["sketch"]
    App.closeDocument(doc.Name)
    baseline = folder / "callers.json"
    if case == "off":
        baseline.write_text(json.dumps(found))
        return
    for name, expected in json.loads(baseline.read_text()).items():
        assert same(json.loads(json.dumps(found[name])), expected, 1e-6), (name, found[name], expected)


def check_cancellation(cancel, files, tools):
    """A cancelled call raises and the next one works."""
    class Script:
        def __init__(self, call):
            self.recompute = call

    for name, call in algorithms(files).items():
        if name == "tessellate":
            continue  # A cancelled recompute still shows the finished shapes.
        for after_reply in (False, True):
            message = tools["raised"](lambda: cancel.cancelRecompute(Script(call), after_reply))
            assert "abort" in message.lower(), (name, message)
        call()


def check_mesh_retry(cancel, install, real):
    """A display retry after the normal deadline must ignore the previous cancellation."""
    import Part

    box = Part.makeBox(1, 2, 3)

    class Display:
        def recompute(self):
            self.triangles = box.tessellate(0.1)[1]

    display = Display()
    # Only the longer retry gets FCOW_LONG_REQUEST. Block the initial process
    # until the real client deadline kills it, then let the real worker mesh.
    marker = Path("mesh-attempts")
    record = shlex.quote(str(marker.resolve()))
    install(real, f'echo "${{FCOW_LONG_REQUEST:-0}}" >> {record}\n'
                  'if [ -z "$FCOW_LONG_REQUEST" ]; then exec /bin/sleep 60; fi\n')
    try:
        cancel.cancelRecompute(display, False)
        assert marker.read_text().splitlines() == ["0", "1"]
        assert len(display.triangles) == 12
    finally:
        install(real)


def check_step_summary(path):
    """Capture the diagnostic text written directly to native stdout."""
    import Import

    with tempfile.TemporaryFile() as output:
        saved = os.dup(1)
        try:
            os.dup2(output.fileno(), 1)
            Import.StepShape(path)
        finally:
            os.dup2(saved, 1)
            os.close(saved)
        output.seek(0)
        text = output.read().decode(errors="replace")
    assert text.count("dump of step header:") == 1
    assert "FILE_SCHEMA(" in text
    assert re.search(r"label entity \d+:#\d+;StepShape_AdvancedFace", text)


def check_faults(folder, tools):
    """Fail one kind of request at a time, so that each operation is reached and fails on its own."""
    import FreeCAD as App
    import Part

    V = App.Vector
    raised, same, view_edges = tools["raised"], tools["same"], tools["view_edges"]
    helper = folder / "bin" / "FreeCADOcctWorker"
    real = shlex.quote(os.environ["FCOW_REAL_HELPER"])
    fixture = shlex.quote(str(Path(os.environ["FCOW_FAULT_FIXTURE"]).with_name("OcctWorkerCallFixture")))
    log = Path("test.log")

    def install(command, prelude=""):
        helper.unlink(missing_ok=True)
        helper.write_text(f'#!/bin/sh\n{prelude}exec {command} "$@"\n')
        helper.chmod(0o700)

    @contextlib.contextmanager
    def fault(rule, name):
        """Yield a function that returns the new part of the log."""
        start = len(log.read_text(errors="replace"))
        install(f"{fixture} {rule} {name}")
        try:
            yield lambda: log.read_text(errors="replace")[start:]
        finally:
            install(real)

    def recompute(item):
        item.touch()
        item.recompute()
        return item.isValid()

    install(real)
    files = {p.suffix[1:]: str(p) for p in (folder / "files").iterdir()}
    calls = algorithms(files)
    expected = {name: call() for name, call in calls.items()}

    # Above the limit FreeCAD computes itself. The later requests of an object need its earlier steps.
    for request, group in (("read", "read"), ("result", "fillets_2d"),
                           ("numberOfResults", "fillets_2d"), ("result", "chamfer_2d"),
                           ("pipeShell", "pipe_shell"), ("solid", "pipe_shell"),
                           ("filling", "filling"), ("error", "filling"), ("unify", "unify"),
                           ("featurePrism", "feature_prism"), ("curves", "feature_prism"),
                           ("centerCurve", "feature_prism"), ("hiddenLines", "hidden_lines"),
                           ("outputOf", "hidden_lines"), ("edges", "hidden_lines"),
                           ("pipeAlong", "pipe_along"), ("pipeShellAlong", "pipe_shell_along"),
                           ("projectOnto", "project_onto"), ("offsetFaces", "offset_faces"),
                           ("offsetWire", "offset_wire"), ("repairFace", "validate"),
                           ("checkForBoolean", "boolean_check"), ("repair", "mesh_faces"),
                           ("write", "write "), ("writeDocument", "save document"),
                           ("splitShape", "split_shape"), ("mesh", "tessellate"), ("connectWire", "fix_wire")):
        with fault("limit", request) as text:
            for name in (name for name in calls if name.startswith(group)):
                found = calls[name]()
                assert same(found, expected[name], 1e-6), (request, name, found, expected[name])
            assert "The model is too large for the OCCT worker" in text(), request

    # A failed request must not remove the result of the build.
    maker = Part.BRepOffsetAPI.MakePipeShell(Part.Wire(Part.makeLine((0, 0, 0), (0, 0, 10))))
    maker.add(Part.Wire(Part.makeCircle(2)))
    maker.build()
    with fault("crash", "solid"):
        assert "exited abnormally" in raised(maker.makeSolid)
    assert maker.shape().ShapeType == "Shell" and not maker.firstShape().isNull()
    assert maker.makeSolid() and maker.shape().ShapeType == "Solid"
    maker = Part.BRepOffsetAPI.MakeFilling()
    for edge in Part.makePlane(4, 5).Edges:
        maker.add(edge, 0)
    with fault("crash", "filling"):
        assert "exited abnormally" in raised(maker.build)
    for query in (maker.G0Error, maker.G1Error, maker.G2Error):
        assert "not built" in raised(query)

    # One request for all outputs and one for all outputs of a shape.
    start = len(log.read_text(errors="replace"))
    calls["hidden_lines"]()
    text = log.read_text(errors="replace")[start:]
    assert text.count("hiddenLines reply received") == 8, text

    cancel = tools["load_module"]("OcctWorkerCancel", os.environ["FCOW_CANCEL"])
    check_mesh_retry(cancel, install, real)

    # The diagnostic reader must not run a full geometry transfer first.
    import Import

    with fault("crash", "read"):
        check_step_summary(files["step"])
    with fault("limit", "stepSummary"):
        assert "size limit" in raised(lambda: Import.StepShape(files["step"]))
    with fault("crash", "stepSummary"):
        assert "exited abnormally" in raised(lambda: Import.StepShape(files["step"]))

    doc = App.newDocument("Insert")
    for kind in ("step", "iges"):
        with fault("crash", "read"):
            assert "exited abnormally" in raised(lambda: Part.insert(files[kind], doc.Name))
        assert not doc.Objects
        Part.insert(files[kind], doc.Name)
        assert doc.Objects
        for item in doc.Objects:
            doc.removeObject(item.Name)
    App.closeDocument(doc.Name)

    doc = App.newDocument("Drawing")
    views, _, sketch = drawing(doc, tools)
    before = {name: view_edges(item.getVisibleEdges()) for name, item in views.items()}
    for request, users in (("cutByHalfSpaces", {"Broken"}), ("cylinderTool", {"Round"}),
                           ("extrudeTool", {"Stepped", "Aligned", "Closed", "Section"}),
                           ("planarFace", {"Closed"}),
                           # The default face finder needs this only for aligned sections.
                           ("projectFaces", {"Aligned"}),
                           ("normalProjection", {"Stepped", "Aligned"})):
        with fault("limit", request) as text:
            for name in users:
                assert recompute(views[name]), (request, name)
                assert same(view_edges(views[name].getVisibleEdges()), before[name], 1e-6), (request, name)
            assert "too large for the OCCT worker: " + request in text()
        with fault("crash", request) as text:
            failed = {name for name, item in views.items() if not recompute(item)}
            assert failed == users, (request, failed)
            messages = text() + "".join(views[name].getStatusString() for name in users)
            assert messages.count("exited abnormally") >= len(users), (request, users, messages)
        for name, item in views.items():
            assert recompute(item), (request, name)
            assert same(view_edges(item.getVisibleEdges()), before[name], 1e-6), (request, name)

    wires = edge_walker()
    with fault("crash", "cleanWires"):
        assert "exited abnormally" in raised(edge_walker)
    with fault("limit", "cleanWires") as text:
        assert same(edge_walker(), wires, 1e-6)
        assert "too large for the OCCT worker: cleanWires" in text()

    # A sketch reports the failure and keeps its external geometry and the links.
    rod = doc.addObject("Part::Feature", "Rod")
    rod.Shape = Part.makeCylinder(3, 9)
    star = doc.addObject("Part::Feature", "Star")
    edges = []
    points = [V(20, 0, 0), V(0, 20, 0), V(-20, 0, 0), V(0, -20, 0)]
    for first, last in zip(points, points[1:] + points[:1]):
        curve = Part.BSplineCurve()
        curve.interpolate([first, (first + last) * 0.6, last])
        edges.append(curve.toShape())
    star.Shape = Part.Face(Part.Wire(edges))
    sketch = doc.addObject("Sketcher::SketchObject", "Whole")
    sketch.Placement.Base.z = 5
    with fault("crash", "section"):
        assert "exited abnormally" in raised(lambda: sketch.addExternal("Rod", "", False, True))
        assert not sketch.ExternalGeometry and len(sketch.ExternalGeo) == 2
    # The first addition reverses the existing projection and changes the side
    # of a distance constraint. The second addition needs the worker for a helix.
    import Sketcher

    reference = doc.addObject("Part::Feature", "ReferenceLine")
    reference.Shape = Part.makeLine((0, 0, 0), (10, 0, 0))
    mixed = doc.addObject("Part::Feature", "MixedEdges")
    mixed.Shape = Part.Compound([Part.makeLine((0, 2, 0), (4, 2, 0)), doc.Curve.Shape.Edges[0]])
    batch = doc.addObject("Sketcher::SketchObject", "Batch")
    batch.addExternal(reference.Name, "Edge1")
    circle = batch.addGeometry(Part.Circle(V(5, 5, 0), V(0, 0, 1), 2), False)
    batch.addConstraint(Sketcher.Constraint("Distance", circle, 3, -3, 5.0))
    batch.recompute()

    def state():
        # Orientation is persisted separately from the unsigned distance value.
        with zipfile.ZipFile(io.BytesIO(batch.dumpPropertyContent("Constraints"))) as archive:
            constraints = archive.read("Persistence.xml")
        line = batch.ExternalGeo[2]
        return (batch.ExternalGeometry, batch.ExternalTypes, len(batch.ExternalGeo),
                tuple(line.StartPoint), tuple(line.EndPoint), constraints)

    previous = state()
    reference.Shape = Part.makeLine((10, 0, 0), (0, 0, 0))
    with fault("crash", "normalProjection") as text:
        raised(lambda: batch.addExternal(mixed.Name, "", False, False))
        assert "exited abnormally" in text()
        assert state() == previous
    batch.addExternal(mixed.Name, "", False, False)
    current = state()
    assert current[2] >= previous[2] + 2
    assert current[3:5] == previous[3:5][::-1]
    assert current[5] != previous[5]

    # The failed intersection must not stay in the type of an existing link.
    sketch.addExternal("Rod", "Face1", False, False)
    types = sketch.ExternalTypes
    with fault("crash", "section"):
        raised(lambda: sketch.addExternal("Rod", "Face1", False, True))
        assert sketch.ExternalTypes == types, sketch.ExternalTypes
    sketch.addExternal("Rod", "Face1", False, True)

    # The paint code calls this, so a failure gives no lines and no exception.
    import TechDraw
    pattern = str(Path(App.getResourceDir(), "Mod/TechDraw/PAT/FCPAT.pat"))
    face = Part.makePlane(20, 20)
    assert TechDraw.makeGeomHatch(face, 1.0, "Diamond", pattern).Edges
    with fault("crash", "common") as text:
        lines = TechDraw.makeGeomHatch(face, 1.0, "Diamond", pattern)
        assert lines is None or lines.isNull() or not lines.Edges
        assert "getTrimmedLines - OCCT worker exited abnormally" in text(), text()[-500:]

    for request, source, name, section in (("normalProjection", "Curve", "Edge1", False),
                                           ("normalProjection", "Star", "Face1", False),
                                           ("hiddenLines", "Rod", "Face1", False),
                                           ("section", "Rod", "Face1", True)):
        case = (request, source, section)
        sketch = doc.addObject("Sketcher::SketchObject", "Failing")
        sketch.Placement = App.Placement(V(0, 0, 5), App.Rotation(V(1, 1, 0), 25))
        with fault("crash", request):
            raised(lambda: sketch.addExternal(source, name, False, section))
            assert not sketch.ExternalGeometry and len(sketch.ExternalGeo) == 2, case
        start = len(log.read_text(errors="replace"))
        sketch.addExternal(source, name, False, section)
        if source == "Star":
            text = log.read_text(errors="replace")[start:]
            assert text.count("normalProjection reply received") == 1, text

        def state():
            return [sketch.ExternalGeometry[0][1], [
                [type(item).__name__, item.toShape().Length] for item in sketch.ExternalGeo
                if item.TypeId != "Part::GeomPoint"]]

        assert recompute(sketch) and len(sketch.ExternalGeo) > 2, case
        previous = state()
        with fault("crash", request):
            assert not recompute(sketch), case
            assert "exited abnormally" in sketch.getStatusString(), (case, sketch.getStatusString())
            assert same(state(), previous, 1e-9), (case, state(), previous)
        assert recompute(sketch) and same(state(), previous, 1e-6), case
        if request == "normalProjection":
            with fault("limit", request):
                assert recompute(sketch) and same(state(), previous, 1e-6), case
    App.closeDocument(doc.Name)


# The operations of each policy mode of these callers.
MODES = {
    "import": ("file reader",),
    "export": ("file writer",),
    "mesh": ("mesh",),
    "script": ("pipeShell", "filling", "unify", "featurePrism", "hiddenLines", "chamfer2d", "fillet2d",
               "filletAlgo2d", "anaFillet2d", "fix", "plate", "polyLines", "reshape", "shapeTool", "splitShape"),
    "techdraw": ("extrudeTool", "cylinderTool", "planarFace", "projectFaces", "cleanWires"),
}
ROUTES = ("file reader", "file writer", "mesh", "pipeAlong", "pipeShellAlong", "projectOnto", "offsetFaces",
          "offsetWire", "repairFace", "Boolean check", "pipeShell", "filling", "unify", "featurePrism", "hiddenLines",
          "normalProjection", "cutByHalfSpaces", "extrudeTool", "cylinderTool", "planarFace", "projectFaces",
          "cleanWires", *MODES["script"][5:])
