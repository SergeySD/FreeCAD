# SPDX-License-Identifier: LGPL-2.1-or-later

# ***************************************************************************
# *   Copyright (c) 2013 Yorik van Havre <yorik@uncreated.net>              *
# *   Copyright (c) 2019 Eliud Cabrera Castillo <e.cabrera-castillo@tum.de> *
# *   Copyright (c) 2025 FreeCAD Project Association                        *
# *                                                                         *
# *   This file is part of the FreeCAD CAx development system.              *
# *                                                                         *
# *   This program is free software; you can redistribute it and/or modify  *
# *   it under the terms of the GNU Lesser General Public License (LGPL)    *
# *   as published by the Free Software Foundation; either version 2 of     *
# *   the License, or (at your option) any later version.                   *
# *   for detail see the LICENCE text file.                                 *
# *                                                                         *
# *   FreeCAD is distributed in the hope that it will be useful,            *
# *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
# *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
# *   GNU Library General Public License for more details.                  *
# *                                                                         *
# *   You should have received a copy of the GNU Library General Public     *
# *   License along with FreeCAD; if not, write to the Free Software        *
# *   Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  *
# *   USA                                                                   *
# *                                                                         *
# ***************************************************************************

"""Unit tests for the Draft Workbench, Coin (Pivy) tests."""

## @package test_pivy
# \ingroup drafttests
# \brief Unit tests for the Draft Workbench, Coin (Pivy) tests.

## \addtogroup drafttests
# @{

import FreeCADGui as Gui
from drafttests import auxiliary as aux
from drafttests import test_base
from draftutils.messages import _msg


class DraftPivy(test_base.DraftTestCaseDoc):
    """Test for the presence of Pivy and that it works with Coin3D."""

    def test_pivy_import(self):
        """Import Coin (Pivy)."""
        module = "pivy.coin"
        imported = aux.import_test(module)
        self.assertTrue(imported, "Problem importing '{}'".format(module))

    def test_pivy_draw(self):
        """Use Coin (pivy.coin) to draw a cube on the active view."""
        import pivy.coin as coin

        cube = coin.SoCube()
        _msg("  Draw cube")
        Gui.getDocument(self.doc).ActiveView.getSceneGraph().addChild(cube)
        _msg("  Adding cube to the active view scene")
        self.assertTrue(cube, "Pivy is not working properly.")

    def test_rectangle_tracker_has_only_its_own_points(self):
        """The initial points must not include memory past the given list."""
        from draftguitools import gui_trackers

        import WorkingPlane

        WorkingPlane.get_working_plane(update=False)
        tracker = gui_trackers.rectangleTracker()
        self.addCleanup(tracker.finalize)
        self.assertEqual(tracker.coords.point.getNum(), 5)

    def test_polygon_tracker_points_are_all_defined(self):
        """The points reserved for more sides must be zero, not random memory."""
        from draftguitools import gui_trackers

        tracker = gui_trackers.polygonTracker(sides=8)
        self.addCleanup(tracker.finalize)
        points = [p.getValue() for p in tracker.coords.point.getValues()]
        self.assertGreater(len(points), 8)
        self.assertEqual(set(points[4:]), {(0.0, 0.0, 0.0)})

    def test_polygon_tracker_reserves_closing_point_before_redraw(self):
        from draftguitools import gui_trackers

        tracker = gui_trackers.polygonTracker(sides=50)
        self.addCleanup(tracker.finalize)
        self.assertGreaterEqual(tracker.coords.point.getNum(), 51)
        for sides in (3, 49, 50, 99):
            with self.subTest(sides=sides):
                tracker.setNumVertices(sides)
                self.assertEqual(tracker.line.numVertices[0], sides + 1)
                self.assertGreaterEqual(tracker.coords.point.getNum(), sides + 1)
                self.assertEqual(tracker.coords.point[sides].getValue(), (0.0, 0.0, 0.0))


## @}
