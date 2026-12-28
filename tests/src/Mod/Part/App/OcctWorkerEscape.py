# SPDX-License-Identifier: LGPL-2.1-or-later
"""Exercise real Qt Escape delivery at a recompute boundary in an isolated GUI."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time
import unittest


class TestWorkerEscape(unittest.TestCase):
    def make_batch(self, doc, kind):
        import FreeCAD as App
        import PartDesign  # noqa: F401

        def box(x):
            body = doc.addObject("PartDesign::Body", "Body")
            base = body.newObject("PartDesign::AdditiveBox", "Box")
            base.Length, base.Width, base.Height = 10, 10, 10
            base.Placement = App.Placement(App.Vector(x, 0, 0), App.Rotation())
            return body, base

        if kind == "Offset":
            source = doc.addObject("Part::Box", "Source")
            doc.recompute()
            for _ in range(32):
                feature = doc.addObject("Part::Offset", "Result")
                feature.Source = source
                feature.Value = 1
                feature.Visibility = False
                yield feature
            return

        if kind == "PartCut":
            boxes = [doc.addObject("Part::Box", "Box") for _ in range(24)]
            tool = doc.addObject("Part::Box", "Tool")
            tool.Placement.Base = App.Vector(5, 5, 5)
            doc.recompute()
            for base in boxes:
                feature = doc.addObject("Part::Cut", "Result")
                feature.Base, feature.Tool = base, tool
                feature.Visibility = False
                yield feature
            return

        if kind.startswith("Part"):
            boxes = [doc.addObject("Part::Box", "Box") for _ in range(24)]
            doc.recompute()
            for base in boxes:
                feature = doc.addObject("Part::" + kind.removeprefix("Part"), "Result")
                feature.Base = base
                feature.Edges = [(1, 1, 2)]
                feature.Visibility = False
                yield feature
            return

        bases = [box(0) for _ in range(24)]
        tools = [box(5)[0] for _ in bases] if kind == "Boolean" else []
        doc.recompute()
        for i, (body, base) in enumerate(bases):
            feature = body.newObject("PartDesign::" + kind, "Result")
            if kind == "Boolean":
                feature.setObjects([tools[i]])
                feature.Type = 0
            else:
                feature.Base = (base, ["Edge1"])
                if kind == "Chamfer":
                    feature.Size = 1
                else:
                    feature.Radius = 1
            body.Visibility = False
            yield feature

    def press_escape(self, confirm, call):
        """Send Escape from the first progress update in the call and answer the question."""
        import FreeCADGui as Gui
        from PySide import QtCore, QtGui

        app = QtGui.QApplication.instance()
        prompts = []
        unexpected = []
        box = QtGui.QMessageBox
        translate = QtCore.QCoreApplication.translate
        # QMessageBox may have an empty window title on macOS.
        expected = translate("Gui::ProgressBar", "Abort the operation?")

        def escape():
            event = QtGui.QKeyEvent(QtCore.QEvent.KeyPress, QtCore.Qt.Key_Escape,
                                    QtCore.Qt.NoModifier)
            app.sendEvent(Gui.getMainWindow(), event)

        def answer():
            dialog = app.activeModalWidget()
            if isinstance(dialog, QtGui.QMessageBox):
                identity = (dialog.windowTitle(), dialog.text())
                if (dialog.text() != expected or dialog.icon() != box.Question
                        or dialog.standardButtons() != (box.Yes | box.No)):
                    unexpected.append(identity)
                    dialog.reject()
                    return
                prompts.append(dialog.text())
                choice = QtGui.QMessageBox.Yes if confirm else QtGui.QMessageBox.No
                button = dialog.button(choice)
                if button:
                    button.click()
                else:
                    dialog.reject()

        # Dispatch the key from the first progress update that pumps Qt events.
        key = QtCore.QTimer()
        key.setSingleShot(True)
        key.timeout.connect(escape)
        responder = QtCore.QTimer()
        responder.timeout.connect(answer)
        responder.start(20)
        key.start(0)
        try:
            call()
        finally:
            key.stop()
            responder.stop()

        self.assertFalse(unexpected, unexpected)
        self.assertEqual(len(prompts), 1, prompts)

    def exercise(self, kind, confirm):
        import FreeCAD as App

        doc = App.newDocument("WorkerEscape")
        self.addCleanup(App.closeDocument, doc.Name)
        features = list(self.make_batch(doc, kind))

        # Warm workers can finish a whole batch before the first 100 ms
        # progress update. Make one feature span that interval in this test.
        class SlowFirstFeature:
            delayed = False

            def slotRecomputedObject(self, obj):
                if not self.delayed and obj == features[0]:
                    self.delayed = True
                    time.sleep(0.15)

        observer = SlowFirstFeature()
        App.addDocumentObserver(observer)
        self.addCleanup(App.removeDocumentObserver, observer)
        self.press_escape(confirm, doc.recompute)
        for obj in features:
            self.assertTrue(obj.isValid(), obj.getStatusString())
        completed = [obj for obj in features if not obj.Shape.isNull()]
        if confirm:
            self.assertGreater(len(completed), 0)
            self.assertLess(len(completed), len(features))
            # Pending objects must recover without manually touching them.
            doc.recompute()
        else:
            self.assertEqual(len(completed), len(features))
        for obj in features:
            self.assertTrue(obj.isValid(), obj.getStatusString())
            self.assertNotIn("Touched", obj.State)
            self.assertFalse(obj.Shape.isNull())
            self.assertTrue(obj.Shape.isValid())

    def exercise_script(self, confirm):
        """One call of a Python algorithm class that takes some seconds."""
        import FreeCAD as App
        import Part

        ring = Part.makeTorus(5, 2)  # One request, because the copies only move it.
        rings = [ring.translated(App.Vector(7 * i, 7 * j, i + j)) for i in range(24) for j in range(24)]
        algo = Part.HLRBRep.Algo()
        algo.add(Part.Compound(rings))
        algo.setProjector(App.Vector(0, 0, 0), App.Vector(1, 2, 3))
        algo.update()
        algo.hide()
        lines = Part.HLRBRep.HLRToShape(algo)

        def compute():
            if confirm:
                with self.assertRaises(App.Base.FreeCADAbort):
                    lines.outLineVCompound()
            else:
                self.assertTrue(lines.outLineVCompound().Edges)

        self.press_escape(confirm, compute)

    def test_confirm_script(self):
        self.exercise_script(True)

    def test_decline_script(self):
        self.exercise_script(False)

    def test_confirm_offset(self):
        self.exercise("Offset", True)

    def test_decline_offset(self):
        self.exercise("Offset", False)

    def test_confirm_fillet(self):
        self.exercise("Fillet", True)

    def test_confirm_chamfer(self):
        self.exercise("Chamfer", True)

    def test_decline_fillet(self):
        self.exercise("Fillet", False)

    def test_decline_chamfer(self):
        self.exercise("Chamfer", False)

    def test_decline_boolean(self):
        self.exercise("Boolean", False)

    def test_confirm_boolean(self):
        self.exercise("Boolean", True)

    def test_confirm_part_fillet(self):
        self.exercise("PartFillet", True)

    def test_decline_part_fillet(self):
        self.exercise("PartFillet", False)

    def test_confirm_part_chamfer(self):
        self.exercise("PartChamfer", True)

    def test_decline_part_chamfer(self):
        self.exercise("PartChamfer", False)

    def test_confirm_part_cut(self):
        self.exercise("PartCut", True)

    def test_decline_part_cut(self):
        self.exercise("PartCut", False)


def run(exe):
    with tempfile.TemporaryDirectory() as tmp:
        log = Path(tmp) / "escape.log"
        module = Path(__file__).resolve()
        env = dict(os.environ, HOME=tmp, FREECAD_USER_HOME=tmp, XDG_CONFIG_HOME=tmp,
                   QT_QPA_PLATFORM="offscreen", FREECAD_OCCT_WORKER="all",
                   PYTHONDONTWRITEBYTECODE="1")
        proc = subprocess.run([exe, "-P", module.parent, "--log-file", log, "-t", module.stem],
                              cwd=tmp, env=env, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=150)
        if proc.returncode or "OK" not in proc.stdout.splitlines() or "Ran 16 tests" not in proc.stdout:
            raise RuntimeError(proc.stdout[-3500:])
        text = log.read_text(errors="replace")
        # No work lost or duplicated across the interrupted and resumed passes.
        for name, expected in (("offset", 64), ("fillet", 48), ("chamfer", 48), ("boolean", 48),
                               ("Part fillet", 48), ("Part chamfer", 48), ("Part boolean", 48)):
            actual = text.count(f"OCCT worker: {name} completed")
            if actual != expected:
                raise RuntimeError(f"{name} completed {actual} times, expected {expected}")
        if "OCCT computation cancelled" in text:
            raise RuntimeError("Cancellation reported as a modelling error")


if __name__ == "__main__":
    run(Path(sys.argv[1]).absolute())
