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

import tempfile
import unittest
from pathlib import Path

import FreeCAD
import Part
import TestSketcherApp


class TestChamfer(unittest.TestCase):
    def setUp(self):
        self.Doc = FreeCAD.newDocument("PartDesignTestChamfer")

    def testChamferCubeToOctahedron(self):
        self.Body = self.Doc.addObject("PartDesign::Body", "Body")
        self.Box = self.Doc.addObject("PartDesign::AdditiveBox", "Box")
        self.Body.addObject(self.Box)
        self.Box.Length = 10.00
        self.Box.Width = 10.00
        self.Box.Height = 10.00
        self.Doc.recompute()
        self.Chamfer = self.Doc.addObject("PartDesign::Chamfer", "Chamfer")
        self.Chamfer.Base = (self.Box, ["Face" + str(i + 1) for i in range(6)])
        self.Chamfer.Size = 4.999999
        self.Body.addObject(self.Chamfer)
        self.Doc.recompute()
        self.MajorFaces = [face for face in self.Chamfer.Shape.Faces if face.Area > 1e-3]
        self.assertEqual(len(self.MajorFaces), 8)
        # test UseAllEdges property
        self.Chamfer.UseAllEdges = True
        self.Chamfer.Base = (self.Box, [""])  # no subobjects, should still work
        self.Doc.recompute()
        self.MajorFaces = [face for face in self.Chamfer.Shape.Faces if face.Area > 1e-3]
        self.assertEqual(len(self.MajorFaces), 8)
        self.Chamfer.Base = (self.Box, ["Face50"])  # non-existent face, test topo naming resilience
        self.Doc.recompute()
        self.MajorFaces = [face for face in self.Chamfer.Shape.Faces if face.Area > 1e-3]
        self.assertEqual(len(self.MajorFaces), 8)
        self.Chamfer.UseAllEdges = False
        self.Chamfer.Base = (self.Box, ["Face1"])
        self.Doc.recompute()
        self.MajorFaces = [face for face in self.Chamfer.Shape.Faces if face.Area > 1e-3]
        self.assertEqual(len(self.MajorFaces), 9)

    def testInsertPadBeforeChamferPreservesBaseThroughEdit(self):
        body = self.Doc.addObject("PartDesign::Body", "Body")
        box = body.newObject("PartDesign::AdditiveBox", "Box")
        box.Length = 10
        box.Width = 10
        box.Height = 10
        self.Doc.recompute()
        chamfer = body.newObject("PartDesign::Chamfer", "Chamfer")
        chamfer.Base = (box, ["Edge1"])
        chamfer.Size = 1
        self.Doc.recompute()
        self.assertTrue(chamfer.isValid())
        original_volume = chamfer.Shape.Volume

        body.Tip = box
        sketch = body.newObject("Sketcher::SketchObject", "InsertedSketch")
        sketch.Placement.Base = FreeCAD.Vector(0, 0, 2)
        TestSketcherApp.CreateRectangleSketch(sketch, (10, 3), (2, 4))
        pad = body.newObject("PartDesign::Pad", "InsertedPad")
        pad.Profile = sketch
        pad.Length = 4

        self.assertTrue(pad.Shape.isNull())
        self.assertEqual(chamfer.BaseFeature.Name, pad.Name)
        self.assertEqual(chamfer.Base[0].Name, pad.Name)
        self.Doc.recompute()
        self.assertTrue(pad.isValid())
        self.assertTrue(chamfer.isValid())

        chamfer.Base = (chamfer.Base[0], list(chamfer.Base[1]))
        body.Tip = chamfer
        self.Doc.recompute()
        self.assertEqual(chamfer.BaseFeature.Name, pad.Name)
        self.assertTrue(chamfer.isValid())
        self.assertAlmostEqual(body.Shape.BoundBox.XMax, 12)
        self.assertGreater(body.Shape.Volume, original_volume)

    def testChamferDirectionsAndRecovery(self):
        body = self.Doc.addObject("PartDesign::Body", "Body")
        box = body.newObject("PartDesign::AdditiveBox", "Box")
        box.Length, box.Width, box.Height = 10, 15, 20
        box.Placement = FreeCAD.Placement(
            FreeCAD.Vector(1, 2, 3), FreeCAD.Rotation(FreeCAD.Vector(0, 0, 1), 30)
        )
        self.Doc.recompute()
        chamfer = body.newObject("PartDesign::Chamfer", "Chamfer")
        chamfer.Base = (box, ["Edge1"])
        chamfer.Size = 1
        chamfer.Size2 = 2
        chamfer.Angle = 30
        # For the two asymmetric cases volume alone cannot detect a flipped face.
        for mode, volume, centers in (
            (0, 2990, (1.581659188, 1.581659188)),
            (1, 2980, (1.581264223, 1.584320208)),
            (2, 2994.226497308, (1.581245627, 1.580874542)),
        ):
            chamfer.ChamferType = mode
            for flip, expectedX in enumerate(centers):
                chamfer.FlipDirection = bool(flip)
                self.Doc.recompute()
                self.assertTrue(chamfer.isValid(), chamfer.getStatusString())
                self.assertAlmostEqual(chamfer.Shape.Volume, volume, places=5)
                self.assertAlmostEqual(chamfer.Shape.Solids[0].CenterOfMass.x, expectedX, places=6)

        names = chamfer.Shape.ElementMap
        protected = getattr(Part, "_occtWorkerChamfer", False)
        previous = chamfer.Shape
        placement = chamfer.Placement
        if protected:
            box.Placement = FreeCAD.Placement(FreeCAD.Vector(3, 4, 5), placement.Rotation)
        chamfer.Size = 100
        self.Doc.recompute()
        self.assertFalse(chamfer.isValid())
        if protected:
            self.assertNotEqual(box.Placement, placement)
            self.assertEqual(chamfer.Placement, placement)
            self.assertTrue(chamfer.Shape.isSame(previous))
            self.assertIn("Chamfer construction failed", chamfer.getStatusString())
            self.assertEqual(chamfer.Shape.ElementMap, names)
            chamfer.Refine = not chamfer.Refine
            self.Doc.recompute()
            self.assertFalse(chamfer.isValid())
            chamfer.Refine = not chamfer.Refine
        chamfer.Size = 1
        self.Doc.recompute()
        self.assertTrue(chamfer.isValid())
        if protected:
            self.assertEqual(chamfer.Placement, box.Placement)
        self.assertEqual(chamfer.Shape.ElementMap, names)

    def testUnknownChamferTypeAfterReopen(self):
        body = self.Doc.addObject("PartDesign::Body", "Body")
        box = body.newObject("PartDesign::AdditiveBox", "Box")
        box.Length = box.Width = box.Height = 10
        self.Doc.recompute()
        feature = body.newObject("PartDesign::Chamfer", "Chamfer")
        feature.Base = (box, ["Edge1"])
        feature.Size, feature.Size2 = 1, 2
        feature.ChamferType = 1
        self.Doc.recompute()
        self.assertTrue(feature.isValid())
        # A custom enumeration can arrive in an FCStd even though the task
        # panel offers only the three built-in options.
        feature.ChamferType = list(feature.getEnumerationsOfProperty("ChamferType")) + ["Other"]
        feature.ChamferType = 3
        feature.Size2 = 3
        with tempfile.TemporaryDirectory() as folder:
            path = str(Path(folder) / "custom.FCStd")
            self.Doc.saveAs(path)
            FreeCAD.closeDocument(self.Doc.Name)
            self.Doc = FreeCAD.openDocument(path)
            feature = self.Doc.Chamfer
            self.assertEqual(feature.ChamferType, "Other")
            previous = feature.Shape
            feature.touch()
            self.Doc.recompute()
            self.assertFalse(feature.isValid())
            self.assertIn("Unsupported chamfer type", feature.getStatusString())
            self.assertTrue(feature.Shape.isSame(previous))
            feature.ChamferType = 1
            self.Doc.recompute()
            self.assertTrue(feature.isValid())
            self.assertAlmostEqual(feature.Shape.Volume, 985)
            feature.ChamferType = 2
            feature.Angle = 45
            self.Doc.recompute()
            self.assertTrue(feature.isValid())
            self.assertAlmostEqual(feature.Shape.Volume, 995)

    def testUseAllEdgesReportsGeometryErrors(self):
        wire = Part.makeLine(FreeCAD.Vector(20, 0, 0), FreeCAD.Vector(30, 0, 0))
        pair = Part.makeCompound([Part.makeBox(10, 10, 10), wire])
        for shape, message in ((Part.makeSphere(10), "chamfer edge is degenerated"),
                               (pair, "chamfer edge has no adjacent face")):
            base = self.Doc.addObject("Part::Feature", "Base")
            base.Shape = shape
            body = self.Doc.addObject("PartDesign::Body", "Body")
            body.AllowCompound = True
            body.BaseFeature = base
            self.Doc.recompute()
            feature = body.newObject("PartDesign::Chamfer", "Chamfer")
            feature.Base = (body.Group[0], ["Edge1"])
            feature.UseAllEdges = True
            for flip in (False, True):
                feature.FlipDirection = flip
                self.Doc.recompute()
                self.assertFalse(feature.isValid())
                self.assertIn(message, feature.getStatusString())

    def tearDown(self):
        # closing doc
        FreeCAD.closeDocument(self.Doc.Name)
        # print ("omit closing document for debugging")
