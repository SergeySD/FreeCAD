import contextlib
import importlib.machinery
import importlib.util
import io
import os
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
_loader = importlib.machinery.SourceFileLoader("fc_crash", str(HERE / "fc-crash"))
_spec = importlib.util.spec_from_loader("fc_crash", _loader)
assert _spec is not None
fc_crash = importlib.util.module_from_spec(_spec)
_loader.exec_module(fc_crash)

SAMPLE = (HERE / "fixtures" / "FreeCAD-sample.ips").read_text()


def summary(text):
    return fc_crash.summarize("FreeCAD-x.ips", text, "abc123", ["patch/a", "patch/b"], ["last line"])


class SummaryTest(unittest.TestCase):
    def test_valid_report(self):
        s = summary(SAMPLE)
        self.assertIn("EXC_BAD_ACCESS SIGSEGV", s)
        self.assertIn("Assembly::AssemblyLink::onChanged(App::Property const*)  AssemblyLink.cpp:248", s)
        self.assertIn("libFreeCADApp.dylib  App::Document::undo(int)  Document.cpp:201", s)
        self.assertIn("abc123", s)
        self.assertIn("- patch/b", s)
        self.assertIn("last line", s)
        self.assertEqual(len(fc_crash.crashed_frames(fc_crash.parse_ips(SAMPLE)[1])), 25)

    def test_malformed_report(self):
        s = summary('{"app_name":"FreeCAD"}\n{not json')
        self.assertIn("not valid JSON", s)
        self.assertIn('{"app_name":"FreeCAD"}', s)

    def test_missing_frames(self):
        s = summary('{}\n{"exception":{"type":"EXC_CRASH","signal":"SIGABRT"},"threads":[{}]}')
        self.assertIn("EXC_CRASH SIGABRT", s)
        self.assertIn("No frames in the report.", s)

    def test_missing_report(self):
        self.assertIn("crash report is missing", summary(None))


def fake_cmd(code):
    """A command that prints a line, then runs `code` (Python)."""
    return [sys.executable, "-I", "-c", "import os, shutil, signal, sys; print('fake freecad', flush=True); " + code]


SEGV = "os.kill(os.getpid(), signal.SIGSEGV)"


