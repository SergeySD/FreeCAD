# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 FreeCAD contributors
# SPDX-FileNotice: Part of the FreeCAD project.

"""GUI regression tests for the application shutdown.

To run tests:
    FreeCAD -t TestApplicationQuit
"""

import os
import subprocess
import tempfile
import unittest

from PySide6 import QtCore

QUIT_SCRIPT = """
import FreeCAD
from PySide6 import QtCore, QtWidgets

def quit():
    FreeCAD.ParamGet("User parameter:BaseApp/QuitTest").SetString("Late", "saved")
    QtWidgets.QApplication.quit()

QtCore.QTimer.singleShot(1000, quit)
"""


class TestApplicationQuit(unittest.TestCase):
    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.dir = temp_dir.name
        self.user_cfg = os.path.join(self.dir, "user.cfg")

    def run_freecad(self, *args):
        return subprocess.run(
            [
                QtCore.QCoreApplication.applicationFilePath(),
                "--user-cfg",
                self.user_cfg,
                "--system-cfg",
                os.path.join(self.dir, "system.cfg"),
                *args,
            ],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=60,
        ).returncode

    def test_quit_saves_user_parameters(self):
        script = os.path.join(self.dir, "quit_script.py")
        with open(script, "w", encoding="utf-8") as file:
            file.write(QUIT_SCRIPT)

        self.assertEqual(self.run_freecad(script), 0)
        with open(self.user_cfg, encoding="utf-8") as file:
            self.assertIn("QuitTest", file.read())

    def test_failed_gui_test_run_returns_error_code(self):
        self.assertEqual(self.run_freecad("-t", "NoSuchTestModule"), 1)
