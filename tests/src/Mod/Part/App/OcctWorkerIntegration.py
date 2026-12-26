# SPDX-License-Identifier: LGPL-2.1-or-later
"""Run each policy in a fresh FreeCADCmd, with all four operations per process."""
import json
import math
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import sys
import tempfile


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

    if case == "crash":
        check_crash()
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
    if case != "missing":
        check_fillet(case, Path.cwd().parent)
        check_chamfer_links(case, Path.cwd().parent)
    if case == "all":
        import importlib.util

        spec = importlib.util.spec_from_file_location("OcctWorkerCancel", os.environ["FCOW_CANCEL"])
        cancel = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cancel)
        for kind in ("Fillet", "Chamfer"):
            check_rejected_result(kind)
            check_cancellation(kind, cancel)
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
                exe = isolated
                helper = isolated.with_name("FreeCADOcctWorker")
                launches = home / "launches"
                helper.write_text("#!/bin/sh\n"
                                  f'echo "$$" >> {shlex.quote(str(launches))}\n'
                                  f'exec {shlex.quote(env["FCOW_REAL_HELPER"])} "$@"\n')
                helper.chmod(0o700)
            proc = subprocess.run([exe, "--log-file", log, Path(__file__).resolve()],
                                  cwd=home, env=env, text=True, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=35)
            if proc.returncode or "WORKER_TEST_OK " + case not in proc.stdout:
                raise RuntimeError(case + "\n" + proc.stdout[-1800:])
            text = log.read_text(errors="replace")
            if case == "default":
                helper.unlink()
                # All four operations and both saved documents share one worker.
                assert len(launches.read_text().splitlines()) == 1
            if case == "crash":
                if "OCCT worker exited abnormally" not in text:
                    raise RuntimeError("Missing worker crash diagnostic")
                continue
            if case == "all":
                for op in ("fillet", "chamfer"):
                    replies = text.count(f"OCCT worker: {op} reply received")
                    published = text.count(f"OCCT worker: {op} completed")
                    if replies <= published:
                        raise RuntimeError(f"Rejected {op} replies counted as successful")
            for op in ("fillet", "chamfer", "boolean", "offset"):
                if ("OCCT worker: " + op + " completed" in text) != (case in ("all", "default")):
                    raise RuntimeError(f"Unexpected routing for {case} {op}")


if "FreeCAD" in sys.modules:
    exercise(os.environ["FCOW_TEST_CASE"])
elif __name__ == "__main__":
    run(*(Path(arg).absolute() for arg in sys.argv[1:]))
