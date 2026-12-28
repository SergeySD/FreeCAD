# SPDX-License-Identifier: LGPL-2.1-or-later

# **************************************************************************
#                                                                         *
#   This file is part of FreeCAD.                                         *
#                                                                         *
#   FreeCAD is free software: you can redistribute it and/or modify it    *
#   under the terms of the GNU Lesser General Public License as           *
#   published by the Free Software Foundation, either version 2.1 of the  *
#   License, or (at your option) any later version.                       *
#                                                                         *
#   FreeCAD is distributed in the hope that it will be useful, but        *
#   WITHOUT ANY WARRANTY; without even the implied warranty of            *
#   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU      *
#   Lesser General Public License for more details.                       *
#                                                                         *
#   You should have received a copy of the GNU Lesser General Public      *
#   License along with FreeCAD. If not, see                               *
#   <https://www.gnu.org/licenses/>.                                      *
#                                                                         *
# **************************************************************************

import os
import re
import tempfile
import unittest
import FreeCAD as App
import Import
import Part


class StepExportColorTest(unittest.TestCase):
    def setUp(self):
        self.fileName = os.path.join(tempfile.gettempdir(), "ImportStepExportColorTest.step")
        self.doc = App.newDocument()

    def tearDown(self):
        App.closeDocument(self.doc.Name)
        if os.path.exists(self.fileName):
            os.remove(self.fileName)

    def testOutOfRangeAlphaIsClamped(self):
        """An out-of-range alpha must not reach OCCT unchecked (#33758)"""
        box = self.doc.addObject("Part::Box", "Box")
        self.doc.recompute()

        # Alpha of 1 - 60 (a transparency given in percent instead of 0..1)
        Import.export([(box, [(0.6, 0.62, 0.7, -59.0)] * 6)], self.fileName)

        with open(self.fileName, encoding="utf-8") as f:
            content = f.read()
        values = [float(v) for v in re.findall(r"SURFACE_STYLE_TRANSPARENT\(([^)]*)\)", content)]
        self.assertTrue(values)
        for value in values:
            self.assertGreaterEqual(value, 0.0)
            self.assertLessEqual(value, 1.0)


class LooseShapeImportTest(unittest.TestCase):
    def setUp(self):
        self.doc = App.newDocument()

    def tearDown(self):
        App.closeDocument(self.doc.Name)

    def load(self, extension, shape, merge):
        with tempfile.TemporaryDirectory() as folder:
            name = os.path.join(folder, "Loose." + extension)
            write = shape.exportIges if extension == "igs" else shape.exportStep
            write(name)
            Import.insert(name=name, docName=self.doc.Name, merge=merge, useLinkGroup=False)
        shapes = [obj.Shape for obj in self.doc.Objects if obj.isDerivedFrom("Part::Feature")]
        self.doc.clearDocument()
        return shapes

    def testIgesSolid(self):
        """IGES gives the faces of a solid without a shell"""
        place = App.Vector(5, 6, 7)
        for merge in (False, True):
            with self.subTest(merge=merge):
                shapes = self.load("igs", Part.makeBox(1, 2, 3, place), merge)
                self.assertEqual([len(shape.Faces) for shape in shapes], [6])
                self.assertAlmostEqual(shapes[0].Area, 22)
                self.assertLess((shapes[0].BoundBox.Center - App.Vector(5.5, 7, 8.5)).Length, 1e-3)

    def testStepEdges(self):
        edges = Part.Compound(Part.makeBox(1, 2, 3).Edges[:3])
        shapes = self.load("step", edges, False)
        self.assertEqual([len(shape.Edges) for shape in shapes], [3])
