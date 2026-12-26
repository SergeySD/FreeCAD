# SPDX-License-Identifier: LGPL-2.1-or-later

# ***************************************************************************
# *   Copyright (c) 2011 Juergen Riegel <FreeCAD@juergen-riegel.net>        *
# *                                                                         *
# *   This program is free software; you can redistribute it and/or modify  *
# *   it under the terms of the GNU Lesser General Public License (LGPL)    *
# *   as published by the Free Software Foundation; either version 2 of     *
# *   the License, or (at your option) any later version.                   *
# *   for detail see the LICENCE text file.                                 *
# *                                                                         *
# *   This program is distributed in the hope that it will be useful,       *
# *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
# *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
# *   GNU Library General Public License for more details.                  *
# *                                                                         *
# *   You should have received a copy of the GNU Library General Public     *
# *   License along with this program; if not, write to the Free Software   *
# *   Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  *
# *   USA                                                                   *
# *                                                                         *
# ***************************************************************************

from __future__ import division
from math import pi
import pathlib
import sys
import tempfile
import unittest

import FreeCAD
import Part
import TestSketcherApp

FIXTURE_PATH = pathlib.Path(__file__).parent / "Fixtures"


class TestFillet(unittest.TestCase):
    def setUp(self):
        self.Doc = FreeCAD.newDocument("PartDesignTestFillet")

    def _create_box_with_fillet(self):
        body = self.Doc.addObject("PartDesign::Body", "Body")
        box = self.Doc.addObject("PartDesign::AdditiveBox", "Box")
        box.Length = 10.00
        box.Width = 10.00
        box.Height = 10.00
        body.addObject(box)
        self.Doc.recompute()

        fillet = self.Doc.addObject("PartDesign::Fillet", "Fillet")
        fillet.Base = (box, ["Edge1"])
        fillet.Radius = 1.0
        body.addObject(fillet)
        self.Doc.recompute()
        self.assertTrue(fillet.isValid())
        return body, box, fillet

    def _find_edge_with_match_count(self, source_shape, target_shape, match_count):
        for index in range(1, source_shape.countElement("Edge") + 1):
            source_name = "Edge" + str(index)
            source_edge = source_shape.getElement(source_name, True)
            matches = target_shape.findSubShapesWithSharedVertex(
                source_edge,
                needName=True,
                checkGeometry=True,
            )
            if len(matches) == match_count:
                return source_name, matches[0][0] if matches else None
        self.skipTest("Test model did not contain a suitable edge")

    def testFilletCubeToSphere(self):
        self.Body = self.Doc.addObject("PartDesign::Body", "Body")
        self.Box = self.Doc.addObject("PartDesign::AdditiveBox", "Box")
        self.Body.addObject(self.Box)
        self.Box.Length = 10.00
        self.Box.Width = 10.00
        self.Box.Height = 10.00
        self.Doc.recompute()
        self.Fillet = self.Doc.addObject("PartDesign::Fillet", "Fillet")
        self.Fillet.Base = (self.Box, ["Face" + str(i + 1) for i in range(6)])
        self.Fillet.Radius = 4.999999
        self.Body.addObject(self.Fillet)
        self.Doc.recompute()
        self.assertAlmostEqual(self.Fillet.Shape.Volume, 4 / 3 * pi * 5**3, places=3)
        # test UseAllEdges property
        self.Fillet.UseAllEdges = True
        self.Fillet.Base = (self.Box, [""])  # no subobjects, should still work
        self.Doc.recompute()
        self.assertAlmostEqual(self.Fillet.Shape.Volume, 4 / 3 * pi * 5**3, places=3)
        self.Fillet.Base = (self.Box, ["Face50"])  # non-existent face, topo naming resilience
        self.Doc.recompute()
        self.assertAlmostEqual(self.Fillet.Shape.Volume, 4 / 3 * pi * 5**3, places=3)
        self.Fillet.UseAllEdges = False
        self.Fillet.Base = (self.Box, ["Face1"])
        self.Doc.recompute()
        self.assertNotAlmostEqual(self.Fillet.Shape.Volume, 4 / 3 * pi * 5**3, places=3)

    def testDeletingPreviousFeatureRelinksUniqueMatchingBaseEdge(self):
        body, box, fillet = self._create_box_with_fillet()
        old_edge, new_edge = self._find_edge_with_match_count(fillet.Shape, box.Shape, 1)

        followup = self.Doc.addObject("PartDesign::Fillet", "FollowupFillet")
        followup.Base = (fillet, [old_edge])
        followup.Radius = 0.25
        body.addObject(followup)
        self.Doc.recompute()
        self.assertTrue(followup.isValid())

        body.removeObject(fillet)

        self.assertEqual(followup.Base[0].Name, box.Name)
        self.assertEqual(list(followup.Base[1]), [new_edge])

    def testDeletingPreviousFeatureLeavesUnmatchedBaseEdgeUnresolved(self):
        body, box, fillet = self._create_box_with_fillet()
        old_edge, _new_edge = self._find_edge_with_match_count(fillet.Shape, box.Shape, 0)

        followup = self.Doc.addObject("PartDesign::Fillet", "FollowupFillet")
        followup.Base = (fillet, [old_edge])
        followup.Radius = 0.25
        body.addObject(followup)
        self.Doc.recompute()

        body.removeObject(fillet)

        self.assertEqual(followup.BaseFeature.Name, box.Name)
        self.assertEqual(followup.Base[0].Name, box.Name)
        self.assertEqual(len(followup.Base[1]), 1)
        self.assertTrue(all(ref.startswith("?") for ref in followup.Base[1]))
        self.Doc.recompute()
        self.assertFalse(followup.isValid())

    def testMovePadAfterFilletLeavesMissingEdgeWithoutDependencyCycle(self):
        body = self.Doc.addObject("PartDesign::Body", "Body")
        box = body.newObject("PartDesign::AdditiveBox", "Box")
        box.Length = 10
        box.Width = 10
        box.Height = 10
        self.Doc.recompute()

        top_face = max(
            range(1, len(box.Shape.Faces) + 1),
            key=lambda index: box.Shape.Faces[index - 1].CenterOfMass.z,
        )
        sketch = body.newObject("Sketcher::SketchObject", "Sketch")
        sketch.AttachmentSupport = (box, [f"Face{top_face}"])
        sketch.MapMode = "FlatFace"
        TestSketcherApp.CreateRectangleSketch(sketch, (2, 2), (2, 2))
        pad = body.newObject("PartDesign::Pad", "Pad")
        pad.Profile = sketch
        pad.Length = 4
        self.Doc.recompute()
        side_edge = next(
            index
            for index, edge in enumerate(pad.Shape.Edges, 1)
            if edge.BoundBox.ZMin >= 10 - 1e-7
            and edge.BoundBox.ZLength > 1
            and edge.BoundBox.XLength < 1e-7
            and edge.BoundBox.YLength < 1e-7
        )
        fillet = body.newObject("PartDesign::Fillet", "Fillet")
        fillet.Base = (pad, [f"Edge{side_edge}"])
        fillet.Radius = 0.25
        self.Doc.recompute()
        self.assertTrue(fillet.isValid())

        body.removeObject(pad)
        body.insertObject(pad, fillet, True)

        self.assertEqual(fillet.BaseFeature.Name, box.Name)
        self.assertEqual(fillet.Base[0].Name, box.Name)
        self.assertEqual(pad.BaseFeature.Name, fillet.Name)
        self.assertNotIn(pad, fillet.OutList)
        self.assertEqual(len(fillet.Base[1]), 1)
        self.assertTrue(all(ref.startswith("?") for ref in fillet.Base[1]))
        self.Doc.recompute(None, False, True)
        self.assertFalse(fillet.isValid())

    def testInsertPadBeforeFilletPreservesBaseThroughEditAndUndo(self):
        body, box, fillet = self._create_box_with_fillet()
        original_volume = fillet.Shape.Volume

        self.Doc.openTransaction("Insert pad before fillet")
        body.Tip = box
        sketch = body.newObject("Sketcher::SketchObject", "InsertedSketch")
        sketch.Placement.Base = FreeCAD.Vector(0, 0, 2)
        TestSketcherApp.CreateRectangleSketch(sketch, (10, 3), (2, 4))
        pad = body.newObject("PartDesign::Pad", "InsertedPad")
        pad.Profile = sketch
        pad.Length = 4

        self.assertTrue(pad.Shape.isNull())
        self.assertEqual(fillet.BaseFeature.Name, pad.Name)
        self.assertEqual(fillet.Base[0].Name, pad.Name)
        self.Doc.recompute()
        self.assertTrue(pad.isValid())
        self.assertTrue(fillet.isValid())

        fillet.Base = (fillet.Base[0], list(fillet.Base[1]))
        body.Tip = fillet
        self.Doc.recompute()
        self.assertEqual(fillet.BaseFeature.Name, pad.Name)
        self.assertTrue(fillet.isValid())
        self.assertAlmostEqual(body.Shape.BoundBox.XMax, 12)
        self.assertGreater(body.Shape.Volume, original_volume)
        self.Doc.commitTransaction()

        self.Doc.undo()
        self.Doc.recompute()
        self.assertEqual(fillet.BaseFeature.Name, box.Name)
        self.assertEqual(fillet.Base[0].Name, box.Name)
        self.assertAlmostEqual(body.Shape.Volume, original_volume)

        self.Doc.redo()
        self.Doc.recompute()
        restored_pad = self.Doc.getObject("InsertedPad")
        self.assertIsNotNone(restored_pad)
        self.assertEqual(fillet.BaseFeature.Name, restored_pad.Name)
        self.assertEqual(fillet.Base[0].Name, restored_pad.Name)
        self.assertTrue(fillet.isValid())
        self.assertAlmostEqual(body.Shape.BoundBox.XMax, 12)

    def _create_regression_fillet(self, radius):
        shape = Part.Shape()
        shape.read(str(FIXTURE_PATH / "oversized-fillet-25134.brep"))
        base = self.Doc.addObject("Part::Feature", "Base")
        base.Shape = shape
        body = self.Doc.addObject("PartDesign::Body", "Body")
        body.BaseFeature = base
        self.Doc.recompute()

        fillet = self.Doc.addObject("PartDesign::Fillet", "Fillet")
        fillet.Base = (body.Group[0], ["Edge4", "Edge7", "Edge21", "Edge10"])
        fillet.Radius = radius
        body.addObject(fillet)
        self.Doc.recompute()
        return fillet

    @unittest.skipUnless(
        sys.platform.startswith("linux") or sys.platform == "darwin",
        "Only Linux and macOS install the OCCT fault handler",
    )
    def testOversizedFilletFailsWithoutCrash(self):
        # OCCT#1822 segfaults in ChFi3d_FilBuilder::PerformTwoCorner for this input (FreeCAD#25134).
        # This cannot see whether the fault happened; OcctFaultHandler gtests inject one to prove it.
        fillet = self._create_regression_fillet(35.0)
        self.assertFalse(fillet.isValid())

        # A second fault checks that OCCT's handler chain survived the first one.
        fillet.touch()
        self.Doc.recompute()
        self.assertFalse(fillet.isValid())

        fillet.Radius = 1.0
        self.Doc.recompute()
        self.assertTrue(fillet.isValid())
        self.assertTrue(fillet.Shape.isValid())
        self.assertLess(fillet.Shape.Volume, self.Doc.Base.Shape.Volume)

    def testInvalidFilletPreservesLastValidShape(self):
        # On #25134 OCCT can finish successfully with a self-intersecting wire.
        fillet = self._create_regression_fillet(1.0)
        for refine in (False, True):
            with self.subTest(refine=refine):
                fillet.Radius = 1.0
                fillet.Refine = refine
                self.Doc.recompute()
                self.assertTrue(fillet.isValid(), fillet.getStatusString())
                initial = fillet.Shape
                self.assertTrue(initial.isValid())
                placement = fillet.Placement

                fillet.Radius = 34.0
                self.Doc.recompute()
                for toggle in (False, True):
                    if toggle:
                        fillet.Refine = not refine
                        self.Doc.recompute()
                    self.assertFalse(fillet.isValid())
                    self.assertTrue(fillet.Shape.isSame(initial))
                    self.assertTrue(fillet.Shape.isValid())
                    self.assertEqual(fillet.Placement, placement)

                fillet.Radius = 1.0
                self.Doc.recompute()
                self.assertTrue(fillet.isValid(), fillet.getStatusString())
                self.assertTrue(fillet.Shape.isValid())
                self.assertAlmostEqual(fillet.Shape.Volume, initial.Volume)

    @unittest.skipUnless(
        getattr(Part, "_occtWorkerFillet", False),
        "Requires the isolated fillet worker",
    )
    def testWorkerFailurePreservesDocumentsAndInvalidatesRefineCache(self):
        other = FreeCAD.newDocument("UnsavedFilletWork")
        self.addCleanup(FreeCAD.closeDocument, other.Name)
        marker = other.addObject("Part::Box", "UnsavedBox")
        marker.Length = 42
        FreeCAD.setActiveDocument(self.Doc.Name)
        self.Doc.UndoMode = 1
        fillet = self._create_regression_fillet(1.0)
        self.assertTrue(fillet.isValid())
        initial = fillet.Shape
        placement = fillet.Placement

        with tempfile.TemporaryDirectory() as folder:
            original = pathlib.Path(folder) / "original.FCStd"
            recovery = pathlib.Path(folder) / "recovery.FCStd"
            self.Doc.saveAs(str(original))
            saved = original.read_bytes()

            self.Doc.openTransaction("Oversized fillet")
            fillet.Radius = 35.0
            self.Doc.recompute()
            self.Doc.commitTransaction()
            self.assertFalse(fillet.isValid())
            self.assertRegex(fillet.getStatusString(), "OCCT worker exited|Fillet construction failed")
            self.assertTrue(fillet.Shape.isSame(initial))
            self.assertEqual(fillet.Placement, placement)
            self.assertEqual(marker.Length.Value, 42)
            self.assertFalse(other.FileName)

            failed = pathlib.Path(folder) / "failed.FCStd"
            self.Doc.saveCopy(str(failed))

            # Refine must not turn the last good cached shape into a success.
            fillet.Refine = not fillet.Refine
            self.Doc.recompute()
            self.assertFalse(fillet.isValid())
            self.assertTrue(fillet.Shape.isSame(initial))

            self.Doc.undo()
            self.Doc.recompute()
            self.assertTrue(fillet.isValid())
            self.assertAlmostEqual(fillet.Shape.Volume, initial.Volume)
            self.Doc.redo()
            self.Doc.recompute()
            self.assertFalse(fillet.isValid())

            # Reopen the failed state, not just a copy repaired in memory.
            self._reopen(failed)
            fillet = self.Doc.Fillet
            self.assertEqual(fillet.Radius.Value, 35)
            self.assertFalse(fillet.isValid())
            self.assertAlmostEqual(fillet.Shape.Volume, initial.Volume)
            self.assertEqual(fillet.Placement, placement)
            fillet.Refine = not fillet.Refine
            self.Doc.recompute()
            self.assertFalse(fillet.isValid())
            self.assertAlmostEqual(fillet.Shape.Volume, initial.Volume)

            fillet.Radius = 1.0
            self.Doc.recompute()
            self.assertTrue(fillet.isValid())
            self.assertTrue(fillet.Shape.isValid())
            self.Doc.saveAs(str(recovery))
            self.assertEqual(original.read_bytes(), saved)
            self.assertEqual(marker.Length.Value, 42)
            self._reopen(recovery)
            self.Doc.Fillet.touch()
            self.Doc.recompute()
            self.assertTrue(self.Doc.Fillet.isValid())
            self.assertAlmostEqual(self.Doc.Fillet.Shape.Volume, initial.Volume)

    def _reopen(self, path):
        FreeCAD.closeDocument(self.Doc.Name)
        self.Doc = None
        self.Doc = FreeCAD.openDocument(str(path))

    def testWorkerErrorDefersPlacementUntilSuccess(self):
        _, box, fillet = self._create_box_with_fillet()
        previous_shape = fillet.Shape
        previous_placement = fillet.Placement
        box.Placement = FreeCAD.Placement(FreeCAD.Vector(3, 4, 5), FreeCAD.Rotation())
        fillet.Radius = 100
        self.Doc.recompute()
        self.assertFalse(fillet.isValid())
        self.assertNotEqual(previous_placement, box.Placement)
        self.assertEqual(fillet.Placement, previous_placement)
        self.assertTrue(fillet.Shape.isSame(previous_shape))

        fillet.Radius = 1
        self.Doc.recompute()
        self.assertTrue(fillet.isValid())
        self.assertEqual(fillet.Placement, box.Placement)
        self.assertAlmostEqual(fillet.Shape.BoundBox.ZMin, 5, places=5)

    def testDependentFilletOnGeneratedEdgeSurvivesRecomputeAndReload(self):
        body, box, first = self._create_box_with_fillet()
        box.Placement = FreeCAD.Placement(
            FreeCAD.Vector(2, 5, 7), FreeCAD.Rotation(FreeCAD.Vector(0, 0, 1), 30)
        )
        self.Doc.recompute()
        # Select a circular edge created by the first fillet.
        edge = next(
            "Edge" + str(i)
            for i, item in enumerate(first.Shape.Edges, 1)
            if isinstance(item.Curve, Part.Circle)
        )
        second = body.newObject("PartDesign::Fillet", "Second")
        second.Base = (first, [edge])
        second.Radius = 0.25
        self.Doc.recompute()
        self.assertTrue(second.isValid())
        original_name = first.Shape.getElementMappedName(edge)
        original_volume = second.Shape.Volume
        self.assertTrue(original_name)

        # Track an unchanged side, a trimmed side and the new cylindrical face.
        refs = self.Doc.addObject("App::FeaturePython", "References")
        face_names = {}
        for prop, area in (("Unchanged", 100), ("Modified", 90), ("Generated", 5 * pi)):
            name = next(
                "Face" + str(i)
                for i, face in enumerate(first.Shape.Faces, 1)
                if abs(face.Area - area) < 1e-6
            )
            refs.addProperty("App::PropertyLinkSubGlobal", prop)
            setattr(refs, prop, (first, [name]))
            face_names[prop] = first.Shape.getElementMappedName(name)

        def check_references(radius):
            refs = self.Doc.References
            areas = {"Unchanged": 100, "Modified": 10 * (10 - radius), "Generated": 5 * pi * radius}
            for prop, mapped in face_names.items():
                target, names = getattr(refs, prop)
                self.assertEqual(target.Shape.getElementMappedName(names[0]), mapped)
                self.assertAlmostEqual(target.Shape.getElement(names[0]).Area, areas[prop])

        self.Doc.recompute()
        self.Doc.UndoMode = 1
        for radius, refine in ((1.5, False), (1.0, True)):
            self.Doc.openTransaction("Change fillet radius and refinement")
            first.Radius = radius
            first.Refine = refine
            self.Doc.recompute()
            self.Doc.commitTransaction()
            check_references(radius)
            self.assertTrue(second.isValid())
            self.assertEqual(second.Placement, box.Placement)
            target = second.Base[1][0]
            self.assertEqual(first.Shape.getElementMappedName(target), original_name)
            self.assertAlmostEqual(first.Shape.getElement(target).Curve.Radius, radius)
        self.assertAlmostEqual(second.Shape.Volume, original_volume)
        self.Doc.undo()
        self.Doc.recompute()
        check_references(1.5)
        self.Doc.redo()
        self.Doc.recompute()
        check_references(1.0)

        with tempfile.TemporaryDirectory() as folder:
            path = pathlib.Path(folder) / "chain.FCStd"
            self.Doc.saveAs(str(path))
            self._reopen(path)
            self.Doc.Fillet.touch()
            self.Doc.recompute()
            check_references(1.0)
            second = self.Doc.Second
            self.assertTrue(second.isValid())
            self.assertAlmostEqual(second.Shape.Volume, original_volume)
            first, edges = second.Base
            self.assertEqual(first.Shape.getElementMappedName(edges[0]), original_name)

    def tearDown(self):
        if self.Doc is not None:
            FreeCAD.closeDocument(self.Doc.Name)
