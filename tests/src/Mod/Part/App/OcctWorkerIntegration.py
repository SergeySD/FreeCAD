# SPDX-License-Identifier: LGPL-2.1-or-later
"""Run each policy in a fresh FreeCADCmd, with all operations per process."""
from concurrent.futures import ThreadPoolExecutor
import contextlib
import importlib.util
import json
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import traceback


def load_module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


callers = load_module("OcctWorkerCallers", Path(__file__).resolve().with_name("OcctWorkerCallers.py"))


def check_arc(actual, expected):
    assert actual and actual[0] == expected[0]
    assert len(actual) == len(expected)
    assert all(math.isclose(a, b, rel_tol=1e-9, abs_tol=1e-7)
               for a, b in zip(actual[1:], expected[1:]))


def check_fillet(case, folder):
    """Rebuild the same saved model in both processes, including its dependent link."""
    import FreeCAD as App
    import Part

    seed = folder / "fillet.FCStd"
    if case == "off":
        doc = App.newDocument("Seed")
        body = doc.addObject("PartDesign::Body", "Body")
        box = body.newObject("PartDesign::AdditiveBox", "Box")
        box.Length = box.Width = box.Height = 10
        doc.recompute()
        fillet = body.newObject("PartDesign::Fillet", "Fillet")
        fillet.Base = (box, ["Edge1"])
        fillet.Radius = 1
        doc.recompute()
        arc = next(f"Edge{i}" for i, edge in enumerate(fillet.Shape.Edges, 1)
                   if isinstance(edge.Curve, Part.Circle))
        refs = doc.addObject("App::FeaturePython", "References")
        refs.addProperty("App::PropertyLinkSubGlobal", "Arc")
        refs.Arc = (fillet, [arc])
        doc.recompute()
        doc.saveAs(str(seed))
        App.closeDocument(doc.Name)

    doc = App.openDocument(str(seed))
    doc.Fillet.touch()
    doc.recompute()

    def arc_target():
        obj, names = doc.References.Arc
        assert obj == doc.Fillet and obj.isValid() and len(names) == 1
        name = names[0]
        if name.startswith("?"):
            return None
        edge = obj.Shape.getElement(name)
        assert isinstance(edge.Curve, Part.Circle)
        return [obj.Shape.getElementMappedName(name), *edge.CenterOfMass, edge.Length]

    initial = arc_target()
    assert initial and initial[0]
    doc.UndoMode = 1
    doc.openTransaction("Remove the selected arc")
    doc.Fillet.Base = (doc.Box, ["Edge3"])
    doc.recompute()
    doc.commitTransaction()
    assert arc_target() is None
    doc.undo()
    doc.recompute()
    check_arc(arc_target(), initial)
    doc.redo()
    doc.recompute()
    assert arc_target() is None
    changed = Path.cwd() / "changed.FCStd"
    doc.saveAs(str(changed))
    App.closeDocument(doc.Name)
    doc = App.openDocument(str(changed))
    assert arc_target() is None
    doc.Fillet.touch()
    doc.recompute()
    assert arc_target() is None
    App.closeDocument(doc.Name)

    doc = App.openDocument(str(seed))
    fillet = doc.Fillet
    fillet.UseAllEdges = True
    fillet.Base = (doc.Box, [""])
    samples = []
    for refine in (False, True):
        fillet.Refine = refine
        fillet.touch()
        doc.recompute()
        shape = fillet.Shape
        assert fillet.isValid() and shape.isValid() and len(shape.Solids) == 1
        assert len(shape.Faces) == 26
        bounds = shape.BoundBox
        samples.append([fillet.getStatusString(), len(shape.Solids), len(shape.Faces),
                        len(shape.Edges), len(shape.Vertexes), shape.Volume, shape.Area,
                        bounds.XMin, bounds.YMin, bounds.ZMin, bounds.XMax, bounds.YMax, bounds.ZMax])
    App.closeDocument(doc.Name)
    baseline = folder / "local.json"
    if case == "off":
        baseline.write_text(json.dumps([initial, samples]))
    else:
        target, local = json.loads(baseline.read_text())
        check_arc(initial, target)
        for actual, expected in zip(samples, local):
            assert actual[:5] == expected[:5], (actual, expected)
            assert all(math.isclose(a, b, rel_tol=1e-9, abs_tol=1e-7)
                       for a, b in zip(actual[5:], expected[5:])), (actual, expected)


def check_chamfer_links(case, folder):
    import FreeCAD as App

    seed = folder / "chamfer.FCStd"
    if case == "off":
        doc = App.newDocument("ChamferLinks")
        body = doc.addObject("PartDesign::Body", "Body")
        box = body.newObject("PartDesign::AdditiveBox", "Box")
        box.Length, box.Width, box.Height = 10, 15, 20
        doc.recompute()
        feature = body.newObject("PartDesign::Chamfer", "Chamfer")
        feature.Base = (box, ["Edge1"])
        feature.ChamferType = 1
        feature.Size, feature.Size2 = 1, 2
        doc.recompute()
        refs = doc.addObject("App::FeaturePython", "References")
        for i, label in enumerate(feature.Shape.ElementMap.values()):
            prop = f"RefLink{i}"
            refs.addProperty("App::PropertyLinkSubGlobal", prop)
            setattr(refs, prop, (feature, [label]))
        doc.recompute()
        doc.saveAs(str(seed))
        App.closeDocument(doc.Name)

    doc = App.openDocument(str(seed))
    feature = doc.Chamfer

    def snapshot():
        assert feature.isValid() and feature.Shape.isValid()
        targets = {}
        for prop in doc.References.PropertiesList:
            if prop.startswith("RefLink"):
                obj, names = getattr(doc.References, prop)
                assert obj == feature and len(names) == 1
                shape = obj.Shape
                element = shape.getElement(names[0])
                points = sorted([round(x, 6) for x in v.Point] for v in element.Vertexes)
                targets[prop] = [shape.getElementMappedName(names[0]), element.ShapeType, points]
        assert len(targets) == 32
        return targets

    saved = snapshot()
    feature.touch()
    doc.recompute()
    assert snapshot() == saved
    feature.Size2 = 3
    doc.recompute()
    changed = snapshot()
    assert changed != saved
    baseline = folder / "chamfer.json"
    if case == "off":
        baseline.write_text(json.dumps(changed))
    else:
        assert changed == json.loads(baseline.read_text())
    App.closeDocument(doc.Name)


PART_KINDS = ("Fillet", "Chamfer")
PART_SIZES = {
    "FilletMany": [(1, 1, 1), (5, 2, 1), (9, 1, 3)],
    "FilletStart": [(1, 0, 1)],
    "FilletEnd": [(1, 1, 0)],
    "ChamferMany": [(1, 1, 1), (5, 2, 1), (9, 1, 3)],
    "ChamferShort": [(1, 1, 2)],
    "ChamferLong": [(1, 2, 1)],
}


def part_feature(doc, kind, base, edges, name="Result"):
    feature = doc.addObject("Part::" + kind, name)
    feature.Base = base
    feature.Edges = edges
    return feature


def describe(shape, valid=True):
    """Volume, counts and the geometry behind every mapped name, or behind every index."""
    assert valid is None or shape.isValid() == valid
    names = {}
    indices = [f"{kind}{i + 1}" for kind, elements in (
        ("Face", shape.Faces), ("Edge", shape.Edges), ("Vertex", shape.Vertexes))
               for i in range(len(elements))]
    for name, index in (shape.ElementMap or dict(zip(indices, indices))).items():
        kind, number = re.fullmatch("([A-Z][a-z]+)([0-9]+)", index).groups()
        if int(number) > shape.countElement(kind):
            # A refined MultiFuse keeps the names of the shape before the refinement.
            names[name] = [index, "", "", [], 0.0, 0.0]
            continue
        element = shape.getElement(index)
        points = sorted([round(x, 6) for x in v.Point] for v in element.Vertexes)
        names[name] = [index, element.ShapeType, element.Orientation, points,
                       element.Length, element.Area]
    return [shape.Volume, shape.Area, shape.Length, len(shape.Solids), len(shape.Faces),
            len(shape.Edges), len(shape.Vertexes), names]


def same(actual, expected, rel_tol=1e-9):
    """Approximated fillet strips can differ slightly after the transfer to the worker."""
    if isinstance(actual, dict):
        return actual.keys() == expected.keys() and all(
            same(actual[k], expected[k], rel_tol) for k in actual)
    if isinstance(actual, list):
        return len(actual) == len(expected) and all(
            same(a, b, rel_tol) for a, b in zip(actual, expected))
    if isinstance(actual, float):
        return math.isclose(actual, expected, rel_tol=rel_tol, abs_tol=1e-6)
    return actual == expected


def raised(call):
    try:
        call()
    except BaseException as error:  # FreeCADAbort is not an Exception.
        return str(error)
    raise AssertionError("Unexpected success")


def check_part(case, folder):
    """Compare sizes, names and saved links of the Part features and script calls with OFF."""
    import FreeCAD as App

    seed = folder / "part.FCStd"
    if case == "off":
        doc = App.newDocument("PartDressUp")
        box = doc.addObject("Part::Box", "Box")
        box.Placement = App.Placement(App.Vector(1, 2, 3), App.Rotation(App.Vector(1, 1, 0), 30))
        doc.recompute()
        for name, edges in PART_SIZES.items():
            part_feature(doc, "Fillet" if name.startswith("Fillet") else "Chamfer", box, edges, name)
        doc.recompute()
        refs = doc.addObject("App::FeaturePython", "References")
        for name in PART_SIZES:
            feature = doc.getObject(name)
            for i, label in enumerate(feature.Shape.ElementMap.values()):
                refs.addProperty("App::PropertyLinkSubGlobal", f"{name}Link{i}")
                setattr(refs, f"{name}Link{i}", (feature, [label]))
        doc.recompute()
        doc.saveAs(str(seed))
        App.closeDocument(doc.Name)

    doc = App.openDocument(str(seed))

    def snapshot():
        found = {}
        for name in PART_SIZES:
            feature = doc.getObject(name)
            assert feature.isValid(), (name, feature.getStatusString())
            assert "Touched" not in feature.State, name
            found[name] = [describe(feature.Shape), [round(x, 6) for x in feature.Placement.Matrix.A]]
        links = [prop for prop in doc.References.PropertiesList if "Link" in prop]
        assert len(links) > 150, len(links)
        for prop in links:
            feature, (name,) = getattr(doc.References, prop)
            assert prop.startswith(feature.Name)
            found[prop] = [name, feature.Shape.getElementMappedName(name)]
        return found

    saved = snapshot()
    for name in PART_SIZES:
        doc.getObject(name).touch()
    doc.recompute()
    assert same(snapshot(), saved)
    for name, volume in (("FilletStart", 999.24045), ("FilletEnd", 999.24045),
                         ("ChamferShort", 990), ("ChamferLong", 990)):
        assert math.isclose(doc.getObject(name).Shape.Volume, volume, abs_tol=1e-5), name

    doc.Box.Placement.Base = App.Vector(4, 5, 6)
    doc.FilletMany.Edges = [(1, 2, 1), (5, 1, 1), (9, 2, 2)]
    doc.ChamferMany.Edges = [(1, 2, 1), (5, 1, 1), (9, 2, 2)]
    doc.recompute()
    changed = snapshot()
    assert not same(changed, saved)
    path = Path.cwd() / "part-changed.FCStd"
    doc.saveAs(str(path))
    App.closeDocument(doc.Name)
    doc = App.openDocument(str(path))
    assert same(snapshot(), changed)

    shape = doc.Box.Shape
    edges = [shape.Edges[i] for i in (0, 4, 8)]
    scripts = [describe(result) for result in (
        shape.makeFillet(1, 2, edges), shape.makeFillet(1, edges),
        shape.makeChamfer(1, 2, edges), shape.makeChamfer(2, 1, edges), shape.makeChamfer(1, edges),
    )]
    App.closeDocument(doc.Name)
    baseline = folder / "part.json"
    if case == "off":
        baseline.write_text(json.dumps([saved, changed, scripts]))
    else:
        assert same([saved, changed, scripts], json.loads(baseline.read_text()))


def check_part_errors(case):
    """A modelling error keeps the last shape. A worker message must not hide the cause."""
    import FreeCAD as App

    doc = App.newDocument("PartErrors")
    box = doc.addObject("Part::Box", "Box")
    sphere = doc.addObject("Part::Sphere", "Sphere")
    doc.recompute()
    for kind in PART_KINDS:
        expected = kind + " construction failed" if case == "all" else ""
        feature = part_feature(doc, kind, box, [(1, 1, 1)])
        doc.recompute()
        previous = feature.Shape
        assert feature.isValid()
        for base, edges in ((box, [(1, 100, 100)]), (sphere, [(1, 0.3, 0.3)]),
                            (sphere, [(2, 0.3, 0.3)]), (sphere, [(3, 0.3, 0.3)])):
            feature.Base, feature.Edges = base, edges
            doc.recompute()
            status = feature.getStatusString()
            assert not feature.isValid() and expected in status, (kind, edges, status)
            assert "OCCT worker message" not in status
            assert feature.Shape.isSame(previous)
        feature.Base, feature.Edges = box, []
        doc.recompute()
        status = feature.getStatusString()
        assert not feature.isValid() and "no suitable edges" in status, (kind, status)
        feature.Edges = [(1, 2, 2)]
        doc.recompute()
        assert feature.isValid() and feature.Shape.Volume < previous.Volume

        make = "make" + kind
        assert expected in raised(lambda: getattr(box.Shape, make)(100, box.Shape.Edges[:1]))
        for edge in sphere.Shape.Edges:
            message = raised(lambda: getattr(sphere.Shape, make)(0.3, [edge]))
            assert "OCCT worker message" not in message, message
        assert "is not an edge" in raised(lambda: getattr(box.Shape, make)(1, box.Shape.Faces[:1]))
    App.closeDocument(doc.Name)


def check_part_cancellation(kind, cancel):
    import FreeCAD as App

    doc = App.newDocument("PartCancel")
    box = doc.addObject("Part::Box", "Box")
    doc.recompute()
    feature = part_feature(doc, kind, box, [(1, 1, 1)])
    doc.recompute()
    for after_reply in (False, True):
        previous, placement = feature.Shape, feature.Placement
        box.Placement.Base = App.Vector(3 + after_reply, 0, 0)
        box.recompute()
        feature.Edges = [(1, 2 + after_reply, 2 + after_reply)]
        assert cancel.cancelRecompute(feature, after_reply) == after_reply
        assert feature.getStatusString() == "User abort"
        assert feature.Shape.isSame(previous) and feature.Placement == placement
        doc.recompute()
        assert feature.isValid() and feature.Shape.Volume < previous.Volume
        assert math.isclose(feature.Shape.BoundBox.XMin, 3 + after_reply, abs_tol=1e-6)

    class Script:
        def recompute(self):
            getattr(box.Shape, "make" + kind)(1, box.Shape.Edges[:1])

    for after_reply in (False, True):
        assert "abort" in raised(lambda: cancel.cancelRecompute(Script(), after_reply)).lower()
    Script().recompute()
    App.closeDocument(doc.Name)


def check_part_missing(folder):
    import FreeCAD as App

    doc = saved_sources(folder)
    box = doc.Left
    for kind in PART_KINDS:
        feature = part_feature(doc, kind, box, [(1, 1, 1)])
        doc.recompute()
        assert not feature.isValid() and feature.Shape.isNull(), kind
        assert "Cannot start OCCT worker" in feature.getStatusString()
        message = raised(lambda: getattr(box.Shape, "make" + kind)(1, box.Shape.Edges[:1]))
        assert "Cannot start OCCT worker" in message, message
    App.closeDocument(doc.Name)


