# SPDX-License-Identifier: LGPL-2.1-or-later
# SPDX-FileCopyrightText: 2026 FreeCAD contributors
# SPDX-FileNotice: Part of the FreeCAD project.

"""GUI regression tests for the lock file of a starting instance.

To run tests:
    FreeCAD -t TestStartupLock
"""

import os
import subprocess
import sys
import tempfile
import time
import unittest

from PySide6 import QtCore

STARTED_SCRIPT = """
import os
import FreeCAD
from PySide6 import QtCore, QtWidgets

def report():
    cache = FreeCAD.ConfigGet("UserCachePath")
    locks = [name for name in os.listdir(cache) if name.endswith(".lock")]
    with open(os.path.join(os.environ["FREECAD_USER_HOME"], "started.txt"), "w") as file:
        file.write(str(len(locks)))
    QtWidgets.QApplication.quit()

QtCore.QTimer.singleShot(500, report)
"""


def scan_like_other_instance(folder, delete):
    """Lock the first new lock file, as DocumentRecoveryHandler does in another instance."""
    import fcntl

    end = time.monotonic() + 30
    while time.monotonic() < end:
        # The other instance locks its file immediately after it creates it, so be quick here
        for name in os.listdir(folder):
            if name[-5:] == ".lock":
                path = folder + "/" + name
                file = os.open(path, os.O_RDWR)
                try:
                    fcntl.lockf(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    if delete:
                        os.remove(path)
                    time.sleep(0.3)
                    return True
                except OSError:
                    return False
                finally:
                    os.close(file)
    return False


@unittest.skipIf(sys.platform == "win32", "The simulated scan needs fcntl")
class TestStartupLock(unittest.TestCase):
    def start_during_scan(self, delete):
        with tempfile.TemporaryDirectory() as home:
            cache = os.path.join(home, "temp")
            os.mkdir(cache)
            script = os.path.join(home, "started.py")
            with open(script, "w", encoding="utf-8") as file:
                file.write(STARTED_SCRIPT)

            process = subprocess.Popen(
                [QtCore.QCoreApplication.applicationFilePath(), script],
                env={**os.environ, "FREECAD_USER_HOME": home},
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            try:
                locked = scan_like_other_instance(cache, delete)
                process.wait(timeout=30)
            finally:
                process.kill()
                process.wait()

            started = os.path.join(home, "started.txt")
            if not os.path.exists(started):
                return locked, None
            with open(started, encoding="utf-8") as file:
                return locked, file.read()

    def check_start(self, delete):
        # The scan must win a short race, so give it more than one chance
        for _ in range(5):
            locked, own_locks = self.start_during_scan(delete)
            if locked:
                self.assertEqual(own_locks, "1")
                return
        self.skipTest("The simulated scan never locked the file first")

    def test_starts_while_other_instance_checks_lock_file(self):
        self.check_start(delete=False)

    def test_starts_when_other_instance_deletes_lock_file(self):
        self.check_start(delete=True)
