# SPDX-License-Identifier: LGPL-2.1-or-later

import os
import time

import FreeCAD
import Part
from PySide import QtCore
from SketcherTests.GuiTestCase import FreeCADGui, SketcherGuiTestCase


class TestOffsetGui(SketcherGuiTestCase):
    def setUp(self):
        super().setUp()
        FreeCADGui.activateWorkbench("SketcherWorkbench")
        self.doc = FreeCAD.newDocument("TestOffsetGui")
        self.sketch = self.doc.addObject("Sketcher::SketchObject", "Sketch")

    def add_lines(self, *points):
        corners = [FreeCAD.Vector(x, y, 0) for x, y in points]
        for start, end in zip(corners, corners[1:]):
            self.sketch.addGeometry(Part.LineSegment(start, end))
        self.doc.recompute()

    def offset(self):
        """Offset all edges with the mouse. Return the slowest preview in seconds."""
        FreeCADGui.getMainWindow().show()
        FreeCADGui.ActiveDocument.setEdit(self.sketch.Name)
        self.pump(200)
        view = FreeCADGui.ActiveDocument.ActiveView
        view.viewTop()
        view.fitAll()
        self.pump(200)
        FreeCADGui.Selection.clearSelection()
        for i in range(self.sketch.GeometryCount):
            FreeCADGui.Selection.addSelection(self.doc.Name, self.sketch.Name, f"Edge{i + 1}")
        FreeCADGui.runCommand("Sketcher_Offset")
        self.pump(200)

        viewport = view.graphicsView().viewport()
        slowest = 0.0
        for y in (-1.0, -1.5, -2.0):
            point = self.viewport_to_qpoint(
                view, viewport, view.getPointOnScreen(FreeCAD.Vector(5, y, 0))
            )
            self.assertTrue(viewport.rect().contains(point))
            start = time.perf_counter()
            self.send_mouse(
                viewport, QtCore.QEvent.MouseMove, point, QtCore.Qt.NoButton, QtCore.Qt.NoButton
            )
            slowest = max(slowest, time.perf_counter() - start)
            self.pump(50)
        self.click(viewport, point)
        self.pump(200)
        return slowest

    def test_offset_closed_outline(self):
        self.add_lines((0, 0), (10, 0), (10, 10), (0, 10), (0, 0))
        slowest = self.offset()
        FreeCAD.Console.PrintLog(f"Slowest offset preview: {slowest * 1000:.1f} ms\n")
        added = self.sketch.Geometry[4:]
        self.assertEqual(sum(isinstance(g, Part.LineSegment) for g in added), 4)
        self.assertEqual(sum(isinstance(g, Part.ArcOfCircle) for g in added), 4)
        radii = {round(g.Radius, 3) for g in added if isinstance(g, Part.ArcOfCircle)}
        self.assertEqual(len(radii), 1)
        # The lines must be as far from the square as the corner radius.
        lowest = min(g.StartPoint.y for g in added if isinstance(g, Part.LineSegment))
        self.assertAlmostEqual(-lowest, radii.pop(), places=3)

    def test_offset_single_line(self):
        self.add_lines((0, 0), (10, 0))
        self.offset()
        self.assertGreater(self.sketch.GeometryCount, 1)

    def test_failed_worker_leaves_sketch_unchanged(self):
        if not os.environ.get("FCOW_TEST_NO_HELPER"):
            self.skipTest("Needs a FreeCAD copy without the worker")
        self.add_lines((0, 0), (10, 0), (10, 10), (0, 10), (0, 0))
        undo = self.doc.UndoCount
        self.offset()
        self.assertEqual(self.sketch.GeometryCount, 4)
        self.assertEqual(self.doc.UndoCount, undo)
