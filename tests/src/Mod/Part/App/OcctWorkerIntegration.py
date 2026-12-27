# SPDX-License-Identifier: LGPL-2.1-or-later
"""Run each policy in a fresh FreeCADCmd, with all operations per process."""
import contextlib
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


def describe(shape):
    """Volume, counts and the geometry behind every mapped name."""
    assert shape.isValid()
    names = {}
    for name, index in shape.ElementMap.items():
        element = shape.getElement(index)
        points = sorted([round(x, 6) for x in v.Point] for v in element.Vertexes)
        names[name] = [index, element.ShapeType, element.Orientation, points,
                       element.Length, element.Area]
    return [shape.Volume, len(shape.Solids), len(shape.Faces), len(shape.Edges),
            len(shape.Vertexes), names]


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


def check_part_missing():
    import FreeCAD as App

    doc = App.newDocument("PartMissing")
    box = doc.addObject("Part::Box", "Box")
    doc.recompute()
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
}
# These results have no element names of their own in OFF either.
UNNAMED = ("OffsetCircle", "DesignHelix")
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
    # The sources must not need the worker, because some checks break it.
    ring = doc.addObject("Part::Face", "Ring")
    ring.FaceMakerClass = "Part::FaceMakerBullseye"
    frame = doc.addObject("Part::Feature", "Frame")
    frame.Shape = Part.makePolygon([App.Vector(*xy, 0) for xy in
                                    ((0, 0), (10, 0), (10, 10), (0, 10), (0, 0))])
    hole = doc.addObject("Part::Feature", "Hole")
    hole.Shape = Part.makePolygon([App.Vector(*xy, 0) for xy in
                                   ((3, 3), (6, 3), (6, 6), (3, 6), (3, 3))])
    ring.Sources = [frame, hole]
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
    corners = [App.Vector(*xy, 0) for xy in ((0, 0), (10, 0), (10, 7), (7, 10), (0, 10))]
    notched = doc.addObject("Part::Feature", "Notched")
    notched.Shape = Part.Face(Part.makePolygon(corners + corners[:1])).extrude(App.Vector(0, 0, 8))
    for name, z in (("Roof", 8), ("Cover", 18)):
        plane = doc.addObject("Part::Feature", name)
        plane.Shape = Part.makePlane(40, 40, App.Vector(-20, -20, 0))
        plane.Placement = App.Placement(App.Vector(0, 0, z), App.Rotation(App.Vector(1, 0, 0), 10))
    doc.recompute()


def route_feature(doc, name):
    def value(item):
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
        setattr(feature, key, value(item))
    return feature


# Together with the box, the circle and the rod, these are inputs of every route.
MOVED = ("Path", "Square", "Hole", "Low", "LowSketch", "CoilSketch", "HollowLow", "Wall", "Spot", "Dots",
         "Notched")


def route_move(doc, step):
    """Change the shared inputs, so that every route must compute a new result."""
    doc.Left.Length = 10 + step
    doc.Circle.Radius = 3 + step
    doc.Rod.Height = 30 + step
    for name in MOVED:
        doc.getObject(name).Placement.Base.x += 0.1 * step
        doc.getObject(name).touch()
    doc.recompute()