class FlowTest(unittest.TestCase):
    """The I/O matrix rows, with the module paths moved to a temp dir."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.reports = root / "reports"
        self.crashes = root / "crashes"
        self.fcrash = root / "fcrash"
        self.tmpdir = root / "tmp"
        for d in (self.reports, self.fcrash / "archive", self.tmpdir):
            d.mkdir(parents=True)
        for name, value in {"MINE": root, "CRASHES": self.crashes, "COLLECTED": self.crashes / ".collected",
                            "REPORTS": self.reports, "FCRASH": self.fcrash, "IPS_WAIT_S": 1}.items():
            patcher = mock.patch.object(fc_crash, name, value)
            patcher.start()
            self.addCleanup(patcher.stop)
        patcher = mock.patch.object(tempfile, "tempdir", str(self.tmpdir))
        patcher.start()
        self.addCleanup(patcher.stop)

    def run_cmd(self, func, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = func(*args)
        return code, out.getvalue()

    def folders(self):
        return sorted(p for p in self.crashes.glob("2*")) if self.crashes.exists() else []

    def run_crash(self, answer):
        ips = self.reports / "FreeCAD-2026-12-25-002929.ips"
        (self.fcrash / "archive" / "crash-1-58039.fcrash").write_bytes(b"raw")
        # Same pid from an older session (pid reuse): must not be copied
        old = self.fcrash / "archive" / "crash-0-58039.fcrash"
        old.write_bytes(b"old")
        os.utime(old, (time.time() - 3600,) * 2)
        cmd = fake_cmd(f"shutil.copy({str(HERE / 'fixtures' / 'FreeCAD-sample.ips')!r}, {str(ips)!r}); {SEGV}")
        with mock.patch.object(fc_crash, "FREECAD_CMD", cmd), \
                mock.patch("builtins.input", return_value=answer) as ask, \
                mock.patch.object(fc_crash, "fix", return_value=0) as fix:
            code, _ = self.run_cmd(fc_crash.cmd_run, None)
        return ips, code, ask, fix

    def test_crash_yes_starts_fix(self):
        _, code, _, fix = self.run_crash("y")
        self.assertEqual(code, 0)
        [folder] = self.folders()
        fix.assert_called_once_with(folder)

    def test_crash(self):
        ips, code, ask, fix = self.run_crash("n")
        self.assertNotEqual(code, 0)
        ask.assert_called_once()
        fix.assert_not_called()
        [folder] = self.folders()
        names = {p.name for p in folder.iterdir()}
        self.assertEqual(names, {"report.ips", "run.log", "summary.md", "crash-1-58039.fcrash"})
        summary = (folder / "summary.md").read_text()
        self.assertIn("AssemblyLink.cpp:248", summary)
        self.assertIn("fake freecad", summary)
        self.assertEqual((self.crashes / ".collected").read_text().split(), [ips.name])

    def test_clean_exit(self):
        with mock.patch.object(fc_crash, "FREECAD_CMD", fake_cmd("sys.exit(0)")):
            code, out = self.run_cmd(fc_crash.cmd_run, None)
        self.assertEqual(code, 0)
        self.assertIn("fake freecad", out)
        self.assertEqual(self.folders(), [])
        self.assertEqual(list(self.tmpdir.iterdir()), [])

    def test_no_ips(self):
        with mock.patch.object(fc_crash, "FREECAD_CMD", fake_cmd("sys.exit(139)")), \
                mock.patch("builtins.input") as ask:
            code, out = self.run_cmd(fc_crash.cmd_run, None)
        self.assertNotEqual(code, 0)
        self.assertIn("No new FreeCAD-*.ips", out)
        ask.assert_not_called()
        [folder] = self.folders()
        self.assertEqual({p.name for p in folder.iterdir()}, {"run.log", "summary.md"})
        self.assertIn("crash report is missing", (folder / "summary.md").read_text())

    def test_interrupt(self):
        class Interrupting(io.StringIO):
            def write(self, text):
                if "fake freecad" in text:
                    raise KeyboardInterrupt
                return super().write(text)

        out = Interrupting()
        with mock.patch.object(fc_crash, "FREECAD_CMD", fake_cmd("import time; time.sleep(30)")), \
                contextlib.redirect_stdout(out):
            code = fc_crash.cmd_run(None)
        self.assertEqual(code, 130)
        self.assertIn("Interrupted. Log:", out.getvalue())
        self.assertEqual(len(list(self.tmpdir.iterdir())), 1)
        self.assertEqual(self.folders(), [])

    def test_collect_later(self):
        sample = (HERE / "fixtures" / "FreeCAD-sample.ips").read_text()
        old, new = self.reports / "FreeCAD-old.ips", self.reports / "FreeCAD-new.ips"
        old.write_text(sample)
        new.write_text(sample)
        os.utime(old, (time.time() - 100,) * 2)
        (self.reports / "pixi-ignored.ips").write_text(sample)
        code, _ = self.run_cmd(fc_crash.cmd_collect, None)
        self.assertEqual(code, 0)
        self.assertEqual((self.crashes / ".collected").read_text().split(), [new.name])
        [folder] = self.folders()
        self.assertTrue((folder / "report.ips").is_file())
        self.assertNotIn("run.log", {p.name for p in folder.iterdir()})
        (self.crashes / ".collected").write_text(old.name + "\n" + new.name + "\n")
        code, out = self.run_cmd(fc_crash.cmd_collect, None)
        self.assertEqual(code, 1)
        self.assertIn("No new crash report", out)


class FixTest(unittest.TestCase):
    def test_not_a_crash_folder(self):
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stderr(io.StringIO()), \
                mock.patch.object(fc_crash.subprocess, "run") as run:
            self.assertEqual(fc_crash.fix(d), 2)
        run.assert_not_called()

    def test_starts_claude_in_mine(self):
        with tempfile.TemporaryDirectory() as d:
            folder = Path(d).resolve()
            (folder / "summary.md").write_text("x")
            with mock.patch.object(fc_crash.shutil, "which", return_value="/fake/claude"), \
                    mock.patch.object(fc_crash.subprocess, "run") as run:
                run.return_value.returncode = 0
                self.assertEqual(fc_crash.fix(str(folder)), 0)
        (cmd,), kwargs = run.call_args
        self.assertEqual(cmd[0], "/fake/claude")
        self.assertEqual(kwargs["cwd"], fc_crash.MINE)
        self.assertIn(f"The crash folder is {folder}", cmd[1])
        self.assertIn("refs/mine/base", cmd[1])
        self.assertIn(f"{fc_crash.TOOLS}/patches.txt", cmd[1])
        self.assertIn("Never push", cmd[1])


if __name__ == "__main__":
    unittest.main()
