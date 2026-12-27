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

FAILED_SAVE_SCRIPT = """
import os
import FreeCAD
import FreeCADGui
from PySide6 import QtCore, QtTest, QtWidgets

folder = os.environ["QUIT_TEST_DIR"]
action = os.environ["QUIT_TEST_ACTION"]
one_window = os.environ["QUIT_TEST_CLOSE"] == "window"
Box = QtWidgets.QMessageBox
Qt = QtCore.Qt
answered = []
failed = os.path.join(folder, "B")
moved = os.path.join(folder, "moved")

def log(text):
    with open(os.path.join(folder, "log.txt"), "a") as file:
        file.write(text + "\\n")

def answer():
    dialog = QtWidgets.QApplication.activeModalWidget()
    if not isinstance(dialog, Box):
        return
    if dialog.button(Box.Save):
        dialog.button(Box.Save).click()
    elif dialog.button(Box.Discard):
        # Escape closes the dialog after a delay, and a second press starts the delay again.
        if answered:
            return
        answered.append(action)
        log("save failed")
        if action in ("Return", "Escape"):
            QtTest.QTest.keyClick(dialog, getattr(Qt, "Key_" + action))
        else:
            dialog.button(getattr(Box, action)).click()
    else:
        dialog.buttons()[0].click()

def close():
    for name in ("B",) if one_window else ("A", "B"):
        os.mkdir(os.path.join(folder, name))
        doc = FreeCAD.newDocument(name)
        doc.saveAs(os.path.join(folder, name, name + ".FCStd"))
        doc.addObject("App::FeaturePython", "AddedAfterSave")
        FreeCADGui.getDocument(name).Modified = True
    # A file in place of the folder makes each save of B fail.
    os.rename(failed, moved)
    open(failed, "w").close()
    if one_window:
        FreeCADGui.runCommand("Std_CloseActiveWindow")
    else:
        FreeCADGui.getMainWindow().close()
    # The document goes away shortly after its last window.
    QtCore.QTimer.singleShot(500, check)

def check():
    is_open = "B" in FreeCAD.listDocuments()
    log("open: %s" % (is_open and FreeCADGui.getDocument("B").Modified))
    os.remove(failed)
    os.rename(moved, failed)
    FreeCADGui.getMainWindow().close()

timer = QtCore.QTimer()
timer.timeout.connect(answer)
timer.start(100)
QtCore.QTimer.singleShot(1000, close)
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

    def run_freecad(self, *args, **env):
        return subprocess.run(
            [
                QtCore.QCoreApplication.applicationFilePath(),
                "--user-cfg",
                os.path.join(self.dir, "user.cfg"),
                "--system-cfg",
                os.path.join(self.dir, "system.cfg"),
                *args,
            ],
            env={**os.environ, "QUIT_TEST_DIR": self.dir, **env},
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

    def check_failed_save(self, close, action):
        """Save fails for B, then action answers the question. Return the log and what B contains."""
        with tempfile.TemporaryDirectory() as self.dir:
            script = self.write("failed_save.py", FAILED_SAVE_SCRIPT)
            env = {"QUIT_TEST_CLOSE": close, "QUIT_TEST_ACTION": action}
            self.assertEqual(self.run_freecad(script, **env), 0)
            with open(os.path.join(self.dir, "log.txt"), encoding="utf-8") as file:
                log = file.read().splitlines()
            saved = {}
            for path in ("A/A.FCStd", "B/B.FCStd", "moved/B.FCStd"):
                path = os.path.join(self.dir, path)
                if os.path.exists(path):
                    with zipfile.ZipFile(path) as archive:
                        saved[os.path.basename(path)[0]] = b"AddedAfterSave" in archive.read(
                            "Document.xml"
                        )
            return log, saved

    def test_failed_save_keeps_documents_open(self):
        for close, saved in (("quit", {"A": True, "B": True}), ("window", {"B": True})):
            for action in ("Return", "Escape", "Cancel"):
                with self.subTest(close=close, action=action):
                    self.assertEqual(
                        self.check_failed_save(close, action),
                        (["save failed", "open: True"], saved),
                    )

    def test_failed_save_can_be_discarded(self):
        log, saved = self.check_failed_save("quit", "Discard")
        self.assertEqual(log[0], "save failed")
        self.assertEqual(saved, {"A": True, "B": False})
        log, saved = self.check_failed_save("window", "Discard")
        self.assertEqual((log, saved), (["save failed", "open: False"], {"B": False}))

    def test_gui_test_run_does_not_ask_to_save(self):
        self.write("LeftoverDocument.py", LEFTOVER_TEST)
        self.assertEqual(self.run_freecad("-P", self.dir, "-t", "LeftoverDocument"), 0)
