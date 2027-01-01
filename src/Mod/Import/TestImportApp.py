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
import struct
import tempfile
import unittest
import FreeCAD as App
import Import
import Part


class StepExportColorTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.fileName = os.path.join(folder.name, "ImportStepExportColorTest.step")
        self.doc = App.newDocument()

    def tearDown(self):
        App.closeDocument(self.doc.Name)

    def testHeaderFields(self):
        group = App.ParamGet("User parameter:BaseApp/Preferences/Mod/Part/STEP")
        saved = {entry[1]: entry[2] for entry in group.GetContents() or ()}
        for key, value in (("Author", "Author123"), ("Company", "Company456")):
            if key in saved:
                self.addCleanup(group.SetString, key, saved[key])
            else:
                self.addCleanup(group.RemString, key)
            group.SetString(key, value)
        box = self.doc.addObject("Part::Box", "Box")
        self.doc.recompute()
        Import.export([box], self.fileName)
        with open(self.fileName, encoding="utf-8") as f:
            header = re.search(r"FILE_NAME\((.*?)\);", f.read(), re.S)
        self.assertIsNotNone(header)
        fields = re.findall(r"'([^']*)'", header.group(1))
        self.assertEqual(fields[2:4], ["Author123", "Company456"])
        self.assertEqual(fields[5], App.ConfigGet("ExeName"))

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
                self.assertEqual([item.ShapeType for item in shapes[0].childShapes()], ["Face"] * 6)
                self.assertAlmostEqual(shapes[0].Area, 22)
                self.assertLess((shapes[0].BoundBox.Center - App.Vector(5.5, 7, 8.5)).Length, 1e-3)

    def testIgesWireAndVertex(self):
        """A standalone wire stays connected and its children stay inside it."""
        face = Part.makePlane(2, 3, App.Vector(9, 0, 0))
        wire = Part.makePolygon(
            [App.Vector(20, 0, 0), App.Vector(21, 0, 0), App.Vector(21, 1, 0)]
        )
        vertex = Part.Vertex(30, 10, 5)
        for merge in (False, True):
            with self.subTest(merge=merge):
                shapes = self.load("igs", Part.Compound([face, wire, vertex]), merge)
                self.assertEqual(len(shapes), 1)
                children = shapes[0].childShapes()
                self.assertCountEqual([s.ShapeType for s in children], ["Face", "Wire", "Vertex"])
                by_type = {s.ShapeType: s for s in children}
                self.assertEqual(len(by_type["Wire"].Edges), 2)
                self.assertEqual(len(by_type["Wire"].Vertexes), 3)
                self.assertAlmostEqual(by_type["Wire"].Length, 2)
                self.assertLess((by_type["Vertex"].Point - vertex.Point).Length, 1e-6)

    def testStepSummaryUnicodePath(self):
        with tempfile.TemporaryDirectory() as folder:
            original = os.path.join(folder, "Box.step")
            path = os.path.join(folder, "модель 模型.step")
            Part.makeBox(1, 2, 3).exportStep(original)
            os.rename(original, path)
            self.assertIsInstance(Import.StepShape(path), Import.StepShape)

    def testStepEdges(self):
        edges = Part.Compound(Part.makeBox(1, 2, 3).Edges[:3])
        shapes = self.load("step", edges, False)
        self.assertEqual([len(shape.Edges) for shape in shapes], [3])

    def testMixedCompound(self):
        box = Part.makeBox(1, 2, 3)
        face = Part.makePlane(2, 3, App.Vector(9, 0, 0))
        edge = Part.makeLine((5, 0, 0), (6, 0, 0))
        for merge in (False, True):
            with self.subTest(merge=merge):
                shapes = self.load("step", Part.Compound([box, face, edge]), merge)
                self.assertEqual(sum(len(s.Solids) for s in shapes), 1)
                faces = [f for s in shapes for f in s.Faces]
                self.assertEqual(len(faces), 7)
                separate = [f for f in faces if f.BoundBox.XMin > 8]
                self.assertEqual(len(separate), 1)
                self.assertAlmostEqual(separate[0].Area, 6)
                edges = [e for s in shapes for e in s.Edges if 4 < e.CenterOfMass.x < 7]
                self.assertEqual(len(edges), 1)
                self.assertAlmostEqual(edges[0].Length, 1)
                if merge:
                    self.assertEqual(len(shapes[0].childShapes()), 3)


class GltfDocumentTest(unittest.TestCase):
    def testRoundTrip(self):
        source = App.newDocument()
        self.addCleanup(App.closeDocument, source.Name)
        obj = source.addObject("Part::Feature", "Asymmetric")
        shape = Part.makeBox(7, 12, 16)
        shape.tessellate(0.05)
        obj.Shape = shape
        source.recompute()
        for ext in ("gltf", "glb"):
            with self.subTest(ext=ext), tempfile.TemporaryDirectory() as folder:
                path = os.path.join(folder, "Box." + ext)
                Import.export([obj], path)
                if ext == "glb":
                    with open(path, "rb") as f:
                        data = f.read()
                    self.assertEqual(struct.unpack_from("<4sII", data), (b"glTF", 2, len(data)))
                    size, kind = struct.unpack_from("<I4s", data, 12)
                    self.assertEqual(kind, b"JSON")
                    length, kind = struct.unpack_from("<I4s", data, 20 + size)
                    self.assertEqual(kind, b"BIN\x00")
                    self.assertGreater(length, 0)
                    self.assertEqual(28 + size + length, len(data))
                    self.assertEqual(os.listdir(folder), ["Box.glb"])
                target = App.newDocument()
                try:
                    Import.insert(name=path, docName=target.Name, useLinkGroup=True)
                    shapes = [item.Shape for item in target.Objects if item.isDerivedFrom("Part::Feature")]
                    self.assertEqual(len(shapes), 1)
                    self.assertEqual(len(shapes[0].Faces), 6)
                    self.assertTrue(shapes[0].tessellate(0.05)[1])
                    bounds = shapes[0].BoundBox
                    for actual, expected in zip((bounds.XLength, bounds.YLength, bounds.ZLength), (7, 12, 16)):
                        self.assertAlmostEqual(actual, expected, places=4)
                finally:
                    App.closeDocument(target.Name)