def check_part_crash():
    """Every crash must stay in its own operation. check_crash() installed the helper link."""
    import FreeCAD as App

    other = App.newDocument("Unsaved")
    marker = other.addObject("Part::Box", "Marker")
    marker.Length = 42
    other.recompute()
    untouched = marker.Shape
    doc = App.newDocument("PartRecovery")
    box = doc.addObject("Part::Box", "Box")
    doc.recompute()
    for kind in PART_KINDS:
        feature = part_feature(doc, kind, box, [(1, 1, 1)])
        doc.recompute()
        assert feature.isValid(), feature.getStatusString()
        previous, placement = feature.Shape, feature.Placement
        box.Placement.Base = box.Placement.Base + App.Vector(5, 0, 0)
        feature.Edges = [(1, 2, 1)]
        doc.recompute([box])
        source = box.Shape

        def script(source=source, kind=kind):
            return getattr(source, "make" + kind)(1, 2, source.Edges[:1])

        with crashing_helper():
            doc.recompute()
            assert "OCCT worker exited abnormally" in raised(script)
        assert not feature.isValid()
        assert "OCCT worker exited abnormally" in feature.getStatusString()
        assert feature.Shape.isSame(previous) and feature.Placement == placement
        assert marker.Length.Value == 42 and marker.Shape.isSame(untouched) and not other.FileName
        feature.touch()
        doc.recompute()
        assert feature.isValid() and feature.Shape.isValid()
        assert feature.Shape.Volume < previous.Volume
        assert math.isclose(feature.Shape.BoundBox.XMin, box.Placement.Base.x, abs_tol=1e-6)
        assert script().isValid()
    App.closeDocument(doc.Name)
    App.closeDocument(other.Name)


def crossed_lines():
    """Two squares that cross and a circle, so that the internals need split edges."""
    import FreeCAD as App
    import Part

    lines = []
    for x in (0, 3):
        points = [App.Vector(x + dx, x + dy, 0) for dx, dy in ((0, 0), (5, 0), (5, 5), (0, 5))]
        lines += [Part.LineSegment(a, b) for a, b in zip(points, points[1:] + points[:1])]
    return lines + [Part.Circle(App.Vector(1.5, 1.5, 0), App.Vector(0, 0, 1), 1)]


# One entry per Part feature outside the dress-ups: type, properties and the log name of its route.
# Strings that start with "@" name another object of the same document.
PART_ROUTES = {
    "Cut": ("Part::Cut", {"Base": "@Left", "Tool": "@Right"}, "Part boolean"),
    "CutRefined": ("Part::Cut", {"Base": "@Left", "Tool": "@Right", "Refine": True}, "Part boolean"),
    "CutCompound": ("Part::Cut", {"Base": "@Pair", "Tool": "@Rod"}, "Part boolean"),
    "CutByCompound": ("Part::Cut", {"Base": "@Rod", "Tool": "@Pair"}, "Part boolean"),
    "CutCompounds": ("Part::Cut", {"Base": "@Pair", "Tool": "@Rods"}, "Part boolean"),
    "Fuse": ("Part::Fuse", {"Base": "@Left", "Tool": "@Right"}, "Part boolean"),
    "Common": ("Part::Common", {"Base": "@Left", "Tool": "@Rod"}, "Part boolean"),
    "Section": ("Part::Section", {"Base": "@Left", "Tool": "@Rod"}, "Part boolean"),
    "SectionApprox": ("Part::Section",
                      {"Base": "@Left", "Tool": "@Rod", "Approximation": True}, "Part boolean"),
    "MultiFuse": ("Part::MultiFuse", {"Shapes": ["@Left", "@Right", "@Rod"]}, "Part boolean"),
    "MultiFuseCompound": ("Part::MultiFuse", {"Shapes": ["@Pair"], "Refine": True}, "Part boolean"),
    "MultiCommon": ("Part::MultiCommon", {"Shapes": ["@Left", "@Right"]}, "boolean"),
    "OffsetFace": ("Part::Offset2D", {"Source": "@Ring", "Value": 0.5}, "2D offset"),
    "OffsetFaceIn": ("Part::Offset2D", {"Source": "@Ring", "Value": -0.5}, "2D offset"),
    "OffsetFaceSharp": ("Part::Offset2D", {"Source": "@Ring", "Value": 0.5, "Join": 2},
                        "2D offset"),
    "OffsetFill": ("Part::Offset2D", {"Source": "@Ring", "Value": 0.5, "Fill": True}, "2D offset"),
    "OffsetCircle": ("Part::Offset2D", {"Source": "@Circle", "Value": 1.5}, "2D offset"),
    "OffsetOpen": ("Part::Offset2D", {"Source": "@Path", "Value": 1, "Mode": 0}, "2D offset"),
    "OffsetOpenFill": ("Part::Offset2D",
                       {"Source": "@Path", "Value": 1, "Mode": 0, "Fill": True}, "2D offset"),
    "OffsetTogether": ("Part::Offset2D",
                       {"Source": "@Outlines", "Value": 0.5, "Intersection": True}, "2D offset"),
    "Taper": ("Part::Extrusion", {"Base": "@Ring", "LengthFwd": 5, "TaperAngle": 5,
                                  "Solid": True}, "extrusion loft"),
    "TaperBoth": ("Part::Extrusion", {"Base": "@Ring", "LengthFwd": 5, "LengthRev": 3,
                                      "TaperAngle": -5, "TaperAngleRev": 4, "Solid": True},
                  "extrusion loft"),
    "TaperShell": ("Part::Extrusion", {"Base": "@Square", "LengthFwd": 5, "TaperAngle": 5},
                   "extrusion loft"),
    "TaperCircle": ("Part::Extrusion", {"Base": "@Circle", "LengthFwd": 5, "TaperAngle": 10,
                                        "Solid": True}, "extrusion offset"),
    "Loft": ("Part::Loft", {"Sections": ["@Low", "@High"], "Solid": True}, "loft"),
    "LoftRuled": ("Part::Loft", {"Sections": ["@Low", "@High", "@Top"], "Ruled": True}, "loft"),
    "LoftSmooth": ("Part::Loft", {"Sections": ["@Low", "@High", "@Top"], "Solid": True}, "loft"),
    "LoftClosed": ("Part::Loft", {"Sections": ["@Low", "@High", "@Side"], "Closed": True}, "loft"),
    "LoftPoint": ("Part::Loft", {"Sections": ["@Low", "@High", "@Tip"], "Solid": True}, "loft"),
    "LoftMixed": ("Part::Loft", {"Sections": ["@Low", "@Round"], "Solid": True}, "loft"),
    "Sweep": ("Part::Sweep", {"Sections": ["@Low"], "Spine": ("@Rail", []), "Solid": True}, "sweep"),
    "SweepFrenet": ("Part::Sweep", {"Sections": ["@Low"], "Spine": ("@Rail", ["Edge1", "Edge2"]),
                                    "Frenet": True}, "sweep"),
    "SweepRight": ("Part::Sweep", {"Sections": ["@Low"], "Spine": ("@Corner", []), "Solid": True,
                                   "Transition": 1}, "sweep"),
    "SweepRound": ("Part::Sweep", {"Sections": ["@Low"], "Spine": ("@Corner", []), "Solid": True,
                                   "Transition": 2}, "sweep"),
    "SweepSections": ("Part::Sweep", {"Sections": ["@Low", "@High"], "Spine": ("@Post", []),
                                      "Solid": True}, "sweep"),
    "Thickness": ("Part::Thickness", {"Faces": ("@Left", ["Face6"]), "Value": 1}, "thickness"),
    "ThicknessIn": ("Part::Thickness", {"Faces": ("@Left", ["Face6", "Face1"]), "Value": -1,
                                        "Join": 2}, "thickness"),
    "ThicknessRod": ("Part::Thickness", {"Faces": ("@Rod", ["Face2"]), "Value": -0.5},
                     "thickness"),
    "DesignThickness": ("PartDesign::Thickness", {"Base": ("@Left", ["Face6"]), "Value": 1},
                        "thickness"),
    "DesignThicknessBoth": ("PartDesign::Thickness", {"Base": ("@Left", ["Face6"]), "Value": 1,
                                                      "Mode": 2}, "thickness"),
    "DesignLoft": ("PartDesign::AdditiveLoft",
                   {"Profile": ("@LowSketch", [""]), "Sections": [("@HighSketch", [""])]}, "loft"),
    "DesignLoftCut": ("PartDesign::SubtractiveLoft",
                      {"BaseFeature": "@Block", "Profile": ("@LowSketch", [""]), "Ruled": True,
                       "Sections": [("@HighSketch", [""])]}, "loft"),
    "DesignLoftHole": ("PartDesign::AdditiveLoft",
                       {"Profile": ("@HollowLow", [""]), "Sections": [("@HollowHigh", [""])]},
                       "loft"),
    "DesignLoftCurved": ("PartDesign::AdditiveLoft",
                         {"Profile": ("@Wall", ["Face1"]), "Sections": [("@Side", [""])]}, "loft"),
    "DesignPipeHole": ("PartDesign::AdditivePipe",
                       {"Profile": ("@HollowLow", [""]), "Spine": ("@Rail", ["Edge1", "Edge2"])},
                       "pipe"),
    "DesignPipe": ("PartDesign::AdditivePipe",
                   {"Profile": ("@LowSketch", [""]), "Spine": ("@Rail", ["Edge1", "Edge2"])}, "pipe"),
    "DesignPipeFixed": ("PartDesign::AdditivePipe",
                        {"Profile": ("@LowSketch", [""]), "Spine": ("@Rail", ["Edge1", "Edge2"]),
                         "Mode": 1}, "pipe"),
    "DesignPipeFrenet": ("PartDesign::AdditivePipe",
                         {"Profile": ("@LowSketch", [""]), "Spine": ("@Corner", ["Edge1", "Edge2"]),
                          "Mode": 2, "Transition": 1}, "pipe"),
    "DesignPipeAuxiliary": ("PartDesign::AdditivePipe",
                            {"Profile": ("@LowSketch", [""]), "Spine": ("@Post", ["Edge1"]),
                             "Mode": 3, "AuxiliarySpine": ("@Guide", ["Edge1"])}, "pipe"),
    "DesignPipeBinormal": ("PartDesign::AdditivePipe",
                           {"Profile": ("@LowSketch", [""]), "Spine": ("@Rail", ["Edge1", "Edge2"]),
                            "Mode": 4, "Binormal": (0, 1, 0)}, "pipe"),
    "DesignPipeSections": ("PartDesign::AdditivePipe",
                           {"Profile": ("@LowSketch", [""]), "Spine": ("@Post", ["Edge1"]),
                            "Transformation": 1, "Sections": [("@HighSketch", [""])]}, "pipe"),
    "DesignPipeCut": ("PartDesign::SubtractivePipe",
                      {"BaseFeature": "@Block", "Profile": ("@LowSketch", [""]),
                       "Spine": ("@Rail", ["Edge1", "Edge2"])}, "pipe"),
    "DesignHelix": ("PartDesign::AdditiveHelix",
                    {"Profile": ("@CoilSketch", [""]), "ReferenceAxis": ("@CoilSketch", ["V_Axis"]),
                     "Mode": 0, "Pitch": 6, "Height": 12}, "helix"),
    "DesignThread": ("PartDesign::Hole",
                     {"BaseFeature": "@Block", "Profile": ("@Spot", [""]), "Threaded": True,
                      "ThreadType": 1, "ThreadSize": "M6x1.0", "ModelThread": True, "DepthType": 0,
                      "Depth": 4, "ThreadDepthType": 0}, "thread"),
    "DesignDraft": ("PartDesign::Draft",
                    {"Base": ("@Left", ["Face1", "Face3"]), "Angle": 5,
                     "NeutralPlane": ("@Left", ["Face5"])}, "draft"),
    "DesignDraftReversed": ("PartDesign::Draft",
                            {"Base": ("@Left", ["Face2"]), "Angle": 3, "Reversed": True,
                             "NeutralPlane": ("@Left", ["Face6"])}, "draft"),
    "DesignDefeaturing": ("PartDesign::Defeaturing", {"Base": ("@Notched", ["Face3"])},
                          "defeaturing"),
    "DesignPadUpTo": ("PartDesign::Pad",
                      {"Profile": ("@LowSketch", [""]), "Type": "UpToFace",
                       "UpToFace": ("@Roof", ["Face1"])}, "extrusion up to"),
    "DesignPadUpToMany": ("PartDesign::Pad",
                          {"BaseFeature": "@Block", "Profile": ("@Dots", [""]), "Type": "UpToFace",
                           "AllowMultiFace": True, "UpToFace": ("@Cover", ["Face1"])}, "extrusion up to"),
    "DesignPadUpToBase": ("PartDesign::Pad",
                          {"BaseFeature": "@Block", "Profile": ("@Spot", [""]), "Type": "UpToFace",
                           "UpToFace": ("@Cover", ["Face1"])}, "extrusion up to"),
    "DesignPocketUpTo": ("PartDesign::Pocket",
                         {"BaseFeature": "@Block", "Profile": ("@Spot", [""]), "Type": "UpToFace",
                          "UpToFace": ("@Roof", ["Face1"])}, "extrusion up to"),
    "DesignRevolutionUpTo": ("PartDesign::Revolution",
                             {"Profile": ("@CoilSketch", [""]), "Type": "UpToFace",
                              "ReferenceAxis": ("@CoilSketch", ["V_Axis"]),
                              "BaseFeature": "@Block", "UpToFace": ("@Block", ["Face5"])},
                             "revolution up to"),
    "Prism": ("Part::Extrusion", {"Base": "@Ring", "LengthFwd": 5}, "prism"),
    "PrismBoth": ("Part::Extrusion", {"Base": "@Hole", "LengthFwd": 5, "LengthRev": 3, "Solid": True},
                  "prism"),
    "PrismEdges": ("Part::Extrusion", {"Base": "@Rail", "LengthFwd": 5, "Dir": (0, 1, 0)}, "prism"),
    "DesignPad": ("PartDesign::Pad", {"Profile": ("@LowSketch", [""]), "Length": 5}, "prism"),
    "DesignPadBoth": ("PartDesign::Pad", {"BaseFeature": "@Block", "Profile": ("@Dots", [""]),
                                          "SideType": "Two sides", "Length": 5, "Length2": 3},
                      "prism"),
    "DesignPocket": ("PartDesign::Pocket", {"BaseFeature": "@Block", "Profile": ("@Spot", [""]),
                                            "Length": 5}, "prism"),
    "Revolve": ("Part::Revolution", {"Source": "@Wall", "Axis": (0, 1, 0), "Base": (20, 0, 0),
                                     "Angle": 90, "Solid": True}, "revolution"),
    "RevolveFull": ("Part::Revolution", {"Source": "@Square", "Axis": (0, 1, 0), "Angle": 360,
                                         "Solid": True}, "revolution"),
    "DesignRevolution": ("PartDesign::Revolution",
                         {"Profile": ("@CoilSketch", [""]), "Angle": 120,
                          "ReferenceAxis": ("@CoilSketch", ["V_Axis"])}, "revolution"),
    "DesignGroove": ("PartDesign::Groove",
                     {"BaseFeature": "@Block", "Profile": ("@CoilSketch", [""]), "Angle": 360,
                      "ReferenceAxis": ("@CoilSketch", ["V_Axis"])}, "revolution"),
    "DesignHole": ("PartDesign::Hole", {"BaseFeature": "@Block", "Profile": ("@Spot", [""]),
                                        "Diameter": 2, "DepthType": 0, "Depth": 4}, "revolution"),
    "Mirror": ("Part::Mirroring", {"Source": "@Left", "Normal": (1, 2, 0), "Base": (3, 0, 0)},
               "named transform"),
    "MirrorPlaced": ("Part::Mirroring", {"Source": "@Rod", "Normal": (1, 2, 0)}, "named transform"),
    "DesignMirrored": ("PartDesign::Mirrored",
                       {"BaseFeature": "@Block", "TransformMode": "Whole shape",
                        "MirrorPlane": ("@Block", ["Face1"])}, "transform"),
    "Scale": ("Part::Scale", {"Base": "@Notched", "UniformScale": 2.5}, "transform"),
    "ScaleXYZ": ("Part::Scale", {"Base": "@Notched", "Uniform": False, "XScale": 2, "YScale": 0.5,
                                 "ZScale": 1.5}, "transform"),
    "Box": ("Part::Box", {"Length": 3}, "primitive"),
    "Cylinder": ("Part::Cylinder", {"Angle": 200}, "primitive"),
    "CylinderOblique": ("Part::Cylinder", {"FirstAngle": 20, "SecondAngle": 10}, "primitive"),
    "Cone": ("Part::Cone", {"Angle": 100}, "primitive"),
    "ConeEven": ("Part::Cone", {"Radius1": 3, "Radius2": 3}, "primitive"),
    "Sphere": ("Part::Sphere", {"Angle1": -30, "Angle3": 270}, "primitive"),
    "Ellipsoid": ("Part::Ellipsoid", {"Radius3": 3}, "primitive"),
    "Torus": ("Part::Torus", {"Angle1": -90, "Angle2": 120, "Angle3": 200}, "primitive"),
    "RegularPrism": ("Part::Prism", {"Polygon": 5, "FirstAngle": 10}, "primitive"),
    "Wedge": ("Part::Wedge", {"X2max": 6}, "primitive"),
    "Helix": ("Part::Helix", {"Height": 4, "Angle": 5}, "primitive"),
    "Spiral": ("Part::Spiral", {"Rotations": 3}, "primitive"),
    **{"Design" + kind: ("PartDesign::Additive" + kind, {}, "primitive")
       for kind in ("Box", "Cylinder", "Cone", "Sphere", "Ellipsoid", "Torus", "Prism", "Wedge")},
    # The refinement is a part of the request of the feature.
    "FuseRefined": ("Part::Fuse", {"Base": "@Block", "Tool": "@Next", "Refine": True}, "joined refine"),
    "MultiFuseRefined": ("Part::MultiFuse", {"Shapes": ["@Block", "@Next"], "Refine": True},
                         "joined refine"),
    "MultiCommonRefined": ("Part::MultiCommon", {"Shapes": ["@Split", "@Block"], "Refine": True},
                           "joined refine"),
    "RefineSplit": ("Part::Refine", {"Source": "@Split"}, "repair"),
    "Sew": ("Surface::Sewing", {"ShapeList": [("@Split", tuple(f"Face{i}" for i in range(1, 6)))]},
            "repair"),
    "DesignBoxRefined": ("PartDesign::AdditiveBox",
                  {"BaseFeature": "@Next", "Length": 14, "Width": 12, "Height": 12,
                   "Placement.Base": (-6, -6, 0), "Refine": True}, "joined refine"),
    "DesignBoxCut": ("PartDesign::SubtractiveBox",
                     {"BaseFeature": "@Split", "Length": 3, "Width": 30, "Height": 3,
                      "Placement.Base": (-6, -10, 0), "Refine": True}, "joined refine"),
    "DesignPadRefined": ("PartDesign::Pad", {"BaseFeature": "@Split", "Profile": ("@Spot", [""]),
                                      "Length": 3, "Refine": True}, "joined refine"),
    "DesignPocketRefined": ("PartDesign::Pocket", {"BaseFeature": "@Split", "Profile": ("@Spot", [""]),
                                            "Length": 3, "Refine": True}, "joined refine"),
    "DesignHoleRefined": ("PartDesign::Hole", {"BaseFeature": "@Split", "Profile": ("@Spot", [""]),
                                        "Diameter": 2, "DepthType": 0, "Depth": 4, "Refine": True},
                   "joined refine"),
    "DesignGrooveRefined": ("PartDesign::Groove",
                     {"BaseFeature": "@Split", "Profile": ("@CoilSketch", [""]), "Angle": 180,
                      "ReferenceAxis": ("@CoilSketch", ["V_Axis"]), "Refine": True}, "joined refine"),
    "DesignLoftRefined": ("PartDesign::SubtractiveLoft",
                          {"BaseFeature": "@Split", "Profile": ("@LowSketch", [""]),
                           "Sections": [("@HighSketch", [""])], "Refine": True}, "joined refine"),
    "DesignPipeRefined": ("PartDesign::SubtractivePipe",
                          {"BaseFeature": "@Split", "Profile": ("@LowSketch", [""]),
                           "Spine": ("@Rail", ["Edge1", "Edge2"]), "Refine": True}, "joined refine"),
    "DesignHelixCut": ("PartDesign::SubtractiveHelix",
                       {"BaseFeature": "@Split", "Profile": ("@CoilSketch", [""]),
                        "ReferenceAxis": ("@CoilSketch", ["V_Axis"]), "Mode": 0, "Pitch": 6,
                        "Height": 12, "Refine": True}, "joined refine"),
    "DesignFillet": ("PartDesign::Fillet", {"Base": ("@Split", ["Edge1"]), "Radius": 1,
                                            "Refine": True}, "joined refine"),
    "DesignChamfer": ("PartDesign::Chamfer", {"Base": ("@Split", ["Edge1"]), "Size": 1,
                                              "Refine": True}, "joined refine"),
    "DesignThicknessRefined": ("PartDesign::Thickness",
                               {"Base": ("@Left", ["Face6"]), "Value": 1, "Refine": True}, "refine"),
    "DesignBoolean": ("PartDesign::Boolean", {"BaseFeature": "@Split", "Group": ["@Next"],
                                              "Type": "Fuse", "Refine": True}, "joined refine"),
    "DesignPattern": ("PartDesign::LinearPattern",
                      {"BaseFeature": "@Split", "TransformMode": "Whole shape",
                       "Direction": ("@CoilSketch", ["H_Axis"]), "Length": 12, "Occurrences": 2,
                       "Refine": True}, "refine"),
    "DesignBinder": ("PartDesign::SubShapeBinder", {"Support": [("@Split", ("",))], "Refine": True},
                     "refine"),
    **{"Face" + kind: ("Part::Face", {"Sources": ["@Frame", "@Hole"],
                                      "FaceMakerClass": "Part::FaceMaker" + kind}, "face maker")
       for kind in ("Bullseye", "Cheese", "Extrusion", "Ring", "Unified", "BuildFace")},
    "FaceSimple": ("Part::Face", {"Sources": ["@Frame", "@Square"],
                                  "FaceMakerClass": "Part::FaceMakerSimple"}, "face maker"),
    "FaceCompounds": ("Part::Face", {"Sources": ["@Nested"],
                                     "FaceMakerClass": "Part::FaceMakerBullseye"}, "face maker"),
    "FaceTouching": ("Part::Face", {"Sources": ["@Frame", "@Hole", "@Beside"],
                                    "FaceMakerClass": "Part::FaceMakerRing"}, "face maker"),
    "Extrude": ("Part::Extrusion", {"Base": "@Frame", "LengthFwd": 5, "Solid": True}, "face maker"),
    "DesignPadFaces": ("PartDesign::Pad", {"Profile": ("@HollowLow", [""]), "Length": 5}, "face maker"),
    "DesignPadTouching": ("PartDesign::Pad", {"Profile": ("@Touching", [""]), "Length": 5},
                          "face maker"),
    "DesignLoftFallback": ("PartDesign::AdditiveLoft",
                           {"Profile": ("@Tile", [""]), "Sections": [("@Saddle", [""])]}, "loft"),
    "DesignPipeFallback": ("PartDesign::AdditivePipe",
                           {"Profile": ("@Crooked", ["Face1"]), "Spine": ("@Post", ["Edge1"])},
                           "filled face"),
    "DesignPocketFaces": ("PartDesign::Pocket", {"BaseFeature": "@Block", "Profile": ("@Dots", [""]),
                                            "Length": 5}, "face maker"),
    "DesignHoleFaces": ("PartDesign::Hole", {"BaseFeature": "@Block", "Profile": ("@Spot", [""]),
                                        "Diameter": 2, "Depth": 4}, "hole profile"),
    "DesignBinderFaces": ("PartDesign::SubShapeBinder", {"Support": [("@Frame", [""]), ("@Hole", [""])]},
                     "face maker"),
    "DesignBinderOffset": ("PartDesign::SubShapeBinder",
                           {"Support": [("@Frame", [""])], "MakeFace": False, "Offset": 1},
                           "2D offset"),
    "Sketch": ("Sketcher::SketchObject", {"Geometry": crossed_lines}, "wire joiner"),
    "Ruled": ("Part::RuledSurface", {"Curve1": ("@LowSketch", ["Edge1"]), "Curve2": ("@HighSketch", ["Edge3"])},
              "ruled surface"),
    "RuledWires": ("Part::RuledSurface", {"Curve1": ("@LowSketch", [""]), "Curve2": ("@Bent", [""])},
                   "ruled surface"),
    "Projected": ("Part::ProjectOnSurface",
                  {"SupportFace": ("@Slope", ["Face1"]), "Projection": [("@Crate", "Face6")],
                   "Height": 2}, "projection on surface"),
    "ProjectedFaces": ("Part::ProjectOnSurface",
                       {"SupportFace": ("@Slope", ["Face1"]), "Projection": [("@Washer", "Face1")],
                        "Mode": "Faces", "Offset": 1}, "projection on surface"),
    "ProjectedEdges": ("Part::ProjectOnSurface",
                       {"SupportFace": ("@Tilted", ["Face1"]), "Projection": [("@Low", "Edge1")],
                        "Mode": "Edges"}, "projection on surface"),
    "Filling": ("Surface::Filling",
                {"BoundaryEdges": [("@Bent", [f"Edge{i}" for i in (1, 2, 3, 4)])]}, "filling"),
    "FillingSupported": ("Surface::Filling",
                         {"BoundaryEdges": [("@Left", ["Edge1", "Edge2", "Edge3", "Edge4"])],
                          "BoundaryFaces": ["Face1"] * 4, "BoundaryOrder": [1] * 4,
                          "Points": ("@Left", ["Vertex1"])}, "filling"),
    "FillingFree": ("Surface::Filling",
                    {"BoundaryEdges": [("@Bent", [f"Edge{i}" for i in (1, 2, 3, 4)])],
                     "UnboundEdges": [("@Rib", "Edge1")], "FreeFaces": [("@Wall", "Face1")],
                     "FreeOrder": [0]}, "filling"),
    "FillingInitial": ("Surface::Filling",
                       {"BoundaryEdges": [("@Bent", [f"Edge{i}" for i in (1, 2, 3, 4)])],
                        "InitialFace": ("@Roof", ["Face1"])}, "filling"),
    "Boundary": ("Surface::GeomFillSurface",
                 {"BoundaryList": [("@Bent", [f"Edge{i}" for i in (1, 2, 3, 4)])],
                  "ReversedList": [False] * 4}, "boundary surface"),
    "BoundaryBezier": ("Surface::GeomFillSurface",
                       {"BoundaryList": [("@Beziers", ["Edge1", "Edge2"])], "FillType": "Curved",
                        "ReversedList": [False, False]}, "boundary surface"),
    "BoundaryReversed": ("Surface::GeomFillSurface",
                         {"BoundaryList": [("@Beziers", ["Edge1", "Edge2"])],
                          "ReversedList": [True, False]}, "boundary surface"),
    "Sections": ("Surface::Sections", {"NSections": [("@Low", ["Edge1"]), ("@High", ["Edge1"]),
                                                     ("@Top", ["Edge1"])]}, "sections"),
    "Extended": ("Surface::Extend", {"Face": ("@Wall", ["Face1"]), "ExtendUPos": 0.1},
                 "extended face"),
}
TOOL_REFINED = ("DesignPadRefined", "DesignPocketRefined", "DesignGrooveRefined")
SINGLE_MODES = ("boolean", "pipe", "fillet", "chamfer", "refine", "repair", "primitive", "transform",
                "revolution", "extrusion", "face", "surface", "import", "export", "script",
                "techdraw", "mesh")
