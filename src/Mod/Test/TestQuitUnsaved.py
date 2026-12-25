# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 FreeCAD contributors
# SPDX-FileNotice: Part of the FreeCAD project.

"""GUI regression tests for an application quit with unsaved documents.

To run tests:
    FreeCAD -t TestQuitUnsaved
"""

import os
import subprocess
import tempfile
import unittest
import zipfile

from PySide6 import QtCore

QUIT_SCRIPT = """
import os
import FreeCAD
import FreeCADGui
from PySide6 import QtCore, QtWidgets

folder = os.environ["QUIT_TEST_DIR"]
Box = QtWidgets.QMessageBox
answers = [Box.Cancel, Box.Save]

def log(text):
    with open(os.path.join(folder, "log.txt"), "a") as file:
        file.write(text + "\\n")

def answer():
    dialog = QtWidgets.QApplication.activeModalWidget()
    if isinstance(dialog, Box) and answers:
        button = answers.pop(0)
        log(button.name)
        dialog.button(button).click()

def quit():
    doc = FreeCAD.newDocument("Unsaved")
    doc.saveAs(os.path.join(folder, "unsaved.FCStd"))
    doc.addObject("App::FeaturePython", "AddedAfterSave")
    FreeCADGui.getDocument(doc.Name).Modified = True
    QtCore.QTimer.singleShot(1500, quit_again)
    QtWidgets.QApplication.quit()

def quit_again():
    log("open: " + ",".join(FreeCAD.listDocuments()))
    QtWidgets.QApplication.quit()

timer = QtCore.QTimer()
timer.timeout.connect(answer)
timer.start(100)
QtCore.QTimer.singleShot(1000, quit)
"""

LEFTOVER_TEST = """
import unittest
import FreeCAD
import FreeCADGui

class Leftover(unittest.TestCase):
    def test_leave_modified_document(self):
        doc = FreeCAD.newDocument("Leftover")
        doc.addObject("App::FeaturePython", "A")
        FreeCADGui.getDocument(doc.Name).Modified = True
"""


class TestQuitUnsaved(unittest.TestCase):
    def setUp(self):
        temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(temp_dir.cleanup)
        self.dir = temp_dir.name

    def write(self, name, text):
        path = os.path.join(self.dir, name)
        with open(path, "w", encoding="utf-8") as file:
            file.write(text)
        return path

    def run_freecad(self, *args):
        return subprocess.run(
            [
                QtCore.QCoreApplication.applicationFilePath(),
                "--user-cfg",
                os.path.join(self.dir, "user.cfg"),
                "--system-cfg",
                os.path.join(self.dir, "system.cfg"),
                *args,
            ],
            env={**os.environ, "QUIT_TEST_DIR": self.dir},
            stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            timeout=60,
        ).returncode

    def test_quit_asks_to_save_and_can_be_cancelled(self):
        self.assertEqual(self.run_freecad(self.write("quit_script.py", QUIT_SCRIPT)), 0)
        log = os.path.join(self.dir, "log.txt")
        self.assertTrue(os.path.exists(log), "FreeCAD did not ask to save")
        with open(log, encoding="utf-8") as file:
            self.assertEqual(file.read().splitlines(), ["Cancel", "open: Unsaved", "Save"])
        with zipfile.ZipFile(os.path.join(self.dir, "unsaved.FCStd")) as archive:
            self.assertIn(b"AddedAfterSave", archive.read("Document.xml"))

    def test_gui_test_run_does_not_ask_to_save(self):
        self.write("LeftoverDocument.py", LEFTOVER_TEST)
        self.assertEqual(self.run_freecad("-P", self.dir, "-t", "LeftoverDocument"), 0)
