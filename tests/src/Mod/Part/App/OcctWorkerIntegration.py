# SPDX-License-Identifier: LGPL-2.1-or-later
"""Run each policy in a fresh FreeCADCmd, with all four operations per process."""
import math
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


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