# These results have no element names of their own in OFF either.
UNNAMED = ("OffsetCircle", "DesignHelix", "RefineSplit", "Sew", "Scale", "ScaleXYZ", "MirrorPlaced",
           "Projected", "ProjectedFaces", "ProjectedEdges", "Filling", "FillingSupported", "FillingFree",
           "FillingInitial", "Boundary", "BoundaryBezier", "BoundaryReversed", "Sections", "Extended",
           *(name for name, (kind, _, route) in PART_ROUTES.items()
             if route == "primitive" or kind == "Part::Face"))
# OCCT gives these results another element order in each local run. Names and geometry are the same.
UNORDERED = ("Thickness",)
# OCCT also gives other names here in each local run, so only the geometry is comparable.
RENAMED = ("DesignDefeaturing",)


# FreeCAD makes duplicate names unique with a random number. A hashed name keeps only its length.
DUPLICATE = re.compile(";D[0-9a-f]*(?=;|$)(;:H[0-9a-f]+:[0-9a-f]+)?")


def resolve_name(shape, name):
    """Write the hashed parts in full, because they can hide a random number."""
    while found := re.search("#([0-9a-f]+)", name):
        name = name.replace(found[0], shape.Hasher.getID(int(found[1], 16)).Data)
    return name


def stable_names(shape, names):
    """Remove the random numbers. Several elements can then have the same name."""
    found = {}
    for name, item in names.items():
        name = resolve_name(shape, name)
        if DUPLICATE.search(name):
            name = re.sub("(;:H-?[0-9a-f]+):[0-9a-f]+", r"\1", DUPLICATE.sub(";D", name))
        found.setdefault(name, []).append(item)
    return {name: sorted(items) for name, items in found.items()}