def check_routes(case, folder):
    """Compare every route with OFF: geometry, element names and saved links."""
    import FreeCAD as App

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
            shape = describe(feature.Shape)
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

    left, right, rod = doc.Left.Shape, doc.Right.Shape, doc.Rod.Shape
    upward, levels = App.Vector(0, 0, 1), [1, 4.5, 9]
    shell = left.Shells[0]
    fused, fuse_map = left.generalFuse([right, rod], 1e-6)
    scripts = {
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
    far = left.copy()
    far.translate(App.Vector(100, 0, 0))
    empty = left.section(far)
    assert not empty.isNull() and not empty.Edges
    App.closeDocument(doc.Name)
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
    section = view("Cut", "Section", Source=solids, BaseView=front, SectionNormal=(1, 0, 0),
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
    found["faces"] = [[face.Area, *face.CenterOfMass] for face in
                      section.getSectionFaces()] if hasattr(section, "getSectionFaces") else []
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


def check_route_cancellation(cancel):
    import FreeCAD as App

    doc = App.newDocument("RouteCancel")
    route_sources(doc)
    for name in PART_ROUTES:
        feature = route_feature(doc, name)
        doc.recompute()
        assert feature.isValid(), (name, feature.getStatusString())
        for after_reply in (False, True):
            previous = feature.Shape
            feature.touch()
            assert cancel.cancelRecompute(feature, after_reply) == after_reply, name
            assert feature.getStatusString() == "User abort", (name, feature.getStatusString())
            assert feature.Shape.isSame(previous), name
            doc.recompute()
            assert feature.isValid(), (name, feature.getStatusString())
        doc.removeObject(name)
    App.closeDocument(doc.Name)


def check_route_missing():
    import FreeCAD as App

    doc = App.newDocument("RouteMissing")
    route_sources(doc)
    # A plain hole reaches the Boolean without building an isolated thread first.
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
        feature = route_feature(doc, name)
        doc.recompute()
        assert not feature.isValid() and feature.Shape.isNull(), name
        assert "Cannot start OCCT worker" in feature.getStatusString(), name
    App.closeDocument(doc.Name)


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

    doc = App.newDocument("RouteCrash")
    route_sources(doc)
    features = [route_feature(doc, name) for name in PART_ROUTES]
    doc.recompute()
    previous = [feature.Shape for feature in features]
    with crashing_helper():
        route_move(doc, 1)
    for feature, shape in zip(features, previous):
        assert not feature.isValid(), feature.Name
        assert "OCCT worker exited abnormally" in feature.getStatusString(), feature.Name
        # PartDesign moves a feature to its sketch before it computes the shape.
        kept = "isPartner" if feature.TypeId.startswith("PartDesign") else "isSame"
        assert getattr(feature.Shape, kept)(shape), feature.Name
    doc.recompute()
    for feature in features:
        assert feature.isValid(), (feature.Name, feature.getStatusString())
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

    # Changing the environment after loading Part must not change routing.
    os.environ["FREECAD_OCCT_WORKER"] = "all" if case == "off" else "off"
    assert Part._occtWorkerFillet == Part._occtWorkerChamfer == (case != "off")

    if case == "default":
        # One isolated operation per call. Verify the boundary before later
        # model failures or memory-based retirement can affect the count.
        launches = Path("launches")
        for batch, expected in ((500, 1), (500, 1), (1, 2)):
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
        check_views(case, None)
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
            if case == "missing":
                assert not feature.isValid() and "Cannot start OCCT worker" in status, (name, status)
                assert feature.Shape.isNull(), name
            else:
                assert feature.isValid(), (name, status)
                shape = feature.Shape
                assert shape.isValid() and len(shape.Solids) == 1, name
                assert math.isclose(shape.Volume, volume, abs_tol=1e-6), (name, shape.Volume)
                assert shape.ElementMap, name
        finally:
            App.closeDocument(doc.Name)
    if case == "missing":
        check_part_missing()
        check_route_missing()
        check_views(case, None)
    else:
        check_part(case, Path.cwd().parent)
        check_routes(case, Path.cwd().parent)
        check_views(case, Path.cwd().parent)
        check_fillet(case, Path.cwd().parent)
        check_chamfer_links(case, Path.cwd().parent)
    if case in ("off", "all"):
        check_part_errors(case)
    if case == "all":
        import importlib.util

        spec = importlib.util.spec_from_file_location("OcctWorkerCancel", os.environ["FCOW_CANCEL"])
        cancel = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cancel)
        for kind in ("Fillet", "Chamfer"):
            check_rejected_result(kind)
            check_cancellation(kind, cancel)
            check_part_cancellation(kind, cancel)
        check_route_cancellation(cancel)
        check_recovery_suite()
    print("WORKER_TEST_OK", case)


def run(command, fixture, cancel):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        # Keep the installed binary and helper intact. Only the copied
        # executable's home lacks bin/FreeCADOcctWorker.
        isolated = root / "bin" / command.name
        isolated.parent.mkdir()
        shutil.copy2(command, isolated)
        for name in ("lib", "Mod", "Ext", "data", "share"):
            target = command.parent.parent / name
            if target.exists():
                (root / name).symlink_to(target, target_is_directory=True)
        cases = ["off", "all", "missing", "crash"]
        if sys.platform == "darwin":
            cases.insert(1, "default")
        for case in cases:
            home = root / case
            home.mkdir()
            log = home / "test.log"
            env = dict(os.environ, HOME=str(home), FREECAD_USER_HOME=str(home),
                       XDG_CONFIG_HOME=str(home), PYTHONDONTWRITEBYTECODE="1",
                       FREECAD_OCCT_WORKER="off" if case == "off" else "all",
                       FCOW_TEST_CASE=case, FCOW_CANCEL=str(cancel),
                       FCOW_REAL_HELPER=str(command.with_name("FreeCADOcctWorker")),
                       FCOW_FAULT_FIXTURE=str(fixture))
            exe = isolated if case in ("missing", "crash") else command
            if case == "default":
                env.pop("FREECAD_OCCT_WORKER")
                env.pop("FREECAD_OCCT_WORKER_PERSISTENT", None)
            if case in ("default", "off"):
                exe = isolated
                helper = isolated.with_name("FreeCADOcctWorker")
                launches = home / "launches"
                helper.write_text("#!/bin/sh\n"
                                  f'echo "$$" >> {shlex.quote(str(launches))}\n'
                                  f'exec {shlex.quote(env["FCOW_REAL_HELPER"])} "$@"\n')
                helper.chmod(0o700)
            proc = subprocess.run([exe, "--log-file", log, Path(__file__).resolve()],
                                  cwd=home, env=env, text=True, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=60)
            if proc.returncode or "WORKER_TEST_OK " + case not in proc.stdout:
                raise RuntimeError(case + "\n" + proc.stdout[-1800:])
            text = log.read_text(errors="replace")
            if case in ("default", "off"):
                helper.unlink()
            if case == "off":
                assert not launches.exists()
            if case == "crash":
                if "OCCT worker exited abnormally" not in text:
                    raise RuntimeError("Missing worker crash diagnostic")
                continue
            if case == "all":
                for op in ("fillet", "chamfer", "Part fillet", "Part chamfer",
                           *{route for *_, route in PART_ROUTES.values()}):
                    if op == "extrusion loft":
                        continue  # A cancelled taper stops at its first request, the offset.
                    replies = text.count(f"OCCT worker: {op} reply received")
                    published = text.count(f"OCCT worker: {op} completed")
                    if replies <= published:
                        raise RuntimeError(f"Rejected {op} replies counted as successful")
                if "OCCT computation cancelled" in text:
                    raise RuntimeError("Cancellation reported as a modelling error")
            for op in ("fillet", "chamfer", "boolean", "offset", "Part fillet", "Part chamfer",
                       *{route for *_, route in PART_ROUTES.values()}):
                if ("OCCT worker: " + op + " completed" in text) != (case in ("all", "default")):
                    raise RuntimeError(f"Unexpected routing for {case} {op}")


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
