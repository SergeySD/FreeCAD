# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 FreeCAD contributors
# SPDX-FileNotice: Part of the FreeCAD project.

"""GUI regression tests for MDI view type IDs.

To run tests:
    FreeCAD -t TestMDIView.TestMDIView
"""

import unittest

import FreeCAD
import FreeCADGui
from pivy import coin  # noqa: F401  (getSoRenderManager needs the loaded module)
from PySide6 import QtCore, QtWidgets


class PythonView:
    def __init__(self):
        self._widget = QtWidgets.QWidget()

    def widget(self):
        return self._widget


class TestMDIView(unittest.TestCase):
    def setUp(self):
        self.doc = FreeCAD.newDocument("TestMDIView")
        FreeCADGui.ActiveDocument = FreeCADGui.getDocument(self.doc.Name)

    def tearDown(self):
        FreeCAD.closeDocument(self.doc.Name)

    def test_3d_view_type_id(self):
        view = FreeCADGui.ActiveDocument.ActiveView

        self.assertEqual(view.getTypeId(), "Gui::View3DInventor")

    def test_camera_commands_accept_view_without_camera(self):
        view = FreeCADGui.ActiveDocument.ActiveView
        view.getViewer().getSoRenderManager().setCamera(None)

        for name in ("Std_OrthographicCamera", "Std_PerspectiveCamera"):
            with self.subTest(command=name):
                self.assertTrue(FreeCADGui.Command.get(name).isActive())

    def test_python_view_type_id(self):
        main_window = FreeCADGui.getMainWindow()
        python_view = PythonView()
        view = main_window.addWindow(python_view)
        subwindow = python_view.widget().parentWidget().parentWidget()

        try:
            self.assertEqual(view.getTypeId(), "Gui::MDIViewPyWrap")
        finally:
            main_window.removeWindow(view)
            QtCore.QCoreApplication.sendPostedEvents(subwindow, QtCore.QEvent.Type.DeferredDelete)

    def test_point_on_viewport_does_not_wrap_for_far_points(self):
        view = FreeCADGui.ActiveDocument.ActiveView
        view.setCameraOrientation((0, 0, 0, 1))

        x_values = [view.getPointOnViewport(10.0**i, 0, 0)[0] for i in range(10)]

        self.assertEqual(x_values, sorted(x_values))