def route_sources(doc):
    import FreeCAD as App
    import Part

    left = doc.addObject("Part::Box", "Left")
    right = doc.addObject("Part::Box", "Right")
    right.Placement = App.Placement(App.Vector(4, 3, 2), App.Rotation(App.Vector(1, 2, 3), 20))
    rod = doc.addObject("Part::Cylinder", "Rod")
    rod.Radius, rod.Height = 3, 30
    rod.Placement = App.Placement(App.Vector(5, 5, -5), App.Rotation(App.Vector(1, 0, 0), 10))
    pair = doc.addObject("Part::Compound", "Pair")
    pair.Links = [left, right]
    bar = doc.addObject("Part::Cylinder", "Bar")
    bar.Radius, bar.Height = 2, 30
    bar.Placement = App.Placement(App.Vector(-5, 5, 5), App.Rotation(App.Vector(0, 1, 0), 80))
    rods = doc.addObject("Part::Compound", "Rods")
    rods.Links = [rod, bar]
    circle = doc.addObject("Part::Circle", "Circle")
    circle.Radius = 3
    circle.Placement = right.Placement
    # Check the routes of the sources too. A broken worker needs saved sources, see saved_sources().
    ring = doc.addObject("Part::Face", "Ring")
    ring.FaceMakerClass = "Part::FaceMakerBullseye"
    frame = doc.addObject("Part::Feature", "Frame")
    frame.Shape = Part.makePolygon([App.Vector(*xy, 0) for xy in
                                    ((0, 0), (10, 0), (10, 10), (0, 10), (0, 0))])
    hole = doc.addObject("Part::Feature", "Hole")
    hole.Shape = Part.makePolygon([App.Vector(*xy, 0) for xy in
                                   ((3, 3), (6, 3), (6, 6), (3, 6), (3, 3))])
    ring.Sources = [frame, hole]
    nested = doc.addObject("Part::Compound", "Nested")
    nested.Links = [frame, doc.addObject("Part::Compound", "Inner")]
    nested.Links[1].Links = [hole]
    beside = doc.addObject("Part::Feature", "Beside")
    beside.Shape = Part.makePolygon([App.Vector(*xy, 0) for xy in
                                     ((6, 4), (8, 4), (8, 5), (6, 5), (6, 4))])
    path = doc.addObject("Part::Feature", "Path")
    path.Shape = Part.makePolygon([App.Vector(0, 0, 0), App.Vector(10, 0, 0),
                                   App.Vector(10, 8, 0), App.Vector(3, 9, 0)])
    square = doc.addObject("Part::Feature", "Square")
    square.Shape = Part.makePolygon([App.Vector(20, 0, 0), App.Vector(25, 0, 0),
                                     App.Vector(25, 5, 0), App.Vector(20, 0, 0)])
    other = doc.addObject("Part::Feature", "Other")
    other.Shape = Part.makePolygon([App.Vector(30, 0, 0), App.Vector(35, 0, 0),
                                    App.Vector(35, 5, 0), App.Vector(30, 0, 0)])
    outlines = doc.addObject("Part::Compound", "Outlines")
    outlines.Links = [square, other]

    def outline(name, z, size, turn=0):
        item = doc.addObject("Part::Feature", name)
        corners = [App.Vector(*xy, 0) * size for xy in ((-1, -1), (1, -1), (1, 1), (-1, 1), (-1, -1))]
        item.Shape = Part.makePolygon(corners)
        item.Placement = App.Placement(App.Vector(0, 0, z), App.Rotation(turn, 0, 0))
        return item

    outline("Low", 0, 2)
    outline("High", 10, 1, 15)
    outline("Top", 18, 1.5)
    side = outline("Side", 5, 1)
    side.Placement = App.Placement(App.Vector(15, 0, 5), App.Rotation(App.Vector(0, 1, 0), 120))
    tip = doc.addObject("Part::Vertex", "Tip")
    tip.Z = 20
    circle = doc.addObject("Part::Circle", "Round")
    circle.Radius, circle.Placement.Base = 1.5, App.Vector(0, 0, 10)
    rail = doc.addObject("Part::Feature", "Rail")
    rail.Shape = Part.Wire([
        Part.makeLine((0, 0, 0), (0, 0, 10)),
        Part.Arc(App.Vector(0, 0, 10), App.Vector(6 - 18**0.5, 0, 10 + 18**0.5),
                 App.Vector(6, 0, 16)).toShape()])
    corner = doc.addObject("Part::Feature", "Corner")
    corner.Shape = Part.makePolygon([App.Vector(0, 0, 0), App.Vector(0, 0, 10), App.Vector(9, 0, 14)])
    post = doc.addObject("Part::Feature", "Post")
    post.Shape = Part.Wire(Part.makeLine((0, 0, 0), (0, 0, 10)))
    guide = doc.addObject("Part::Feature", "Guide")
    guide.Shape = Part.Wire(Part.makeLine((5, 0, 0), (4, 3, 10)))
    block = doc.addObject("Part::Box", "Block")
    block.Length = block.Width = block.Height = 12
    block.Placement.Base = App.Vector(-6, -6, 0)

    for name, z, size, offset in (("LowSketch", 0, 2, 0), ("HighSketch", 10, 1, 0),
                                  ("CoilSketch", 0, 1, 6)):
        sketch = doc.addObject("Sketcher::SketchObject", name)
        points = [App.Vector(x * size + offset, y * size, 0)
                  for x, y in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        for start, end in zip(points, points[1:] + points[:1]):
            sketch.addGeometry(Part.LineSegment(start, end))
        sketch.Placement.Base = App.Vector(0, 0, z)
    for name, z, size in (("HollowLow", 0, 2), ("HollowHigh", 10, 1.5)):
        sketch = doc.addObject("Sketcher::SketchObject", name)
        for radius in (size, size / 2):
            sketch.addGeometry(Part.Circle(App.Vector(0, 0, 0), App.Vector(0, 0, 1), radius))
        sketch.Placement.Base = App.Vector(0, 0, z)
    wall = doc.addObject("Part::Feature", "Wall")
    wall.Shape = Part.makeCylinder(10, 3, App.Vector(0, 0, 3), App.Vector(0, 0, 1), 30).Faces[0]
    spot = doc.addObject("Sketcher::SketchObject", "Spot")
    spot.addGeometry(Part.Circle(App.Vector(0, 0, 0), App.Vector(0, 0, 1), 1))
    spot.Placement.Base = App.Vector(0, 0, 12)
    dots = doc.addObject("Sketcher::SketchObject", "Dots")
    dots.Placement.Base = App.Vector(0, 0, 12)
    for x in (-3, 0, 3):
        dots.addGeometry(Part.Circle(App.Vector(x, 0, 0), App.Vector(0, 0, 1), 1))
    beside = doc.addObject("Part::Box", "Next")
    beside.Length = beside.Width = beside.Height = 12
    beside.Placement.Base = App.Vector(6, -6, 0)
    # A box whose faces are cut in two, so that a refinement changes it.
    split = doc.addObject("Part::Feature", "Split")
    rim = [App.Vector(*xy, 0) for xy in ((-6, -6), (0, -6), (6, -6), (6, 6), (0, 6), (-6, 6))]
    split.Shape = Part.Face(Part.makePolygon(rim + rim[:1])).extrude(App.Vector(0, 0, 12))
    corners = [App.Vector(*xy, 0) for xy in ((0, 0), (10, 0), (10, 7), (7, 10), (0, 10))]
    notched = doc.addObject("Part::Feature", "Notched")
    notched.Shape = Part.Face(Part.makePolygon(corners + corners[:1])).extrude(App.Vector(0, 0, 8))
    for name, z in (("Roof", 8), ("Cover", 18)):
        plane = doc.addObject("Part::Feature", name)
        plane.Shape = Part.makePlane(40, 40, App.Vector(-20, -20, 0))
        plane.Placement = App.Placement(App.Vector(0, 0, z), App.Rotation(App.Vector(1, 0, 0), 10))
    # A projection orders its elements by the last digits and the tolerances of its sources. A local
    # Boolean raises the tolerances of its arguments, so these sources belong to the projections only.
    slope = doc.addObject("Part::Feature", "Slope")
    slope.Shape = Part.Face(Part.makePolygon([App.Vector(*xyz) for xyz in (
        (-20, -20, 4), (20, -20, 4), (20, 20, 12), (-20, 20, 12), (-20, -20, 4))]))
    doc.addObject("Part::Feature", "Crate").Shape = Part.makeBox(12, 12, 12, App.Vector(-6, -6, 0))
    washer = doc.addObject("Part::Feature", "Washer")
    washer.Shape = Part.Face([frame.Shape.copy(), hole.Shape.copy()], "Part::FaceMakerBullseye")
    tilted = doc.addObject("Part::Feature", "Tilted")
    tilted.Shape = Part.makeCylinder(30, 60, App.Vector(0, -30, 0), App.Vector(0, 1, 0), 180)
    bent = doc.addObject("Part::Feature", "Bent")
    bent.Shape = Part.makePolygon([App.Vector(*xyz) for xyz in
                                   ((0, 0, 0), (9, 0, 2), (10, 8, 0), (1, 9, 3), (0, 0, 0))])
    # Three wires with shared edges
    touching = doc.addObject("Sketcher::SketchObject", "Touching")
    for low, high in (((0, 0), (10, 10)), ((3, 3), (6, 6)), ((6, 3), (8, 6))):
        points = [App.Vector(*xy, 0) for xy in (low, (high[0], low[1]), high, (low[0], high[1]))]
        for start, end in zip(points, points[1:] + points[:1]):
            touching.addGeometry(Part.LineSegment(start, end))

    # No plane goes through the second wire, so the loft must try more than one face maker.
    for name, z, step in (("Tile", 0, 0), ("Saddle", 6, 2)):
        doc.addObject("Part::Feature", name).Shape = Part.makePolygon([App.Vector(*xyz) for xyz in (
            (0, 0, z), (4, 0, z + step), (4, 4, z), (0, 4, z + step), (0, 0, z))])
    # Five edges are too many for a B-spline face, so the pipe must use a filled face.
    crooked = doc.addObject("Part::Feature", "Crooked")
    crooked.Shape = Part.makeFilledFace(Part.makePolygon([App.Vector(*xyz) for xyz in (
        (0, 0, 0), (3, 0, 0.5), (4, 2, 0), (2, 4, 0.5), (0, 3, 0), (0, 0, 0))]).Edges)
    doc.addObject("Part::Feature", "Rib").Shape = Part.makeLine((3, 3, 2), (6, 5, 3))
    curves = []
    for poles in (((0, 0, 0), (3, -2, 4), (8, 0, 1)), ((8, 0, 1), (4, 6, -1), (0, 0, 0))):
        curve = Part.BezierCurve()
        curve.setPoles([App.Vector(*pole) for pole in poles])
        curves.append(curve.toShape())
    doc.addObject("Part::Feature", "Beziers").Shape = Part.makeCompound(curves)
    doc.recompute()


def saved_sources(folder, save=False):
    """The sources need the worker. Open the shapes that OFF built where it is missing."""
    import FreeCAD as App

    path = folder / "sources.FCStd"
    if save:
        doc = App.newDocument("Sources")
        route_sources(doc)
        doc.saveAs(str(path))
        App.closeDocument(doc.Name)
        return None
    return App.openDocument(str(path))


def route_feature(doc, name):
    import FreeCAD as App

    def value(item):
        if callable(item):
            return item()
        if isinstance(item, (list, tuple)):
            return type(item)(value(x) for x in item)
        return doc.getObject(item[1:]) if isinstance(item, str) and item[:1] == "@" else item

    kind, properties, _ = PART_ROUTES[name]
    feature = doc.addObject(kind, name)
    if hasattr(feature, "Refine"):
        feature.Refine = False
    if kind == "Part::Extrusion":
        feature.DirMode = "Custom"
        feature.Dir = (0, 0, 1)
    for key, item in properties.items():
        if key == "Placement.Base":
            feature.Placement.Base = App.Vector(*item)
        else:
            setattr(feature, key, value(item))
    return feature


# Together with the box, the circle and the rod, these are inputs of every route.
MOVED = ("Path", "Square", "Hole", "Low", "LowSketch", "CoilSketch", "HollowLow", "Wall", "Spot", "Dots",
         "Notched", "Next", "Split", "Bent", "Beziers", "Beside", "Tilted",
         "Crate", "Washer")


def route_move(doc, step):
    """Change the shared inputs, so that every route must compute a new result."""
    doc.Left.Length = 10 + step
    doc.Circle.Radius = 3 + step
    doc.Rod.Height = 30 + step
    for name in MOVED:
        doc.getObject(name).Placement.Base.x += 0.1 * step
        doc.getObject(name).touch()
    doc.recompute()


def face_scripts(doc):
    """The faces, projections and surfaces of the Python API, and the texts of their errors."""
    import FreeCAD as App
    import Part

    frame, hole, bent = doc.Frame.Shape, doc.Hole.Shape, doc.Bent.Shape
    tilted, wall = doc.Tilted.Shape.Faces[0], doc.Wall.Shape
    curve = Part.BSplineCurve([App.Vector(0, 0, 0), App.Vector(3, 1, 2), App.Vector(9, 0, 0)]).toShape()
    calls = {
        "faceWire": lambda: Part.Face(frame),
        "faceWires": lambda: Part.Face([frame, hole]),
        "faceOnFace": lambda: Part.Face(Part.Face(frame), hole),
        "faceOnSurface": lambda: Part.Face(Part.Plane(), frame),
        "faceOnSurfaceWires": lambda: Part.Face(Part.Plane(), [frame]),
        "faceBent": lambda: Part.Face(bent),
        "faceBentWires": lambda: Part.Face([bent]),
        "faceOpen": lambda: Part.Face(doc.Path.Shape, "Part::FaceMakerSimple"),
        "faceEmpty": lambda: Part.makeFace([], "Part::FaceMakerBullseye"),
        **{"make" + kind: lambda kind=kind: Part.makeFace([frame, hole], "Part::FaceMaker" + kind)
           for kind in ("Bullseye", "Cheese", "Extrusion", "Ring", "Unified", "BuildFace", "Simple")},
        **{"bent" + kind: lambda kind=kind: Part.makeFace([bent], "Part::FaceMaker" + kind)
           for kind in ("Bullseye", "Cheese", "Extrusion", "Ring", "Unified", "BuildFace", "Simple")},
        "touching": lambda: Part.makeFace([frame, hole, doc.Beside.Shape], "Part::FaceMakerRing"),
        **{"nested" + kind: lambda kind=kind: Part.makeFace([doc.Nested.Shape], "Part::FaceMaker" + kind)
           for kind in ("Bullseye", "Cheese", "Extrusion", "Ring", "Unified", "BuildFace", "Simple")},
        "joinedHoles": lambda: Part.makeFace(doc.Touching.Shape, "Part::FaceMakerRing"),
        "filled": lambda: Part.makeFilledFace(bent.Edges),
        "filledClosed": lambda: Part.makeFilledSurface([Part.makeCircle(5)]),
        "filledSurface": lambda: Part.makeFilledSurface(bent.Edges),
        "filledCurve": lambda: Part.makeFilledFace([curve]),
        "ruled": lambda: Part.makeRuledSurface(bent.Edges[0], bent.Edges[2]),
        "evolvedWire": lambda: frame.Wires[0].makeEvolved(
            Profile=Part.Wire(Part.makeLine((0, 0, 0), (0, 1, 2))), Join=0),
        "evolved": lambda: frame.makeEvolved(
            Part.Wire(Part.makeLine((0, 0, 0), (0, 1, 2))), 0),
        "parallel": lambda: tilted.makeParallelProjection(hole, App.Vector(0, 0, 1)),
        "perspective": lambda: tilted.makePerspectiveProjection(hole, App.Vector(0, 0, -50)),
        "parallelNull": lambda: tilted.makeParallelProjection(hole, App.Vector(0, 0, 0)),
    }
    found = {}
    for name, call in calls.items():
        try:
            found[name] = describe(call())
        except Exception as error:
            found[name] = [type(error).__name__, str(error), {}]
    for name in ("evolvedWire", "evolved"):
        # OCCT gives the unnamed elements of an evolved shape another order in each local call.
        if len(found[name]) > 3:
            found[name][-1] = {"": sorted([item[1], *item[3:]] for item in found[name][-1].values())}
    return found


def face_errors():
    """The status texts of features that cannot make their result."""
    import FreeCAD as App
    import Part

    doc = App.newDocument("FaceErrors")
    V = App.Vector

    def add(name, shape):
        doc.addObject("Part::Feature", name).Shape = shape
        return doc.getObject(name)

    path = add("Path", Part.makePolygon([V(0, 0, 0), V(9, 0, 0), V(9, 5, 0)]))
    bent = add("Bent", Part.makePolygon([V(0, 0, 0), V(9, 0, 2), V(10, 8, 0), V(1, 9, 3), V(0, 0, 0)]))
    plane = add("Plane", Part.makePlane(10, 10))
    apart = add("Apart", Part.makeCompound([Part.makeLine((x, 0, 0), (x + 1, 5, 0)) for x in (0, 9, 20)]))
    sketch = doc.addObject("Sketcher::SketchObject", "Open")
    sketch.addGeometry(Part.LineSegment(V(0, 0, 0), V(9, 0, 0)))
    three = ["Edge1", "Edge2", "Edge3"]
    features = {
        **{"open" + kind: ("Part::Face", {"Sources": [path], "FaceMakerClass": "Part::FaceMaker" + kind})
           for kind in ("Simple", "Cheese", "Bullseye", "Unified", "BuildFace", "Ring")},
        **{"bent" + kind: ("Part::Face", {"Sources": [bent], "FaceMakerClass": "Part::FaceMaker" + kind})
           for kind in ("Simple", "Cheese", "Bullseye", "Unified", "BuildFace", "Ring")},
        "extrusion": ("Part::Extrusion", {"Base": path, "LengthFwd": 5, "Solid": True}),
        "padOpen": ("PartDesign::Pad", {"Profile": (sketch, [""]), "Length": 5}),
        "padBent": ("PartDesign::Pad", {"Profile": (bent, [""]), "Length": 5}),
        "ruledVertex": ("Part::RuledSurface",
                        {"Curve1": (plane, ["Vertex1"]), "Curve2": (plane, ["Edge1"])}),
        "fillingApart": ("Surface::Filling", {"BoundaryEdges": [(apart, three)]}),
        "fillingOne": ("Surface::Filling", {"BoundaryEdges": [(apart, ["Edge1"])]}),
        "geomFillApart": ("Surface::GeomFillSurface",
                          {"BoundaryList": [(apart, three)], "ReversedList": [False] * 3}),
        "sectionsOne": ("Surface::Sections", {"NSections": [(apart, ["Edge1"])]}),
        "projectionNull": ("Part::ProjectOnSurface",
                           {"SupportFace": (plane, ["Face1"]), "Projection": [(bent, "Edge1")],
                            "Direction": (0, 0, 0)}),
    }
    found = {}
    for name, (kind, properties) in features.items():
        feature = doc.addObject(kind, "Result")
        for key, item in properties.items():
            setattr(feature, key, item)
        doc.recompute()
        found["error_" + name] = [feature.getStatusString(), int(feature.isValid()), {}]
        doc.removeObject(feature.Name)
    App.closeDocument(doc.Name)
    return found


def check_request_count():
    """One request for all wires of a sketch, one for their repair and one for all faces. run() counts them."""
    import FreeCAD as App
    import Part

    doc = App.newDocument("ManyWires")
    sketch = doc.addObject("Sketcher::SketchObject", "Sketch")
    sketch.addGeometry([Part.Circle(App.Vector(3 * (i % 10), 3 * (i // 10), 0), App.Vector(0, 0, 1), 1)
                        for i in range(100)])
    App.Console.PrintLog("Many wires begin\n")
    doc.recompute()
    App.Console.PrintLog("Many wires end\n")
    assert len(sketch.InternalShape.Faces) == 100
    App.closeDocument(doc.Name)


def check_known_faces():
    """OFF runs the same new code, so compare some results with known values too."""
    import FreeCAD as App
    import Part

    V = App.Vector
    doc = App.newDocument("KnownFaces")

    def add(name, shape):
        feature = doc.addObject("Part::Feature", name)
        feature.Shape = shape
        return feature

    def make(kind, **properties):
        feature = doc.addObject(kind, "Result")
        for key, item in properties.items():
            setattr(feature, key, item)
        doc.recompute()
        assert feature.isValid(), (properties, feature.getStatusString())
        return feature.Shape

    def box(shape):
        return [round(getattr(shape.BoundBox, side), 6)
                for side in ("XMin", "YMin", "ZMin", "XMax", "YMax", "ZMax")]

    def square(low, high):
        return Part.makePolygon([V(*xy, 0) for xy in ((low, low), (high, low), (high, high),
                                                      (low, high), (low, low))])

    frame, hole = square(0, 10), square(3, 6)
    plate = add("Plate", Part.Face([frame, hole]))
    flat = add("Flat", Part.makePlane(40, 40, V(-20, -20, 5)))
    target = {"SupportFace": (flat, ["Face1"]), "Projection": [(plate, "Face1")], "Height": 2}
    solid = make("Part::ProjectOnSurface", **target)
    assert same([solid.Volume, len(solid.Solids), len(solid.Faces)], [182, 1, 10])
    assert box(solid) == [0, 0, 3, 10, 10, 5]
    face = make("Part::ProjectOnSurface", Mode="Faces", **target)
    assert same([face.Area, len(face.Faces), len(face.Wires)], [91, 1, 2])
    lines = make("Part::ProjectOnSurface", Mode="Edges", **target)
    assert [len(lines.Faces), len(lines.Edges)] == [0, 8]

    wall = add("Wall", Part.makePlane(10, 20))
    side = make("Surface::Extend", Face=(wall, ["Face1"]), ExtendUSymetric=False,
                ExtendVSymetric=False, ExtendUNeg=0.1, ExtendUPos=0.2, ExtendVNeg=0.3,
                ExtendVPos=0.4)
    assert same(side.Area, 13 * 34, rel_tol=1e-5)
    assert all(abs(a - b) < 1e-3 for a, b in zip(box(side), [-1, -6, 0, 12, 28, 0])), box(side)

    bent = add("Bent", Part.makePolygon([V(0, 0, 0), V(9, 0, 2), V(10, 8, 0), V(1, 9, 3), V(0, 0, 0)]))
    rib = add("Rib", Part.makeLine((3, 3, 2), (6, 5, 3)))
    border = [(bent, [f"Edge{i}" for i in (1, 2, 3, 4)])]
    assert make("Surface::Filling", BoundaryEdges=border).distToShape(rib.Shape)[0] > 0.5
    assert make("Surface::Filling", BoundaryEdges=border,
                UnboundEdges=[(rib, "Edge1")]).distToShape(rib.Shape)[0] < 1e-3

    # The two lines give a plane, or a twisted surface if one of them is reversed.
    rails = add("Rails", Part.makeCompound([Part.makeLine((0, 0, 0), (10, 0, 0)),
                                            Part.makeLine((0, 10, 0), (10, 10, 0))]))
    pair = [(rails, ["Edge1", "Edge2"])]
    areas = [make("Surface::GeomFillSurface", BoundaryList=pair, ReversedList=flags).Area
             for flags in ([False, False], [True, False], [False, True], [True, True])]
    assert same(areas[0], areas[3]) and same(areas[1], areas[2]), areas
    assert not same(areas[0], areas[1]), areas

    nested = Part.makeFace([Part.makeCompound([frame, Part.makeCompound([hole])])],
                           "Part::FaceMakerBullseye")
    assert sorted(round(face.Area, 6) for face in nested.Faces) == [9, 100]

    joined = Part.makeFace([frame, hole, Part.makePolygon([
        V(*xy, 0) for xy in ((6, 3), (8, 3), (8, 6), (6, 6), (6, 3))])], "Part::FaceMakerRing")
    assert sorted(round(face.Area, 6) for face in joined.Faces) == [6, 9, 85]

    # OCCT raises the tolerance of the source vertices to that of their edges, in place.
    loose = Part.makePolygon([V(*xy, 0) for xy in ((0, 0), (10, 0), (10, 2), (0, 2), (0, 0))])
    loose.fixTolerance(0.001, Part.Vertex)
    loose.fixTolerance(0.5, Part.Edge)
    face = Part.makeFace([loose], "Part::FaceMakerSimple")
    assert face.isValid() and same(loose.getTolerance(1, Part.Vertex), 0.5)

    # The surface must not move the curves of placed source edges.
    curves = [Part.BSplineCurve([V(*pole) for pole in poles]).toShape()
              for poles in (((0, 0, 0), (3, 1, 2), (9, 0, 0)), ((0, 5, 0), (4, 6, 2), (9, 5, 1)))]
    for curve in curves:
        curve.Placement = App.Placement(V(1, 2, 3), App.Rotation(V(0, 0, 1), 20))
    before = [box(curve) for curve in curves]
    surfaces = [box(Part.makeFilledSurface(curves)) for _ in range(2)]
    assert surfaces[0] == surfaces[1] and before == [box(curve) for curve in curves]
    App.closeDocument(doc.Name)


def check_same_curves():
    """The comparison of two curves runs in both processes."""
    import FreeCAD as App
    import Part

    V = App.Vector
    up, tilted = V(0, 0, 1), V(0, 1, 1)

    def ellipse(center, major, minor):
        return Part.Ellipse(V(major, 0, 0) + center, V(0, minor, 0) + center, center)

    def bezier(x):
        curve = Part.BezierCurve()
        curve.setPoles([V(0, 0, 0), V(x, 2, 0), V(6, 0, 0)])
        return curve

    kinds = {
        "line": [Part.LineSegment(V(0, 0, 0), V(x, y, 0)) for x, y in ((5, 0), (6, 0), (5, 1))],
        "circle": [Part.Circle(V(x, 0, 0), axis, radius) for x, axis, radius in
                   ((0, up, 2), (1, up, 2), (0, tilted, 2), (0, up, 3))],
        "arc": [Part.ArcOfCircle(Part.Circle(V(0, 0, 0), up, radius), first, last)
                for radius, first, last in ((2, 0, 1), (3, 0, 1), (2, 0.5, 1), (2, 0, 2))],
        "ellipse": [ellipse(V(x, 0, 0), major, minor)
                    for x, major, minor in ((0, 5, 2), (1, 5, 2), (0, 6, 2), (0, 5, 3))],
        "bezier": [bezier(3), bezier(4)],
        "spline": [Part.BSplineCurve([V(0, 0, 0), V(x, 2, 0), V(6, 0, 0)]) for x in (3, 4)],
    }
    curves = [(kind, i, curve) for kind, items in kinds.items() for i, curve in enumerate(items)]
    for kind, i, curve in curves:
        for other_kind, j, other in curves:
            same_curve = curve.isSame(other.copy(), 1e-7, 1e-12)
            assert same_curve == ((kind, i) == (other_kind, j)), (kind, i, other_kind, j)


def check_routes(case, folder):
    """Compare every route with OFF: geometry, element names and saved links."""
    import FreeCAD as App
    import Part

    seed = folder / "routes.FCStd"
    if case == "off":
        doc = App.newDocument("Routes")
        route_sources(doc)
        for name in PART_ROUTES:
            route_feature(doc, name)
        doc.recompute()
        refs = doc.addObject("App::FeaturePython", "References")
        for name in PART_ROUTES:
            feature = doc.getObject(name)
            assert feature.isValid(), (name, feature.getStatusString())
            if name in RENAMED:
                continue
            for i, (mapped, label) in enumerate(feature.Shape.ElementMap.items()):
                if DUPLICATE.search(resolve_name(feature.Shape, mapped)):
                    continue  # A local recompute breaks this link too.
                refs.addProperty("App::PropertyLinkSubGlobal", f"{name}Link{i}")
                setattr(refs, f"{name}Link{i}", (feature, [label]))
        doc.recompute()
        doc.saveAs(str(seed))
        App.closeDocument(doc.Name)

    doc = App.openDocument(str(seed))

    def snapshot(orientation=True):
        found = {}
        for name in PART_ROUTES:
            feature = doc.getObject(name)
            assert feature.isValid(), (name, feature.getStatusString())
            assert "Touched" not in feature.State, name
            assert feature.Shape.ElementMap or name in UNNAMED, name
            shape = describe(getattr(feature, "InternalShape", feature.Shape))
            for item in shape[-1].values():
                if name in UNORDERED:
                    item[0] = ""
                if name in UNORDERED or not orientation:
                    item[2] = ""
            shape[-1] = stable_names(feature.Shape, shape[-1])
            if name in RENAMED:
                shape[-1] = {"": sorted([item[1], *item[3:]] for items in shape[-1].values()
                                        for item in items)}
            found[name] = [shape, [round(x, 6) for x in feature.Placement.Matrix.A]]
        for prop in doc.References.PropertiesList:
            if "Link" in prop:
                feature, (name,) = getattr(doc.References, prop)
                found[prop] = ["" if feature.Name in UNORDERED else name, "" if name.startswith("?")
                               else feature.Shape.getElementMappedName(name)]
        return found

    # A local recompute can turn an end face of a loft, compared with the saved result.
    saved = snapshot(orientation=False)
    for name in PART_ROUTES:
        doc.getObject(name).touch()
    doc.recompute()
    differ(snapshot(orientation=False), saved)
    route_move(doc, 1)
    changed = snapshot()
    assert not same(snapshot(orientation=False), saved)

    faces = face_scripts(doc)
    left, right, rod = doc.Left.Shape, doc.Right.Shape, doc.Rod.Shape
    upward, levels = App.Vector(0, 0, 1), [1, 4.5, 9]
    shell = left.Shells[0]
    fused, fuse_map = left.generalFuse([right, rod], 1e-6)
    scripts = {
        **faces,
        "section": describe(left.section(rod)),
        "sectionMany": describe(left.section([right, rod], 1e-5)),
        "sectionAuto": describe(left.section(rod, -1)),
        "slices": describe(left.slices(upward, levels)),
        "slicesRound": describe(rod.slices(App.Vector(1, 1, 1), [2, 4])),
        "slicesShell": describe(shell.slices(upward, levels)),
        **{f"slice{i}": describe(wire) for i, wire in enumerate(
            left.slice(upward, 5) + rod.slice(App.Vector(0, 1, 1), 3) + shell.slice(upward, 5))},
        **{f"fuse{i}": describe(part) for i, part in enumerate(
            [fused] + [piece for pieces in fuse_map for piece in pieces])},
    }
    split, half = doc.Split.Shape, App.Vector(0, 0, 6)
    open_faces = [face.copy() for face in left.Faces[:5]]
    sewn = Part.makeCompound([face.copy() for face in left.Faces])
    sewn.sewShape()
    fixed = Part.makeCompound([split, rod])
    assert fixed.fix(1e-6, 1e-7, 1e-3)
    ring = doc.Ring.Shape.copy()
    assert ring.removeInternalWires(20)
    triangle = Part.makePolygon([App.Vector(0, 0, 0), App.Vector(5, 0, 0), App.Vector(0, 5, 0),
                                 App.Vector(0, 0, 0)])
    raised_triangle = triangle.copy()
    raised_triangle.translate(half)

    def describe_copies(shape):
        # The copies of the faces have equal names, which FreeCAD makes unique.
        found = describe(shape)
        return [*found[:-1], stable_names(shape, found[-1])]

    scripts.update({
        "refine": describe(split.removeSplitter()),
        "refineMany": describe(Part.makeCompound([split, rod, shell]).removeSplitter()),
        "refineShell": describe(split.Shells[0].removeSplitter()),
        "sew": describe_copies(sewn),
        "fix": describe(fixed),
        "wires": describe(ring),
        "smallEdges": describe(Part.ShapeFix.removeSmallEdges(split, 1e-3)),
        "nurbs": describe(rod.toNurbs()),
        "replace": describe(split.replaceShape([(split.Faces[0], split.Faces[0].reversed())])),
        "remove": describe(split.removeShape([split.Faces[0], split.Faces[2]]), valid=False),
        "shell": describe(Part.makeShell(left.Faces)),
        "shellClass": describe_copies(Part.Shell(open_faces)),
        "solid": describe(Part.makeSolid(Part.makeShell(left.Faces))),
        "solidClass": describe(Part.Solid(shell.reversed())),
        "solidMany": describe(Part.makeSolid(Part.makeCompound([shell, doc.Block.Shape.Shells[0]])),
                              valid=False),
        "ruled": describe(Part.makeShellFromWires([triangle, raised_triangle])),
    })
    # The faces of the original stay a part of the first result.
    faces = split.Faces
    assert len(split.removeShape(faces[:1]).removeShape(faces[1:2]).Faces) == len(faces) - 2
    assert split.copy().fix(1e-6, 1e-7, float("inf"))
    everything = split.removeShape([split])
    assert everything.isNull()
    far = left.copy()
    far.translate(App.Vector(100, 0, 0))
    empty = left.section(far)
    assert not empty.isNull() and not empty.Edges
    App.closeDocument(doc.Name)
    scripts.update(face_errors())
    check_known_faces()
    check_same_curves()
    check_request_count()
    baseline = folder / "routes.json"
    if case == "off":
        baseline.write_text(json.dumps([changed, scripts]))
    else:
        expected = json.loads(baseline.read_text())
        differ(changed, expected[0])
        differ(scripts, expected[1])


def view_edges(edges):
    """The projected edges in their order, because TechDraw names them by their index."""
    return [[edge.Curve.TypeId, edge.Length, *([round(x, 6) for x in v.Point] for v in edge.Vertexes)]
            for edge in edges]


def check_views(case, folder):
    """Compare the TechDraw views with OFF. Without a helper, expect errors instead."""
    import FreeCAD as App
    import TechDraw

    if case == "missing":
        doc = saved_sources(folder)
    else:
        doc = App.newDocument("Views")
        route_sources(doc)
    # A view without a page does not compute, and a page needs a template.
    page = doc.addObject("TechDraw::DrawPage", "Page")
    page.Template = doc.addObject("TechDraw::DrawSVGTemplate", "Template")
    views = {}

    def view(name, kind, **properties):
        item = views[name] = doc.addObject("TechDraw::DrawView" + kind, name)
        page.addView(item)
        for key, value in properties.items():
            setattr(item, key, value)
        return item

    hidden = {key + "Hidden": True for key in ("Hard", "Smooth", "Seam", "Iso")}
    solids = [doc.Left, doc.Right, doc.Rod]
    front = view("Front", "Part", Source=solids, Direction=(0, -1, 0), XDirection=(1, 0, 0))
    view("Lines", "Part", Source=[doc.Rod, doc.Notched], Direction=(1, 2, 3), XDirection=(2, -1, 0),
         SeamVisible=True, IsoVisible=True, IsoCount=3, **hidden)
    view("Perspective", "Part", Source=solids, Direction=(1, 1, 1), XDirection=(1, -1, 0),
         Perspective=True, Focus=100, HardHidden=True)
    view("Coarse", "Part", Source=solids, Direction=(1, 1, 1), XDirection=(1, -1, 0),
         CoarseView=True, HardHidden=True)
    view("Turn", "Part", Source=solids, Direction=(0, 0, 1), XDirection=(1, 0, 0), Rotation=30, Scale=2)
    doc.recompute()
    view("Cut", "Section", Source=solids, BaseView=front, SectionNormal=(1, 0, 0),
                   Direction=(1, 0, 0), XDirection=(0, 1, 0), SectionOrigin=(5, 5, 5),
                   SectionDirection="Right")
    view("Fused", "Section", Source=solids, BaseView=front, SectionNormal=(1, 0, 0),
         Direction=(1, 0, 0), XDirection=(0, 1, 0), SectionOrigin=(5, 5, 5),
         SectionDirection="Right", FuseBeforeCut=True, TrimAfterCut=True)
    view("Detail", "Detail", BaseView=front, Source=solids, Direction=(0, -1, 0),
         XDirection=(1, 0, 0), AnchorPoint=(1, 1, 0), Radius=4)
    doc.recompute()
    found = {}

    def project():
        return TechDraw.projectEx(doc.Notched.Shape, App.Vector(1, 2, 3))

    if case == "missing":
        for name, item in views.items():
            # A section or detail does nothing while its base view has no geometry.
            assert not item.isValid() or name in ("Cut", "Fused", "Detail"), name
            assert not item.getVisibleEdges(), name
        assert "Cannot start OCCT worker" in raised(project)
        App.closeDocument(doc.Name)
        return
    if case == "crash":
        for name, item in views.items():
            before = view_edges(item.getVisibleEdges())
            with crashing_helper():
                item.touch()
                item.recompute()
                assert not item.isValid(), name
                assert "OCCT worker exited abnormally" in raised(project)
            item.touch()
            item.recompute()
            assert item.isValid(), (name, item.getStatusString())
            assert same(view_edges(item.getVisibleEdges()), before, 1e-6), name
        App.closeDocument(doc.Name)
        return
    for name, item in views.items():
        assert item.isValid(), (name, item.getStatusString())
        found[name] = [view_edges(item.getVisibleEdges()), view_edges(item.getHiddenEdges())]
        assert found[name][0], name
    for name in ("Lines", "Perspective", "Coarse"):
        assert found[name][1], name
    found["project"] = [view_edges(shape.Edges) for shape in
                        project() if not shape.isNull()]
    found["svg"] = len(TechDraw.projectToSVG(doc.Rod.Shape, App.Vector(1, 2, 3)))
    sketch = doc.addObject("Sketcher::SketchObject", "External")
    sketch.Placement = App.Placement(App.Vector(0, 0, 5), App.Rotation(App.Vector(1, 0, 0), 25))
    sketch.addExternal("Wall", "Face1", False, False)
    sketch.addExternal("Left", "Face1", False, True)
    doc.recompute()
    assert sketch.isValid(), sketch.getStatusString()
    found["sketch"] = view_edges([item.toShape() for item in sketch.ExternalGeo[2:]
                                  if item.TypeId != "Part::GeomPoint"])
    App.closeDocument(doc.Name)
    baseline = folder / "views.json"
    if case == "off":
        baseline.write_text(json.dumps(found))
    else:
        for key, expected in json.loads(baseline.read_text()).items():
            assert same(found[key], expected, 1e-6), (key, found[key], expected)


def differ(actual, expected):
    """Report only the entries that differ, because a whole element map hides them.

    The integrated area of a curved cut varies by about 2e-8 between two local recomputes.
    """
    def close(a, b):
        return same(a, b, rel_tol=1e-7)

    assert actual.keys() == expected.keys()
    for key, value in actual.items():
        if close(value, expected[key]):
            continue
        *counts, names = value[0] if isinstance(value[0], list) else value
        *other_counts, other = (expected[key][0] if isinstance(expected[key][0], list)
                                else expected[key])
        if not isinstance(names, dict):
            raise AssertionError((key, value, expected[key]))
        changed = {name: (names.get(name), other.get(name)) for name in names.keys() | other.keys()
                   if not close(names.get(name, []), other.get(name, []))}
        raise AssertionError((key, counts, other_counts, changed))


def pattern_document(case, folder):
    """Patterns that mix placements with instances that need new geometry."""
    import FreeCAD as App
    import Part

    seed = folder / "patterns.FCStd"
    if case == "off":
        doc = App.newDocument("Patterns")
        body = doc.addObject("PartDesign::Body", "Body")
        block = body.newObject("PartDesign::AdditiveBox", "Block")
        block.Length = 30
        knob = body.newObject("PartDesign::AdditiveCylinder", "Knob")
        knob.Radius, knob.Placement.Base = 1, App.Vector(4, 5, 8)
        doc.recompute()
        origin = {item.Role: item for item in body.Origin.OriginFeatures}
        for name, mode in (("Features", "Features"), ("Whole", "Whole shape")):
            multi = body.newObject("PartDesign::MultiTransform", name)
            multi.TransformMode = mode
            multi.Originals = [knob]
            steps = []
            for kind, values in (
                    ("Mirrored", {"MirrorPlane": (origin["YZ_Plane"], [""])}),
                    ("LinearPattern", {"Direction": (origin["X_Axis"], [""]), "Length": 12,
                                       "Occurrences": 3}),
                    ("Scaled", {"Factor": 2, "Occurrences": 3})):
                step = doc.addObject("PartDesign::" + kind, kind)
                body.addObject(step)
                for key, value in values.items():
                    setattr(step, key, value)
                steps.append(step)
            multi.Transformations = steps
        # Only the seam of a full revolution is a smooth edge here.
        ring = doc.addObject("PartDesign::Body", "RingBody")
        sketch = ring.newObject("Sketcher::SketchObject", "RingSketch")
        points = [App.Vector(x, y, 0) for x, y in ((5, 0), (8, 0), (8, 4), (5, 4))]
        for start, end in zip(points, points[1:] + points[:1]):
            sketch.addGeometry(Part.LineSegment(start, end))
        turn = ring.newObject("PartDesign::Revolution", "Turn")
        turn.Profile, turn.ReferenceAxis, turn.Angle = sketch, (sketch, ["V_Axis"]), 360
        doc.recompute()
        smooth = ring.newObject("PartDesign::Fillet", "Smooth")
        smooth.Base, smooth.UseAllEdges, smooth.Radius = (turn, [""]), True, 0.5
        doc.recompute()
        doc.saveAs(str(seed))
        App.closeDocument(doc.Name)
    return App.openDocument(str(seed))


def check_solids(case, folder):
    """Compare the script functions for solids and transforms with OFF, including their errors."""
    import FreeCAD as App
    import Part

    V = App.Vector
    at, along = V(1, 2, 3), V(1, 1, 2)
    if case == "missing":
        for call in (lambda: Part.makeBox(1, 2, 3), lambda: Part.makeHelix(1, 3, 2),
                     lambda: Part.makePolygon([V(), V(1, 0, 0)]).extrude(V(0, 0, 1)),
                     lambda: Part.makePolygon([V(), V(1, 0, 0)]).mirror(at, along)):
            message = raised(call)
            assert "Cannot start OCCT worker" in message, message
        # Reading a profile, a single edge or a vertex must not need the worker.
        wire = Part.makePolygon([V(), V(4, 0, 0), V(4, 3, 0), V()])
        turn = App.Placement(at, App.Rotation(along, 25)).toMatrix()
        sources = saved_sources(folder)
        for shape in (wire, sources.Washer.Shape.Faces[0]):
            assert shape.transformed(turn, True).isValid()
        App.closeDocument(sources.Name)
        assert wire.Edges[0].mirror(at, along).isValid() and wire.Edges[0].scaled(2).isValid()
        assert wire.Vertexes[0].extrude(along).isValid()
        return
    face = Part.Face(Part.makePolygon([V(), V(4, 0, 0), V(4, 3, 0), V()]))
    face.Placement = App.Placement(at, App.Rotation(along, 25))
    face.Tag = 7  # Element names need a tag.
    curve = Part.Arc(V(2, 0, 0), V(3, 0, 1), V(2, 0, 2))
    stretch = App.Matrix()
    stretch.scale(1, 2, 3)
    double = App.Matrix()
    double.scale(2, 2, 2)
    mirrored = App.Matrix()
    mirrored.scale(-1, 1, 1)
    shapes = {
        "box": Part.makeBox(1, 2, 3, at, along),
        "wedge": Part.makeWedge(0, 0, 0, 2, 2, 10, 10, 10, 8, 8, at, along),
        "sphere": Part.makeSphere(3, at, along, -40, 60, 200),
        "cylinder": Part.makeCylinder(2, 5, at, along, 100),
        "cone": Part.makeCone(1, 2, 5, at, along, 100),
        "torus": Part.makeTorus(10, 2, at, along, -30, 100, 200),
        "helix": Part.makeHelix(1, 3, 2, 5, True, True),
        "longHelix": Part.makeLongHelix(1, 30, 2),
        "thread": Part.makeThread(1, 0.5, 5, 3),
        "tube": Part.makeTube(Part.makeLine(V(), V(0, 3, 9)), 1),
        **{"revolution" + kind.__name__: Part.makeRevolution(
            curve, curve.FirstParameter, curve.LastParameter, 120, at, along, kind)
           for kind in (Part.Solid, Part.Shell, Part.Face, Part.Shape)},
        "extrude": face.extrude(V(1, 0, 5)),
        "extrudeLine": Part.makeLine(V(), V(1, 0, 0)).extrude(V(0, 0, 5)),
        "revolve": face.revolve(V(0, 0, 9), V(0, 1, 0), 100),
        "revolveFull": face.revolve(V(20, 0, 0), V(0, 0, 1), 360),
        "mirror": face.extrude(V(1, 0, 5)).mirror(at, along),
        "scale": face.extrude(V(1, 0, 5)).scale(3, at),
        "scaled": face.extrude(V(1, 0, 5)).scaled(3, at),
        "copyPlacement": face.transformed(App.Placement(along, App.Rotation(at, 40)).toMatrix(), True),
        "stretched": face.extrude(V(1, 0, 5)).transformGeometry(stretch),
        "stretchedNamed": face.extrude(V(1, 0, 5)).transformed(stretch, True, True),
        "double": face.extrude(V(1, 0, 5)).transformed(double),
        "mirrored": face.extrude(V(1, 0, 5)).transformed(mirrored),
    }
    # Only the shared elements tell a later operation that two solids touch.
    up, down = face.extrude(V(0, 0, 5)), face.extrude(V(0, 0, -5))
    assert any(face.isSame(other) for other in up.Faces) and any(
        face.isSame(other) for other in down.Faces)
    shapes["both"] = up.fuse(down)
    placed = Part.makeBox(1, 2, 3)
    placed.Placement = face.Placement
    shapes["placed"] = placed
    doc = pattern_document(case, folder)
    for obj in doc.Objects:
        obj.touch()
    doc.recompute()
    log = Path(App.ConfigGet("LoggingFileName"))
    for name in ("Features", "Whole"):
        assert doc.getObject(name).isValid(), doc.getObject(name).getStatusString()
        shapes["pattern" + name] = doc.getObject(name).Shape
        replies = log.read_text(errors="replace").count("OCCT worker: transform reply received")
        assert doc.getObject(name).recompute()
        replies = log.read_text(errors="replace").count(
            "OCCT worker: transform reply received") - replies
        # One request for all mirrored and scaled instances.
        assert replies == (case != "off"), (name, replies)
    assert doc.Smooth.isValid() and doc.Smooth.Shape.isValid(), doc.Smooth.getStatusString()
    shapes["smooth"] = doc.Smooth.Shape
    doc.Whole.SuppressedIndices = [3]
    doc.recompute()
    assert doc.Whole.isValid(), doc.Whole.getStatusString()
    shapes["patternSuppressed"] = doc.Whole.Shape
    # The later instances keep the suffix of their own index.
    suffixes = {suffix for name in doc.Whole.Shape.ElementMap for suffix in
                re.findall(";(_[0-9]+)", resolve_name(doc.Whole.Shape, name))}
    assert suffixes == {"_2", "_4", "_5"}, suffixes
    zero = V(0, 0, 0)

    def outcome(call):
        try:
            return describe(call(), valid=None)[:5]
        except Exception as error:
            return [type(error).__name__, str(error)]

    errors = [outcome(call) for call in (
        lambda: Part.makeBox(1, 2, 3, at, zero), lambda: Part.makeSphere(-1),
        lambda: Part.makeCylinder(-1, 5), lambda: Part.makeCylinder(1, 0),
        lambda: Part.makeCone(1, 1, 5), lambda: Part.makeTorus(1, 0),
        lambda: Part.makeWedge(0, 0, 0, 2, 2, 10, 10, 10, 8, 8, at, zero),
        lambda: Part.makeHelix(0, 3, 2), lambda: Part.makeHelix(1, 3, 0),
        lambda: Part.makeTube(face, 1), lambda: placed.extrude(V(0, 0, 5)),
        lambda: placed.revolve(at, V(0, 0, 1), 90), lambda: face.extrude(zero),
        lambda: Part.Shape().extrude(along), lambda: Part.Shape().mirror(at, along),
        lambda: Part.makeRevolution(curve, 0, 0, 90),
    )]
    # OCCT itself builds some of these shapes invalid.
    found = {name: describe(shape, valid=None) for name, shape in shapes.items()}
    for name, shape in shapes.items():
        found[name][-1] = stable_names(shape, found[name][-1])
    errors.append([name for name, shape in shapes.items() if not shape.isValid()])
    App.closeDocument(doc.Name)
    baseline = folder / "solids.json"
    if case == "off":
        baseline.write_text(json.dumps([found, errors]))
    else:
        expected = json.loads(baseline.read_text())
        differ(found, expected[0])
        assert same(errors, expected[1]), (errors, expected[1])


def keeps(feature, previous):
    """PartDesign and Sketcher write the placement again before they compute the shape."""
    if feature.TypeId.startswith("Sketcher"):
        return (feature.Shape.isPartner(previous)
                and feature.Shape.Placement.isSame(previous.Placement, 1e-12))
    if feature.TypeId.startswith("PartDesign"):
        return feature.Shape.isPartner(previous)
    return feature.Shape.isSame(previous)


def check_route_cancellation(cancel):
    import FreeCAD as App

    doc = App.newDocument("RouteCancel")
    route_sources(doc)
    log = Path("test.log")
    for name, (*_, route) in PART_ROUTES.items():
        feature = route_feature(doc, name)
        start = len(log.read_text(errors="replace"))
        doc.recompute()
        assert feature.isValid(), (name, feature.getStatusString())
        if route == "joined refine":
            text = log.read_text(errors="replace")[start:]
            assert "OCCT worker: joined refine completed" in text, name
            # The tool of a pad has its own refinement before the Boolean.
            others = text.count("OCCT worker: refine completed")
            assert others == (1 if name in TOOL_REFINED else 0), (name, others)
        for after_reply in (False, True):
            previous = feature.Shape
            feature.touch()
            # A joined refinement has no reply of its own.
            wanted = "" if route == "joined refine" else route
            assert cancel.cancelRecompute(feature, after_reply, wanted) == after_reply, name
            # A pattern checks for cancellation itself before it sends its request.
            own = name in ("DesignPattern", "DesignMirrored") and not after_reply
            abort = "User aborted" if own else "User abort"
            assert feature.getStatusString() == abort, (name, feature.getStatusString())
            # A primitive with a base applies its placement again before it computes the shape.
            moved = name in ("DesignBoxRefined", "DesignBoxCut") or feature.TypeId.startswith("Sketcher")
            assert keeps(feature, previous) if moved else feature.Shape.isSame(previous), name
            assert feature.Shape.Placement.isSame(previous.Placement, 1e-9), name
            doc.recompute()
            assert feature.isValid(), (name, feature.getStatusString())
        doc.removeObject(name)
    App.closeDocument(doc.Name)


def repair_calls(doc):
    import Part

    split, rod = doc.Split.Shape, doc.Rod.Shape
    wire = doc.Low.Shape
    return (split.removeSplitter, split.copy().sewShape, lambda: split.copy().fix(1e-6, 1e-7, 1e-3),
            lambda: doc.Ring.Shape.copy().removeInternalWires(20), rod.toNurbs,
            lambda: Part.ShapeFix.removeSmallEdges(split, 1e-3),
            lambda: Part.makeShell(split.Faces), lambda: Part.Shell(split.Faces),
            lambda: Part.makeSolid(split.Shells[0]), lambda: Part.Solid(split.Shells[0]),
            lambda: Part.makeShellFromWires([wire, doc.High.Shape]))


def check_route_missing(folder):
    import FreeCAD as App

    doc = saved_sources(folder)
    for i, call in enumerate(repair_calls(doc)):
        assert "Cannot start OCCT worker" in raised(call), i
    # A plain hole fails before the thread.
    hole = doc.addObject("PartDesign::Hole", "PlainHole")
    hole.BaseFeature = doc.Block
    hole.Profile = (doc.Spot, [""])
    hole.Diameter = 2
    hole.Depth = 4
    doc.recompute()
    assert not hole.isValid()
    assert "Cannot start OCCT worker" in hole.getStatusString(), hole.getStatusString()
    doc.removeObject(hole.Name)
    for name in PART_ROUTES:
        if name in ("DesignBinderFaces", "DesignBinderOffset"):
            # A binder makes the faces of its support at once, and always throws if this fails.
            assert "Cannot start OCCT worker" in raised(lambda: route_feature(doc, name)), name
            feature = doc.getObject(name)
        else:
            feature = route_feature(doc, name)
        doc.recompute()
        assert not feature.isValid(), name
        # A binder copies its support at once, before this script turns on the refinement.
        assert feature.Shape.isNull() or name.startswith("DesignBinder"), name
        assert "Cannot start OCCT worker" in feature.getStatusString(), name
    previous = doc.Block.Shape
    doc.Block.Length = 13  # It computes the box at once. It must not throw.
    assert "Touched" in doc.Block.State and doc.Block.Shape.isSame(previous)
    doc.recompute()
    assert not doc.Block.isValid() and doc.Block.Shape.isSame(previous)
    assert "Cannot start OCCT worker" in doc.Block.getStatusString()
    App.closeDocument(doc.Name)
    # The features of the local run keep their results.
    doc = App.openDocument(str(folder / "routes.FCStd"))
    for name in PART_ROUTES:
        feature = doc.getObject(name)
        previous = feature.Shape
        feature.touch()
        feature.recompute()
        assert not feature.isValid(), name
        assert "Cannot start OCCT worker" in feature.getStatusString(), name
        assert keeps(feature, previous), name
    scripts = face_scripts(doc)
    for name, found in scripts.items():
        assert name == "faceEmpty" or "Cannot start OCCT worker" in found[1], (name, found)
    App.closeDocument(doc.Name)


# Features that compute their shape as soon as a property changes.
EAGER = (("Box", "Length", 7), ("Wedge", "Xmax", 11), ("Cylinder", "Radius", 3), ("Cone", "Height", 8),
         ("Helix", "Height", 5), ("Spiral", "Growth", 2), ("Mirror", "Base", (4, 0, 0)),
         ("DesignBox", "AttachmentOffset", (1, 0, 0)))


@contextlib.contextmanager
def crashing_helper():
    helper = Path.cwd().parent / "bin" / "FreeCADOcctWorker"
    helper.unlink()
    helper.symlink_to(os.environ["FCOW_FAULT_FIXTURE"])
    try:
        yield
    finally:
        helper.unlink()
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])


def check_route_crash():
    """check_crash() installed the helper link."""
    import FreeCAD as App
    import Part

    doc = App.newDocument("RouteCrash")
    route_sources(doc)
    features = [route_feature(doc, name) for name in PART_ROUTES]
    doc.recompute()
    route_move(doc, 1)
    previous = [feature.Shape for feature in features]
    with crashing_helper():
        for i, call in enumerate(repair_calls(doc)):
            assert "OCCT worker exited abnormally" in raised(call), i
        # Only the routes. A failed source would stop the features that depend on it.
        for feature in features:
            feature.touch()
        doc.recompute()
    for feature, shape in zip(features, previous):
        assert not feature.isValid(), feature.Name
        assert "OCCT worker exited abnormally" in feature.getStatusString(), feature.Name
        assert keeps(feature, shape), feature.Name
    with crashing_helper():
        # A property change computes these at once. It must not throw, but the recompute reports it.
        for name, prop, value in EAGER:
            if prop == "AttachmentOffset":
                value = App.Placement(App.Vector(*value), App.Rotation())
            setattr(doc.getObject(name), prop, value)
        doc.recompute()
        for name, *_ in EAGER:
            status = doc.getObject(name).getStatusString()
            assert "OCCT worker exited abnormally" in status, (name, status)
        assert "OCCT worker exited abnormally" in raised(lambda: Part.makeBox(1, 2, 3))
    check_old_box(doc)
    route_move(doc, 1)
    assert math.isclose(doc.Box.Shape.BoundBox.XLength, 7, abs_tol=1e-6)
    for feature in features:
        assert feature.isValid(), (feature.Name, feature.getStatusString())
    App.closeDocument(doc.Name)


# The routes of check_faults(), and the operations that only a script reaches.
FAULTY = ("FuseRefined", "MultiFuseRefined", "MultiCommonRefined", "DesignBoxCut", "DesignLoftRefined",
          "DesignFillet", "DesignPattern", "DesignBinder", "RefineSplit", "Sew")


def fault_results(doc, refine=True, names=FAULTY):
    """Compute the features again and describe them. The names must not depend on the state before."""
    for name in names:
        feature = doc.getObject(name)
        if hasattr(feature, "Refine"):
            feature.Refine = refine
        feature.touch()
    doc.recompute()
    found = {}
    for name in names:
        feature = doc.getObject(name)
        assert feature.isValid(), (name, feature.getStatusString())
        shape = describe(feature.Shape)
        found[name] = [*shape[:-1], stable_names(feature.Shape, shape[-1])]
    return found


def fault_scripts(doc):
    import Part

    faces = Part.makeCompound([face.copy() for face in doc.Left.Shape.Faces])
    faces.sewShape()
    low, high = doc.Low.Shape, doc.High.Shape
    results = {"sewn": faces, "nurbs": doc.Rod.Shape.toNurbs(), "split": doc.Split.Shape.removeSplitter(),
               "ruled": Part.makeShellFromWires([low, high]),
               "solid": Part.makeSolid(doc.Split.Shape.Shells[0])}
    return {name: [*describe(shape)[:-1], stable_names(shape, describe(shape)[-1])]
            for name, shape in results.items()}


def save_fault_baseline(folder):
    import FreeCAD as App

    doc = App.newDocument("Faults")
    route_sources(doc)
    for name in FAULTY:
        route_feature(doc, name)
    hole = doc.addObject("PartDesign::Hole", "Holes")
    hole.BaseFeature = doc.Split
    hole.Profile = (doc.Dots, [""])
    hole.Diameter, hole.DepthType, hole.Depth, hole.Refine = 2, 0, 4, True
    for name in ("DesignPadRefined", "DesignLoftCut", "DesignPocketRefined"):
        route_feature(doc, name).Refine = True
    doc.recompute()
    # The names contain the numbers of the objects, so both cases need the same document.
    doc.saveAs(str(folder / "faults.FCStd"))
    results = [fault_results(doc), fault_results(doc, refine=False), fault_scripts(doc),
               fault_results(doc, names=("Holes",))]
    # Else the test does not see whether a refinement ran.
    for name in FAULTY[:-1]:
        assert name == "RefineSplit" or results[0][name][2] < results[1][name][2], name
    (folder / "faults.json").write_text(json.dumps(results))
    App.closeDocument(doc.Name)


def check_faults(folder):
    """Give single requests to a fixture. Each request is one process here, so the helper can count."""
    import FreeCAD as App

    helper = folder / "bin" / "FreeCADOcctWorker"
    count, log = Path("count"), Path("test.log")
    crash = shlex.quote(os.environ["FCOW_FAULT_FIXTURE"])
    rules = shlex.quote(str(Path(os.environ["FCOW_FAULT_FIXTURE"]).with_name("OcctWorkerRuleFixture")))

    def install(requests, command):
        count.unlink(missing_ok=True)
        path = shlex.quote(str(count.absolute()))
        helper.unlink(missing_ok=True)
        helper.write_text(f"#!/bin/sh\nn=0\n[ -f {path} ] && read n < {path}\nn=$((n + 1))\n"
                          f"echo $n > {path}\ncase $n in {requests}) exec {command};; esac\n"
                          f'exec {shlex.quote(os.environ["FCOW_REAL_HELPER"])}\n')
        helper.chmod(0o700)

    def messages(call):
        start = len(log.read_text(errors="replace"))
        result = call()
        return result, log.read_text(errors="replace")[start:]

    refined, plain, scripts, holes = json.loads((folder / "faults.json").read_text())
    joined = [name for name in FAULTY if PART_ROUTES[name][-1] == "joined refine"]
    install("none", "false")
    doc = App.openDocument(str(folder / "faults.FCStd"))

    # The refinement has no room in the reply or no history. The operation stays, and FreeCAD asks
    # for the refinement alone.
    for rule in ("tight", "history"):
        install("*", f"{rules} {rule}")
        found, text = messages(lambda: fault_results(doc, names=joined))
        differ(found, {name: refined[name] for name in joined})
        assert "OCCT worker: joined refine completed" not in text, rule
        assert text.count("OCCT worker: refine completed") == len(joined), (rule, text)

    # OCCT cannot refine the shape. PartDesign and MultiFuse keep it without the refinement. The other
    # Part features stop with the error, as with the local code.
    install("*", f"{rules} refine")
    strict = ("FuseRefined", "MultiCommonRefined")
    kept = [name for name in joined if name not in strict]
    found, text = messages(lambda: fault_results(doc, names=kept))
    differ(found, {name: plain[name] for name in kept})
    assert "refine reply received" not in text
    for name in strict:
        feature = doc.getObject(name)
        previous = feature.Shape
        feature.touch()
        doc.recompute()
        assert not feature.isValid() and feature.Shape.isSame(previous), name

    # Above the limit FreeCAD computes these operations itself and says so.
    for operation, label in (("refine", "refine"), ("repair", "repair"), ("rebuild", "sewing")):
        install("*", f"{rules} limit {operation}")
        differ(fault_results(doc), refined)
        found, text = messages(lambda: fault_scripts(doc))
        differ(found, scripts)
        warning = "The model is too large for the OCCT worker: "
        assert warning in text, (operation, text)
        assert operation != "rebuild" or warning + "shell" in text, text

    # The cut with all holes fails. Hole then cuts them one by one and refines only the last cut.
    # The first requests are the profile face and the revolution of the hole.
    install("3", f"{rules} model")
    found, text = messages(lambda: fault_results(doc, names=("Holes",)))
    assert "boolean operation with compound failed" in text, text
    assert text.count("OCCT worker: boolean completed") == 3, text
    assert text.count("refine completed") == 1, text
    # The names come from another sequence of cuts than in OFF.
    assert same(found["Holes"][:-1], holes["Holes"][:-1]), (found, holes)

    # A crash at any request of a feature, not only at the first one.
    for name in ("DesignPadRefined", "DesignLoftCut", "DesignPocketRefined"):
        feature = doc.getObject(name)
        install("none", "false")
        feature.touch()
        doc.recompute()
        total = int(count.read_text())
        assert total > 1, name
        for number in range(1, total + 1):
            previous = feature.Shape
            install(number, crash)
            feature.touch()
            doc.recompute()
            assert int(count.read_text()) == number, (name, number)
            assert not feature.isValid(), (name, number)
            assert "OCCT worker exited abnormally" in feature.getStatusString(), (name, number)
            assert feature.Shape.isPartner(previous), (name, number)
            install("none", "false")
            feature.touch()
            doc.recompute()
            assert feature.isValid(), (name, number, feature.getStatusString())
            assert math.isclose(feature.Shape.Volume, previous.Volume), (name, number)
    App.closeDocument(doc.Name)


def check_old_box(doc):
    """FreeCAD 0.7 saved the position of a box as x, y and z. Reading it computes the box again."""
    import zipfile
    import FreeCAD as App

    new, old = Path.cwd() / "new.FCStd", Path.cwd() / "old.FCStd"
    source = App.newDocument("Old")
    source.addObject("Part::Box", "Box")
    source.recompute()
    source.saveAs(str(new))
    App.closeDocument(source.Name)
    with zipfile.ZipFile(new) as before, zipfile.ZipFile(old, "w") as after:
        for item in before.namelist():
            data = before.read(item)
            if item == "Document.xml":
                head, objects = data.split(b"<ObjectData", 1)
                count = int(re.search(rb'<Properties Count="([0-9]+)"', objects)[1])
                objects = objects.replace(b'<Properties Count="%d"' % count,
                                          b'<Properties Count="%d"' % (count + 1), 1)
                objects = objects.replace(
                    b'<Property name="Height"', b'<Property name="x" type="App::PropertyDistance">'
                    b'<Float value="3"/></Property><Property name="Height"', 1)
                data = head + b"<ObjectData" + objects
            after.writestr(item, data)

    def failures():
        log = Path(App.ConfigGet("LoggingFileName")).read_text(errors="replace")
        return log.count("Reading failed from embedded file")

    count = failures()
    source = App.openDocument(str(old))
    assert source.Box.Shape.BoundBox.XMin == 3 and failures() == count, source.Box.Shape.BoundBox
    App.closeDocument(source.Name)
    with crashing_helper():
        App.closeDocument(App.openDocument(str(old)).Name)
    assert failures() == count + 1


def check_policy(case):
    """Each mode isolates its own operations and no other."""
    import FreeCAD as App
    import Part

    V = App.Vector
    log = Path(App.ConfigGet("LoggingFileName"))
    face = Part.Face(Part.makePolygon([V(), V(4, 0, 0), V(4, 3, 0), V()]))
    face.exportBrep("face.brep")

    def unified():
        maker = Part.ShapeUpgrade.UnifySameDomain(face)
        maker.build()
        return maker.shape()

    for modes, call in ((("primitive",), lambda: Part.makeBox(1, 2, 3)),
                        (("primitive",), lambda: Part.makeHelix(1, 3, 2)),
                        (("extrusion",), lambda: face.extrude(V(0, 0, 1))),
                        (("revolution",), lambda: face.revolve(V(9, 0, 0), V(0, 1, 0), 90)),
                        (("transform",), lambda: face.mirror(V(), V(1, 0, 0))),
                        (("transform",), lambda: face.scaled(2)),
                        (("face",), lambda: Part.Face(face.OuterWire)),
                        (("surface",), lambda: Part.makeRuledSurface(face.Edges[0], face.Edges[1])),
                        (("import",), lambda: Part.read("face.brep")),
                        (("export",), lambda: (face.exportStep("face.step"), face)[1]),
                        (("mesh",), lambda: (face.copy().tessellate(0.1), face)[1]),
                        (("pipe",), lambda: Part.Wire(Part.makeLine(V(), V(0, 0, 5))).makePipe(face.OuterWire)),
                        (("script",), unified),
                        # The cut returns a shell, which FreeCAD repairs.
                        (("boolean", "repair"), lambda: face.cut(face.translated(V(1, 0, 0))))):
        before = log.read_text(errors="replace").count(" reply received")
        assert call().isValid()
        replies = log.read_text(errors="replace").count(" reply received") - before
        assert replies == (case in modes), (case, modes, replies)


def check_area_crash():
    """CAM must not return wires as if they were faces."""
    import Part

    try:
        import Path
        Path.Area
    except (ImportError, AttributeError):
        return  # built without CAM
    area = Path.Area()
    area.setParams(Fill=1)
    area.add(Part.makeCircle(5))
    assert area.getShape().Faces
    area = Path.Area()
    area.setParams(Fill=1)
    area.add(Part.makeCircle(5))
    with crashing_helper():
        assert "OCCT worker exited abnormally" in raised(area.getShape)


def check_drawing_crash():
    """A lost worker must not escape from the area dimension."""
    import FreeCAD as App
    import Part

    doc = App.newDocument("DrawingCrash")
    plate = doc.addObject("Part::Feature", "Plate")
    plate.Shape = Part.makeBox(20, 20, 2).cut(Part.makeCylinder(4, 2, App.Vector(10, 10, 0)))
    page = doc.addObject("TechDraw::DrawPage", "Page")
    page.Template = doc.addObject("TechDraw::DrawSVGTemplate", "Template")
    view = doc.addObject("TechDraw::DrawViewPart", "View")
    page.addView(view)
    view.Source = [plate]
    view.Direction = (0, 0, 1)
    doc.recompute()
    dimension = doc.addObject("TechDraw::DrawViewDimension", "Dimension")
    page.addView(dimension)
    dimension.Type = "Area"
    dimension.References2D = [(view, "Face0")]
    doc.recompute()
    area = dimension.getRawValue()
    assert math.isclose(area, 400 - 16 * math.pi, rel_tol=1e-6), area
    with crashing_helper():
        dimension.touch()
        doc.recompute()
    assert dimension.isValid(), dimension.getStatusString()
    area = dimension.getRawValue()
    assert math.isclose(area, 400 - 16 * math.pi, rel_tol=1e-6), area
    App.closeDocument(doc.Name)


def check_rejected_result(kind):
    import FreeCAD as App

    doc = App.newDocument("MultipleSolids")
    left = doc.addObject("Part::Box", "Left")
    right = doc.addObject("Part::Box", "Right")
    right.Placement.Base = App.Vector(20, 0, 0)
    pair = doc.addObject("Part::Compound", "Pair")
    pair.Links = [left, right]
    doc.recompute()
    body = doc.addObject("PartDesign::Body", "Body")
    body.AllowCompound = True
    body.BaseFeature = pair
    doc.recompute()
    feature = body.newObject("PartDesign::" + kind, kind)
    feature.Base = (body.Group[0], ["Edge1"])
    prop = "Radius" if kind == "Fillet" else "Size"
    setattr(feature, prop, 1)
    feature.Refine = False
    doc.recompute()
    assert feature.isValid() and len(feature.Shape.Solids) == 2
    previous, placement = feature.Shape, feature.Placement
    body.AllowCompound = False
    setattr(feature, prop, 2)
    for refine in (False, True):
        feature.Refine = refine
        doc.recompute()
        assert not feature.isValid() and "multiple solids" in feature.getStatusString()
        assert previous.isSame(feature.Shape) and placement == feature.Placement
    body.AllowCompound = True
    feature.touch()
    doc.recompute()
    assert feature.isValid() and feature.Shape.Volume < previous.Volume
    App.closeDocument(doc.Name)


def check_cancellation(kind, cancel):
    import FreeCAD as App

    doc = App.newDocument("Cancel")
    body = doc.addObject("PartDesign::Body", "Body")
    box = body.newObject("PartDesign::AdditiveBox", "Box")
    box.Length = box.Width = box.Height = 10
    doc.recompute()
    feature = body.newObject("PartDesign::" + kind, kind)
    feature.Base = (box, ["Edge1"])
    prop = "Radius" if kind == "Fillet" else "Size"
    setattr(feature, prop, 1)
    doc.recompute()
    assert feature.isValid()
    for after_reply in (False, True):
        previous, placement = feature.Shape, feature.Placement
        box.Placement.Base = App.Vector(3 + after_reply, 0, 0)
        box.recompute()
        setattr(feature, prop, 2 + after_reply)
        received = cancel.cancelRecompute(feature, after_reply)
        assert received == after_reply
        assert feature.getStatusString() == "User abort"
        assert placement != box.Placement and feature.Placement == placement
        assert feature.Shape.isSame(previous)
        doc.recompute()
        assert feature.isValid() and feature.Placement == box.Placement
        assert feature.Shape.Volume < previous.Volume
    App.closeDocument(doc.Name)


def check_crash():
    """Only replace a private copy's helper, never the installed executable."""
    import FreeCAD as App

    home = Path.cwd()
    helper = home.parent / "bin" / "FreeCADOcctWorker"
    real = Path(os.environ["FCOW_REAL_HELPER"])
    helper.symlink_to(real)
    other = App.newDocument("Unsaved")
    marker = other.addObject("Part::Box", "Marker")
    marker.Length = 42
    doc = App.newDocument("Recovery")
    doc.UndoMode = 1
    body = doc.addObject("PartDesign::Body", "Body")
    box = body.newObject("PartDesign::AdditiveBox", "Box")
    box.Length = box.Width = box.Height = 10
    doc.recompute()
    feature = body.newObject("PartDesign::Fillet", "Fillet")
    feature.Base = (box, ["Edge1"])
    feature.Radius = 1
    doc.recompute()
    assert feature.isValid()
    previous, placement = feature.Shape, feature.Placement
    original, failed = home / "original.FCStd", home / "failed.FCStd"
    doc.saveAs(str(original))
    saved = original.read_bytes()
    doc.openTransaction("Recompute with a crashing helper")
    box.Placement.Base = App.Vector(5, 0, 0)
    doc.recompute([box])
    feature.Radius = 2
    helper.unlink()
    helper.symlink_to(os.environ["FCOW_FAULT_FIXTURE"])
    try:
        doc.recompute()
    finally:
        helper.unlink()
        helper.symlink_to(real)
    doc.commitTransaction()
    assert not feature.isValid() and "OCCT worker exited abnormally" in feature.getStatusString()
    assert feature.Shape.isSame(previous) and feature.Placement == placement
    assert marker.Length.Value == 42 and not other.FileName
    # Save before undo or repair. The original must remain byte-identical.
    doc.saveAs(str(failed))
    doc.undo()
    doc.recompute()
    assert feature.isValid() and feature.Radius.Value == 1
    assert math.isclose(feature.Shape.Volume, previous.Volume) and feature.Placement == placement
    App.closeDocument(doc.Name)
    doc = App.openDocument(str(failed))
    feature = doc.Fillet
    assert feature.Radius.Value == 2
    assert doc.Box.Placement.Base == App.Vector(5, 0, 0)
    feature.Refine = not feature.Refine
    doc.recompute()
    assert feature.isValid() and feature.Shape.isValid()
    assert feature.Placement == doc.Box.Placement and feature.Shape.Volume < previous.Volume
    assert original.read_bytes() == saved
    assert marker.Length.Value == 42 and not other.FileName
    App.closeDocument(doc.Name)
    App.closeDocument(other.Name)


def check_recovery_suite():
    import unittest
    from PartDesignTests.TestChamfer import TestChamfer
    from PartDesignTests.TestFillet import TestFillet

    tests = unittest.TestSuite([
        TestFillet("testWorkerFailurePreservesDocumentsAndInvalidatesRefineCache"),
        TestFillet("testWorkerErrorDefersPlacementUntilSuccess"),
        TestChamfer("testChamferDirectionsAndRecovery"),
        TestChamfer("testUnknownChamferTypeAfterReopen"),
        TestChamfer("testUseAllEdgesReportsGeometryErrors"),
    ])
    expected = tests.countTestCases()
    result = unittest.TextTestRunner(verbosity=2).run(tests)
    if not result.wasSuccessful() or result.skipped or result.testsRun != expected:
        raise RuntimeError("Incomplete isolated PartDesign recovery suite")


def exercise(case):
    import FreeCAD as App
    import Part
    import PartDesign  # noqa: F401

    if case == "faults":
        check_faults(Path.cwd().parent)
        print("WORKER_TEST_OK", case)
        return
    if case == "callerfaults":
        callers.check_faults(Path.cwd().parent, globals())
        print("WORKER_TEST_OK", case)
        return
    if case == "cancel":
        files = {p.suffix[1:]: str(p) for p in (Path.cwd().parent / "files").iterdir()}
        cancel = load_module("OcctWorkerCancel", os.environ["FCOW_CANCEL"])
        check_route_cancellation(cancel)
        callers.check_cancellation(cancel, files, globals())
        print("WORKER_TEST_OK", case)
        return
    if case in SINGLE_MODES:
        check_policy(case)
        # A step that the policy excludes must run in FreeCAD, not nowhere.
        check_routes(case, Path.cwd().parent)
        if case in callers.MODES:
            callers.check(case, Path.cwd().parent, globals())
        print("WORKER_TEST_OK", case)
        return

    # Changing the environment after loading Part must not change routing.
    os.environ["FREECAD_OCCT_WORKER"] = "all" if case == "off" else "off"
    assert Part._occtWorkerFillet == Part._occtWorkerChamfer == (case != "off")

    if case == "default":
        # One isolated operation per call, and one for the cube. Verify the boundary before later
        # model failures or memory-based retirement can affect the count.
        launches = Path("launches")
        for batch, expected in ((499, 1), (499, 1), (1, 2)):
            doc = App.newDocument("Reuse")
            try:
                cube = Part.makeBox(10, 10, 10)
                for _ in range(batch):
                    result = cube.makeFillet(1, [cube.Edges[0]])
                    assert result.isValid()
            finally:
                App.closeDocument(doc.Name)
            pids = launches.read_text().splitlines()
            assert len(pids) == expected, pids

    if case == "crash":
        check_crash()
        check_part_crash()
        check_route_crash()
        check_area_crash()
        check_drawing_crash()
        check_views(case, None)
        callers.check(case, Path.cwd().parent, globals())
        print("WORKER_TEST_OK", case)
        return

    def box(x=0):
        body = doc.addObject("PartDesign::Body", "Body")
        source = body.newObject("PartDesign::AdditiveBox", "Box")
        source.Length, source.Width, source.Height = 10, 10, 10
        source.Placement = App.Placement(App.Vector(x, 0, 0), App.Rotation())
        doc.recompute()
        return body, source

    for name in ("Fillet", "Chamfer", "Boolean", "Offset"):
        seed = Path.cwd().parent / f"Worker{name}.FCStd"
        if case == "missing":
            doc = App.openDocument(str(seed))
            feature = doc.Result
            previous = feature.Shape
            feature.touch()
            doc.recompute()
            status = feature.getStatusString()
            assert not feature.isValid() and "Cannot start OCCT worker" in status, (name, status)
            assert feature.Shape.isPartner(previous), name
            App.closeDocument(doc.Name)
            continue
        doc = App.newDocument("Worker" + name)
        try:
            if name == "Offset":
                plane = doc.addObject("Part::Feature", "Plane")
                plane.Shape = Part.makePlane(12, 8)
                doc.recompute()
                feature = doc.addObject("Part::Offset", "Result")
                feature.Source, feature.Value, feature.Fill = plane, 1.5, True
                volume = 144
            else:
                body, source = box()
                if name == "Boolean":
                    tool, _ = box(5)
                    feature = body.newObject("PartDesign::Boolean", "Result")
                    feature.setObjects([tool])
                    feature.Type = 0
                    volume = 1500
                else:
                    feature = body.newObject("PartDesign::" + name, "Result")
                    feature.Base = (source, ["Edge1"])
                    if name == "Chamfer":
                        feature.Size = 1
                        volume = 995
                    else:
                        feature.Radius = 1
                        volume = 990 + 2.5 * math.pi
            doc.recompute()
            status = feature.getStatusString()
            assert feature.isValid(), (name, status)
            shape = feature.Shape
            assert shape.isValid() and len(shape.Solids) == 1, name
            assert math.isclose(shape.Volume, volume, abs_tol=1e-6), (name, shape.Volume)
            assert shape.ElementMap, name
            if case == "off":
                doc.saveAs(str(seed))
        finally:
            App.closeDocument(doc.Name)
    if case == "missing":
        check_part_missing(Path.cwd().parent)
        check_route_missing(Path.cwd().parent)
        check_solids(case, Path.cwd().parent)
        check_views(case, Path.cwd().parent)
        callers.check(case, Path.cwd().parent, globals())
    else:
        check_part(case, Path.cwd().parent)
        if case == "off":
            saved_sources(Path.cwd().parent, save=True)
        check_routes(case, Path.cwd().parent)
        check_solids(case, Path.cwd().parent)
        check_views(case, Path.cwd().parent)
        check_fillet(case, Path.cwd().parent)
        check_chamfer_links(case, Path.cwd().parent)
        callers.check(case, Path.cwd().parent, globals())
    if case == "off":
        save_fault_baseline(Path.cwd().parent)
    if case in ("off", "all"):
        check_part_errors(case)
    if case == "all":
        cancel = load_module("OcctWorkerCancel", os.environ["FCOW_CANCEL"])
        for kind in ("Fillet", "Chamfer"):
            check_rejected_result(kind)
            check_cancellation(kind, cancel)
            check_part_cancellation(kind, cancel)
        check_recovery_suite()
    print("WORKER_TEST_OK", case)


def run_case(case, root, command, fixture, cancel):
    """Run one case in its own folder, which has its own helper."""
    folder = root / case
    home = folder / "home"
    home.mkdir(parents=True)
    if case != "off":
        for item in (root / "off").iterdir():
            if item.is_file():
                os.link(item, folder / item.name)
            elif item.name == "files":
                (folder / item.name).symlink_to(item, target_is_directory=True)
    # Keep the installed binary and helper intact. Only the copied
    # executable's home lacks bin/FreeCADOcctWorker.
    isolated = folder / "bin" / command.name
    isolated.parent.mkdir()
    shutil.copy2(command, isolated)
    for name in ("lib", "Mod", "Ext", "data", "share"):
        target = command.parent.parent / name
        if target.exists():
            (folder / name).symlink_to(target, target_is_directory=True)
    log = home / "test.log"
    env = dict(os.environ, HOME=str(home), FREECAD_USER_HOME=str(home),
               XDG_CONFIG_HOME=str(home), PYTHONDONTWRITEBYTECODE="1",
               FREECAD_OCCT_WORKER=case if case in ("off", *SINGLE_MODES) else "all",
               FCOW_TEST_CASE=case, FCOW_CANCEL=str(cancel),
               FCOW_REAL_HELPER=str(command.with_name("FreeCADOcctWorker")),
               FCOW_FAULT_FIXTURE=str(fixture))
    exe = isolated if case in ("off", "default", "missing", "crash", "faults", "callerfaults") else command
    if case == "faults":
        env["FREECAD_OCCT_WORKER_PERSISTENT"] = "0"
    if case == "default":
        env.pop("FREECAD_OCCT_WORKER")
        env.pop("FREECAD_OCCT_WORKER_PERSISTENT", None)
    launches = home / "launches"
    if case in ("default", "off"):
        helper = isolated.with_name("FreeCADOcctWorker")
        helper.write_text("#!/bin/sh\n"
                          f'echo "$$" >> {shlex.quote(str(launches))}\n'
                          f'exec {shlex.quote(env["FCOW_REAL_HELPER"])} "$@"\n')
        helper.chmod(0o700)
    proc = subprocess.run([exe, "--log-file", log, Path(__file__).resolve()],
                          cwd=home, env=env, text=True, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, timeout=240)
    if proc.returncode or "WORKER_TEST_OK " + case not in proc.stdout:
        raise RuntimeError(case + "\n" + proc.stdout[-1800:])
    text = log.read_text(errors="replace")
    if case == "off":
        assert not launches.exists()
    if case in ("faults", "callerfaults"):
        return
    if case in SINGLE_MODES:
        assert "OCCT worker:" in text, case
        if case in callers.MODES:
            found = set(re.findall(r"OCCT worker: (.+) completed", text))
            assert found == set(callers.MODES[case]), (case, found)
        return
    if case == "crash":
        if "OCCT worker exited abnormally" not in text:
            raise RuntimeError("Missing worker crash diagnostic")
        return
    if case in ("all", "cancel"):
        for op in (("fillet", "chamfer", "Part fillet", "Part chamfer") if case == "all"
                   else {route for *_, route in PART_ROUTES.values()}):
            if op == "joined refine":
                continue  # It has no reply of its own.
            replies = text.count(f"OCCT worker: {op} reply received")
            published = text.count(f"OCCT worker: {op} completed")
            if replies <= published:
                raise RuntimeError(f"Rejected {op} replies counted as successful")
        if "OCCT computation cancelled" in text:
            raise RuntimeError("Cancellation reported as a modelling error")
    if case == "cancel":
        return
    if case == "all":
        wires = text.split("Many wires begin")[1].split("Many wires end")[0]
        if wires.count(" reply received") != 3:
            raise RuntimeError("A sketch must send one request for its wires, one for their repair and one for its faces")
    for op in ("fillet", "chamfer", "boolean", "offset", "Part fillet", "Part chamfer", *callers.ROUTES,
               *{route for *_, route in PART_ROUTES.values()}):
        if ("OCCT worker: " + op + " completed" in text) != (case in ("all", "default")):
            raise RuntimeError(f"Unexpected routing for {case} {op}")


def run(command, fixture, cancel):
    with tempfile.TemporaryDirectory() as tmp:
        cases = ["all", "missing", "crash", "cancel", "faults", *SINGLE_MODES]
        if os.environ.get("FREECAD_OCCT_WORKER_PERSISTENT") != "0":
            cases.append("callerfaults")  # Hundreds of requests, too slow with one process for each.
        if sys.platform == "darwin":
            cases.insert(0, "default")

        def start(case):
            run_case(case, Path(tmp), command, fixture, cancel)

        start("off")  # The others compare their results with the files of this case.
        with ThreadPoolExecutor(max_workers=4) as pool:
            list(pool.map(start, cases))


if "FreeCAD" in sys.modules:
    try:
        exercise(os.environ["FCOW_TEST_CASE"])
    except BaseException:
        # FreeCADCmd runs a failed script a second time, which can hide the failure.
        traceback.print_exc(limit=-3, file=sys.stdout)
        sys.stdout.flush()
        os._exit(1)
elif __name__ == "__main__":
    run(*(Path(arg).absolute() for arg in sys.argv[1:]))
