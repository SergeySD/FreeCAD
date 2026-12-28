# SPDX-License-Identifier: LGPL-2.1-or-later
"""Absolute results of the primitives, each with different arguments.

The primitives pass their arguments as one list of numbers. Two exchanged arguments would give the
same wrong result in each mode of the OCCT worker, so a comparison of the modes does not find them.
"""

import unittest

import FreeCAD as App
import Part

V = App.Vector
AT, ALONG = V(1, 2, 3), V(1, 0, 0)

SCRIPTS = {
    "box": lambda: Part.makeBox(2, 3, 5, AT, ALONG),
    "wedge": lambda: Part.makeWedge(1, 2, 3, 4, 5, 11, 13, 17, 10, 8, AT, ALONG),
    "cylinder": lambda: Part.makeCylinder(2, 5, AT, ALONG, 100),
    "cone": lambda: Part.makeCone(1, 3, 5, AT, ALONG, 100),
    "sphere": lambda: Part.makeSphere(3, AT, ALONG, -20, 50, 200),
    "torus": lambda: Part.makeTorus(10, 2, AT, ALONG, -30, 100, 200),
    "revolution": lambda: Part.makeRevolution(
        Part.LineSegment(V(2, 0, 0), V(4, 0, 3)), 0.5, 3, 120, AT, ALONG
    ),
    "helix": lambda: Part.makeHelix(2, 4.5, 3, 10),
    "helixLeft": lambda: Part.makeHelix(2, 4.5, 3, 10, True),
    "helixNew": lambda: Part.makeHelix(2, 4.5, 3, 10, False, True),
    "longHelix": lambda: Part.makeLongHelix(2, 6.5, 3, 10, True),
    "thread": lambda: Part.makeThread(2, 0.5, 7, 3),
    "tube": lambda: Part.makeTube(Part.makeLine(V(), V(0, 3, 4)), 2),
}

FEATURES = {
    "Box": {"Length": 2, "Width": 3, "Height": 5},
    "Cylinder": {"Radius": 2, "Height": 5, "Angle": 100, "FirstAngle": 10, "SecondAngle": 20},
    "Cone": {"Radius1": 1, "Radius2": 3, "Height": 5, "Angle": 100},
    "Sphere": {"Radius": 3, "Angle1": -20, "Angle2": 50, "Angle3": 200},
    "Ellipsoid": {
        "Radius1": 2,
        "Radius2": 4,
        "Radius3": 3,
        "Angle1": -20,
        "Angle2": 50,
        "Angle3": 200,
    },
    "Torus": {"Radius1": 10, "Radius2": 2, "Angle1": -30, "Angle2": 100, "Angle3": 200},
    "Prism": {
        "Polygon": 5,
        "Circumradius": 2,
        "Height": 7,
        "FirstAngle": 10,
        "SecondAngle": 20,
    },
    "Wedge": {
        "Xmin": 1,
        "Ymin": 2,
        "Zmin": 3,
        "Z2min": 4,
        "X2min": 5,
        "Xmax": 11,
        "Ymax": 13,
        "Zmax": 17,
        "Z2max": 10,
        "X2max": 8,
    },
    "Helix": {"Pitch": 2, "Height": 5, "Radius": 3, "Angle": 10},
    "Spiral": {"Growth": 2, "Rotations": 3, "Radius": 5, "SegmentLength": 1},
}

# From FreeCAD without the OCCT worker.
EXPECTED = {
    "box": (30.0, 62.0, 3.5, 0.5, 4.0),
    "wedge": (766.333333, 545.60902, 9.937799, -3.894737, 9.177034),
    "cylinder": (17.453292, 44.43461, 3.5, 1.103399, 3.752338),
    "cone": (18.907734, 47.524418, 4.269231, 0.96546, 3.868082),
    "sphere": (44.526604, 73.491262, 1.483404, 0.958914, 2.816428),
    "torus": (710.69273, 651.498318, 1.444836, -2.343754, 2.234079),
    "revolution": (18.848146, 41.990857, 2.737487, 1.455625, 2.700686),
    "helix": (48.146701, 3.0, 0.0, 0.0, 0.0, 3.781417, 4.431635),
    "helixLeft": (48.146701, 3.0, 0.0, 0.0, 0.0, -3.781417, 4.431635),
    "helixNew": (48.238118, 3.0, 0.0, 0.0, 0.0, 3.793471, 4.5),
    "longHelix": (
        73.263699,
        3.0,
        0.0,
        0.0,
        3.352654,
        0.0,
        2.0,
        3.705308,
        0.0,
        4.0,
        4.057962,
        0.0,
        6.0,
        0.0,
        -4.146125,
        6.5,
    ),
    "thread": (20.294704, 148.526008, 1.555304, -1.182424, 4.035368),
    "tube": (62.831853, 0.0, 1.5, 2.0),
    "Box": (30.0, 62.0, 1.0, 1.5, 2.5),
    "Cylinder": (17.453292, 46.387647, 1.193155, 1.806527, 2.5),
    "Cone": (18.907734, 47.524418, 0.868082, 1.03454, 3.269231),
    "Sphere": (44.526604, 73.491262, -0.183571, 1.041086, 0.483404),
    "Ellipsoid": (39.692018, 73.592288, -0.245345, 1.044154, 0.322505),
    "Torus": (172.222276, 332.668643, -1.0685, 6.059767, -0.591112),
    "Prism": (66.573956, 104.579279, 0.617144, 1.273896, 3.5),
    "Wedge": (766.333333, 545.60902, 6.177034, 5.894737, 8.937799),
    "Helix": (54.287476, 3.0, 0.0, 0.0, -3.881635, 0.0, 5.0),
    "Spiral": (150.92187, 5.0, 0.0, 0.0, 7.0, 0.0, 0.0, 9.0, 0.0, 0.0, 11.0, 0.0, 0.0),
}


def measure(shape):
    """Volume or length, area, center and the ends of a wire."""
    if shape.Solids:
        center = shape.Solids[0].CenterOfMass
        return (shape.Volume, shape.Area, *center)
    if shape.Faces:
        return (shape.Area, *shape.Faces[0].CenterOfMass)
    return (shape.Length, *(value for vertex in shape.Vertexes for value in vertex.Point))


class TestPrimitiveValues(unittest.TestCase):
    def check(self, name, shape):
        actual = measure(shape)
        self.assertEqual(len(actual), len(EXPECTED[name]))
        for value, expected in zip(actual, EXPECTED[name]):
            self.assertAlmostEqual(value, expected, 5)

    def testScripts(self):
        for name, call in SCRIPTS.items():
            with self.subTest(name):
                self.check(name, call())

    def testFeatures(self):
        doc = App.newDocument("PrimitiveValues")
        self.addCleanup(App.closeDocument, doc.Name)
        for name, properties in FEATURES.items():
            with self.subTest(name):
                feature = doc.addObject("Part::" + name, name)
                for key, value in properties.items():
                    setattr(feature, key, value)
                doc.recompute()
                self.assertTrue(feature.isValid(), feature.getStatusString())
                self.check(name, feature.Shape)
