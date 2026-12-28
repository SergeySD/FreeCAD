# SPDX-License-Identifier: LGPL-2.1-or-later
"""GUI failure tests run with a private executable and no persistent helper."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
import unittest


class WorkerGuiRecovery(unittest.TestCase):
    def test_missing_offset(self):
        from SketcherTests.TestOffsetGui import TestOffsetGui

        self.assertFalse(Path(os.environ["FCOW_TEST_BIN"], "FreeCADOcctWorker").exists())
        TestOffsetGui("test_failed_worker_leaves_sketch_unchanged").debug()

    def test_section_retry(self):
        import FreeCAD as App
        import FreeCADGui as Gui
        import TechDraw  # noqa: F401
        from PySide import QtCore

        def wait_for(predicate):
            deadline = time.monotonic() + 15
            while not predicate():
                self.assertLess(time.monotonic(), deadline, "Timed out waiting for TechDraw")
                Gui.updateGui()
                time.sleep(0.02)

        helper = Path(os.environ["FCOW_TEST_BIN"], "FreeCADOcctWorker")
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])
        self.addCleanup(helper.unlink, missing_ok=True)
        doc = App.newDocument("SectionRetry")
        self.addCleanup(App.closeDocument, doc.Name)
        page = doc.addObject("TechDraw::DrawPage", "Page")
        page.Template = doc.addObject("TechDraw::DrawSVGTemplate", "Template")
        box = doc.addObject("Part::Box", "Box")
        front = doc.addObject("TechDraw::DrawViewPart", "Front")
        page.addView(front)
        front.Source = [box]
        front.Direction = (0, 0, 1)
        doc.recompute()
        wait_for(lambda: len(front.getVisibleEdges()) == 4)

        section = doc.addObject("TechDraw::DrawViewSection", "Section")
        page.addView(section)
        section.Source = [box]
        section.BaseView = front
        section.Direction = section.SectionNormal = (0, 1, 0)
        section.SectionOrigin = (5, 5, 5)
        section.ScaleType = "Custom"
        section.Scale = 1
        doc.recompute()
        wait_for(lambda: len(section.getVisibleEdges()) == 4)
        length = sum(edge.Length for edge in section.getVisibleEdges())

        # Fail the next section cut. The finished signal must release the waiting
        # flag without starting another projection for this failed result.
        helper.unlink()
        log = Path(os.environ["FCOW_TEST_LOG"])
        section.SectionOrigin = (5, 4, 5)
        section.recompute()
        wait_for(lambda: "Section: Cannot start OCCT worker" in log.read_text(errors="replace"))
        loop = QtCore.QEventLoop()
        QtCore.QTimer.singleShot(100, loop.quit)
        loop.exec_()
        self.assertAlmostEqual(sum(e.Length for e in section.getVisibleEdges()), length)
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])
        section.SectionOrigin = (5, 3, 5)
        section.Scale = 2
        section.recompute()
        wait_for(lambda: abs(sum(e.Length for e in section.getVisibleEdges()) - 2 * length) < 1e-6)
        self.assertTrue(section.isValid())

    def test_display_failure(self):
        """Without a mesh the view is empty, and the next show draws the shape."""
        import FreeCAD as App
        import Part
        from pivy import coin

        def nodes(item):
            search = coin.SoSearchAction()
            search.setType(coin.SoCoordinate3.getClassTypeId())
            search.setInterest(coin.SoSearchAction.ALL)
            search.setSearchingAll(True)
            search.apply(item.ViewObject.RootNode)
            paths = search.getPaths()
            return max(paths[i].getTail().point.getNum() for i in range(paths.getLength()))

        helper = Path(os.environ["FCOW_TEST_BIN"], "FreeCADOcctWorker")
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])
        self.addCleanup(helper.unlink, missing_ok=True)
        log = Path(os.environ["FCOW_TEST_LOG"])
        doc = App.newDocument("Display")
        self.addCleanup(App.closeDocument, doc.Name)
        item = doc.addObject("Part::Feature", "Item")
        box, rod = Part.makeBox(1, 2, 3), Part.makeCylinder(1, 2)
        item.Shape = box
        count = nodes(item)
        self.assertGreater(count, 8)
        helper.unlink()
        item.Shape = rod
        self.assertLessEqual(nodes(item), 1)  # an unused node has one point
        self.assertIn("Cannot compute Inventor representation", log.read_text(errors="replace"))
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])
        item.ViewObject.hide()
        item.ViewObject.show()
        self.assertGreater(nodes(item), count)
        item.Shape = box
        self.assertEqual(nodes(item), count)

    def test_hatch_failure(self):
        """A failed hatch face must not stop the paint code of the view."""
        import FreeCAD as App
        import FreeCADGui as Gui
        import TechDraw  # noqa: F401

        log = Path(os.environ["FCOW_TEST_LOG"])

        def wait_for(text, count=1):
            deadline = time.monotonic() + 15
            while log.read_text(errors="replace").count(text) < count:
                self.assertLess(time.monotonic(), deadline, "Timed out waiting for " + text)
                Gui.updateGui()
                time.sleep(0.02)

        helper = Path(os.environ["FCOW_TEST_BIN"], "FreeCADOcctWorker")
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])
        self.addCleanup(helper.unlink, missing_ok=True)
        doc = App.newDocument("Hatch")
        self.addCleanup(App.closeDocument, doc.Name)
        page = doc.addObject("TechDraw::DrawPage", "Page")
        page.Template = doc.addObject("TechDraw::DrawSVGTemplate", "Template")
        box = doc.addObject("Part::Box", "Box")
        view = doc.addObject("TechDraw::DrawViewPart", "Top")
        page.addView(view)
        view.Source = [box]
        view.Direction = (0, 0, 1)
        doc.recompute()
        page.ViewObject.show()
        page.ViewObject.doubleClicked()
        hatch = doc.addObject("TechDraw::DrawGeomHatch", "Hatch")
        hatch.Source = (view, ["Face0"])
        doc.recompute()
        completed = "OCCT worker: planarFace completed"
        wait_for(completed)
        helper.unlink()
        hatch.ScalePattern = 2
        doc.recompute()
        wait_for("DGH::extractFace - Cannot start OCCT worker")
        self.assertEqual(len(view.getVisibleEdges()), 4)
        helper.symlink_to(os.environ["FCOW_REAL_HELPER"])
        count = log.read_text(errors="replace").count(completed)
        hatch.ScalePattern = 3
        doc.recompute()
        wait_for(completed, count + 1)
        self.assertTrue(hatch.isValid() and view.isValid())


def run(exe):
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        binary = root / "bin" / exe.name
        binary.parent.mkdir()
        shutil.copy2(exe, binary)
        for name in ("lib", "Mod", "Ext", "data", "share"):
            target = exe.parent.parent / name
            if target.exists():
                (root / name).symlink_to(target, target_is_directory=True)
        log = root / "gui.log"
        module = Path(__file__).resolve()
        env = dict(os.environ, HOME=tmp, FREECAD_USER_HOME=tmp, XDG_CONFIG_HOME=tmp,
                   FREECAD_OCCT_WORKER="all", FREECAD_OCCT_WORKER_PERSISTENT="0",
                   FCOW_TEST_BIN=str(binary.parent), FCOW_TEST_LOG=str(log),
                   FCOW_TEST_NO_HELPER="1", FCOW_REAL_HELPER=str(exe.with_name("FreeCADOcctWorker")),
                   PYTHONDONTWRITEBYTECODE="1")
        proc = subprocess.run([binary, "-P", module.parent, "--log-file", log, "-t", module.stem],
                              cwd=tmp, env=env, text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=100)
        if proc.returncode or "OK" not in proc.stdout.splitlines() or "Ran 4 tests" not in proc.stdout:
            raise RuntimeError(proc.stdout[-3000:] + log.read_text(errors="replace")[-1800:])


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve())
