# SPDX-License-Identifier: LGPL-2.1-or-later
"""Run each policy in a fresh FreeCADCmd, with all four operations per process."""
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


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
    assert arc_target() == initial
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
        assert initial == target
        for actual, expected in zip(samples, local):
            assert actual[:5] == expected[:5], (actual, expected)
            assert all(math.isclose(a, b, rel_tol=1e-9, abs_tol=1e-7)
                       for a, b in zip(actual[5:], expected[5:])), (actual, expected)


def exercise(case):
    import FreeCAD as App
    import Part
    import PartDesign  # noqa: F401

    # Changing the environment after loading Part must not change routing.
    os.environ["FREECAD_OCCT_WORKER"] = "all" if case == "off" else "off"
    assert Part._occtWorkerFillet == Part._occtWorkerChamfer == (case != "off")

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
    print("WORKER_TEST_OK", case)


def run(command):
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
        for case in ("off", "all", "missing"):
            home = root / case
            home.mkdir()
            log = home / "test.log"
            env = dict(os.environ, HOME=str(home), FREECAD_USER_HOME=str(home),
                       XDG_CONFIG_HOME=str(home), PYTHONDONTWRITEBYTECODE="1",
                       FREECAD_OCCT_WORKER="off" if case == "off" else "all",
                       FCOW_TEST_CASE=case)
            exe = isolated if case == "missing" else command
            proc = subprocess.run([exe, "--log-file", log, Path(__file__).resolve()],
                                  cwd=home, env=env, text=True, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, timeout=35)
            if proc.returncode or "WORKER_TEST_OK " + case not in proc.stdout:
                raise RuntimeError(case + "\n" + proc.stdout[-1800:])
            text = log.read_text(errors="replace")
            for op in ("fillet", "chamfer", "boolean", "offset"):
                if ("OCCT worker: " + op + " completed" in text) != (case == "all"):
                    raise RuntimeError(f"Unexpected routing for {case} {op}")


if "FreeCAD" in sys.modules:
    exercise(os.environ["FCOW_TEST_CASE"])
elif __name__ == "__main__":
    run(Path(sys.argv[1]).absolute())
