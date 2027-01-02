# Personal FreeCAD patch stack

This file records why each patch exists and how it was made, so a patch can be
recreated by hand if a rebase becomes too hard. The patches are applied in the
order of `patches.txt` on top of `origin/releases/FreeCAD-26-3`. Patches 18 and 22 depend on patch 3, patches 19 and 20 depend on patch 18, and
patch 21 depends on patch 20, and patch 23 depends on patch 21. Patch 25 depends on patch 23,
patch 26 on patch 25, patch 27 on `patch/dressup-outside-body`, and patch 28 on patch 23. Patch 33 depends on
the full stack before it (`stack` in `patch_parent`). The rebuild script snapshots the parent revisions
before rebasing and replays only each branch's own commits.

Status: patches 1-5, 7-13 and 15-17 are not merged upstream (2026-12-25). Patches 6 and
14 hold fixes from upstream `main`.

## Update workflow

1. Run `./rebuild-mine.sh`. It fetches upstream, rebases every `patch/*` branch,
   and rebuilds `my/freecad` = base + patches.
2. On a conflict: resolve it, run `git rebase --continue`, then run the script again.
   `rerere` is on, so a resolution recorded once is replayed automatically.
3. If the script reports an empty patch, upstream probably merged the fix.
   Remove the branch from `patches.txt`.
4. Move to a new release: `BASE=origin/releases/FreeCAD-27-0 ./rebuild-mine.sh`.
5. Build: `pixi run configure && pixi run build` in `FreeCAD-mine`. Run the tests
   of each patch (listed below). Push:
   `git push --force-with-lease fork my/freecad $(grep -v '^#' patches.txt)`.

## Stable version

`FreeCAD-stable` (branch `my/stable`, local only) is the version for daily use. It has its
own source, pixi environment and build, so work in `FreeCAD-mine` does not change it.
`~/Applications/FreeCAD Mine.app` and `./fc-crash run` start it.

- Update it to the tested `my/freecad`: close FreeCAD, then run `./update-stable.sh`.
- Go back to the previous version: `./update-stable.sh 'my/stable@{1}'`.

Do not edit or build in `FreeCAD-stable` by hand.

## Crash workflow

Crash folders go to `~/FreeCAD/crashes/<YYYYMMDD-HHMMSS>/` (outside git). Each has
`summary.md`, `report.ips`, the matching `.fcrash` if found, and from `run` also `run.log`
(terminal output) and `freecad.log` (`--log-file`, with level prefixes). A run with errors
but without a crash gets a folder too. The logs of a run without errors are deleted.
Run all commands below from `~/FreeCAD/fork-tools` (`cd ~/FreeCAD/fork-tools`).

1. `./fc-crash run` starts `build/relWithDebInfo/bin/FreeCAD` through pixi in `FreeCAD-stable`.
   After the exit (also after Ctrl+C) it files the crash and the log errors. After a crash it then asks
   "Start Claude to fix it? [y/N]".
2. `./fc-crash collect` collects and files the newest `FreeCAD-*.ips` that is not collected
   yet, for a crash outside `run`. It also searches `DiagnosticReports/Retired/`, which can
   have reports from test and sanitizer runs. Collected names are in
   `~/FreeCAD/crashes/.collected`.
3. `./fc-crash report <folder>` files the problems of a folder again. Use it after a network,
   `gh` or model failure.
4. `./fc-crash fix <folder>` starts an interactive Claude session in `FreeCAD-mine`
   with the folder and the patch-stack rules of this file as its first message.

**Issues.** They go only to the private repository `SergeySD/freecad-crashes`, without a
question. The tool stops if that repository is not private. Labels: `crash-report`, `log-error`.
- Only `Err:` and `Critical:` messages and tracebacks from `freecad.log` count. At most 20
  new ones are filed at a time; `report <folder>` continues with the next ones. Claude Haiku (`claude -p`, no tools) marks them as bug or noise
  and writes the title and summary. A crash is always filed, also when the model fails.
- The first line of an issue body, `<!-- fc-sig:<hash> -->`, identifies the problem. Do not
  remove it. The same problem adds a comment, and reopens a closed issue, without a model call.
- Home path, user name, temp paths, email addresses and document names are removed first.
  `.ips`, `.fcrash` and full logs stay on this machine.
- A crash without a macOS report gets no issue. Run `collect` when the report is there.

**Dock icon.** `./install-app.sh` creates `~/Applications/FreeCAD Mine.app`, which starts
`fc-crash app` without a terminal. Drag it to the Dock. Run the script again if `fork-tools` moves.
After a crash a dialog offers Claude, and only then Terminal opens. Output:
`~/Library/Logs/fc-crash.log`.

Tests: `python3 -I -m unittest discover -p 'test_*.py'`.

---

## 1. patch/gh-26144-macos-sleep

**Intent.** On macOS with the lid closed and an external monitor, the FreeCAD
main window stops updating after wake (issue #26144). Input, menus and popups
still work. macOS removes the monitor during wake and briefly makes a phantom
display primary. Qt does not attach the main window's NSOpenGLContext to its
NSView again: `QCocoaGLContext::setDrawable` returns early when the view is the
same, so the old AppKit GL surface stays stale. This code is the same in Qt 6.11.3
and 6.12.1, so Qt 6.12 does not fix it.

**Implementation** (macOS only, `#if defined(Q_OS_MACOS)`):
- `src/Gui/MacDisplayRecovery.h` (new, header only): class `MacDisplayRecovery`.
  - `observe(window)`: connects `QGuiApplication::screenRemoved` and `screenAdded`
    to a 1000 ms single-shot `QTimer` (debounce). `screenRemoved` sets `pending`.
    The timer calls `window.update()`.
  - `afterEvent(window, type)`: runs after `QMainWindow::event` for
    `UpdateRequest` and `Show`. If `pending`, the timer is idle, and the current
    `QOpenGLContext` belongs to the top-level window surface, it makes the context
    current on a temporary `QOffscreenSurface` and then on the window surface again.
    `QCocoaGLContext` clears the drawable for an offscreen surface, so switching
    back attaches the same NSView again. Then it clears `pending` and calls
    `update()`. It never switches surfaces on a viewport's own context.
- `src/Gui/MainWindow.cpp`: member `MacDisplayRecovery displayRecovery` in
  `MainWindowP`. Constructor calls `observe(*this)`. `MainWindow::event` calls
  `afterEvent` for `UpdateRequest` and `Show`, and logs
  "Reattached the main window OpenGL drawable after display removal".
- `src/Gui/CMakeLists.txt`: adds the header.
- `tests/src/Gui/MacDisplayRecovery.cpp` + `tests/src/Gui/CMakeLists.txt`: Qt test
  `TestMacDisplayRecovery` (`setup_qt_test(MacDisplayRecovery)`).

**Recreate.** Write the header as described, hook it into `MainWindow::event`, and
add the Qt test. Source branch: `fix/gh-26144-macos-window-after-sleep` in
`FreeCAD-git`. Plan: `_bmad-output/initiative-occt-crash-protection/plan-gh-26144-macos-window-after-sleep.md`
(the plan describes an earlier approach that recreated the window; the final code
uses the context rebind above).

**Tests.** `build/relWithDebInfo/tests/MacDisplayRecovery_Tests_run` (5 tests).
Manual: sleep and wake with the lid closed and the external monitor connected.
Earlier runs with the patch passed twice on Qt 6.11.3 and once on Qt 6.12.1.

**2027-01-01 comparison** ([issue #6](https://github.com/SergeySD/freecad-crashes/issues/6)).
All three cycles used FreeCAD Mine `dbe53a58ed`, Qt 6.12.1 and macOS 27.3.1 with
the lid closed. Qt removed and restored the DELL P3225QE on each wake.

- A1 without the patch (5 min 20 s elapsed including DarkWake) froze the main
  window. Buttons responded and resizing scaled the stale image. Qt logged no
  drawable reset for the main window.
- B1 (28 s) and B2 (1 min 53 s elapsed including DarkWake) both passed with
  the patch in the same session. On each wake the Qt OpenGL trace showed the
  main context switching to an offscreen surface and rebinding the same QNSView.
  Neither cycle produced the separate FreeCAD "Reattached" message.

Keep the patch. Sleep durations differed. The planned comparison still includes
two short cycles on A, one on B and a sleep over one hour per build.

---

## 2. patch/dressup-outside-body

**Intent.** Issue #34989. A Fillet, Chamfer or other dress-up feature pasted
outside a PartDesign Body crashes FreeCAD when the user clicks "Select" in its
task panel. `TaskDressUpParameters::setSelectionMode` dereferences
`getBodyViewProvider()`, which is null without a Body. The patch also fixes the
visibility of the feature and its base outside a Body.

**Implementation:**
- `src/Mod/PartDesign/Gui/TaskDressUpParameters.cpp`: null check for the Body view
  provider. Without a Body, remember the dress-up itself as the shown view
  provider, and leave selection mode with `showPreviousFeature(false)`.
- `src/Mod/PartDesign/Gui/ViewProvider.cpp/.h`: without a Body and a
  `BaseFeature`, `showPreviousFeature` uses `getBaseObject()` (inside a Body it is
  not used, because it can return another object for the first feature).
  New `rememberVisibility()` / `restoreVisibility()` with member
  `visibilityBeforeEdit`: `setEdit` saves the visibility of the feature, its base,
  the base's Body and the Body group. `unsetEdit` restores it, first hides, then
  shows. `showPreviousFeature(true)` also shows the Body of the base.
- `src/Mod/PartDesign/Gui/TaskFeatureParameters.cpp`: outside a Body, `accept()`
  shows the feature and hides the base after `resetEdit()` (keeps the OK convention).
  For a new dialog it saves the visibility again.
- `src/Mod/PartDesign/TestPartDesignGui.py`: test classes `TestDressUpOutsideBody`
  and `TestEditOutsideBody`.

**Recreate.** Plan with full design notes:
`_bmad-output/initiative-occt-crash-protection/plan-gh-34989-dressup-outside-body.md`.
Source branch: `fix/dressup-pasted-outside-body` (pushed to `fork`).

**Tests.** GUI tests, run one class at a time (the full module crashes at shutdown
on the unpatched build too):
`bin/FreeCAD -t TestPartDesignGui.TestDressUpOutsideBody` and
`bin/FreeCAD -t TestPartDesignGui.TestEditOutsideBody`.

---

## 3. patch/occt-signal-guards

**Intent.** On macOS, a segfault inside OCCT (for example the oversized fillet of
FreeCAD #25134 / OCCT #1822) kills FreeCAD. The old guards (`Base::SignalException`,
`Part::SignalException`) throw a C++ exception from a SIGSEGV handler, which works
only with GCC on Linux. The patch uses OCCT's own signal conversion on Linux and
macOS, so the fault becomes a `Standard_Failure` and the feature goes into error.

**Implementation:**
- `src/Mod/Part/App/OcctFaultHandler.{h,cpp}` (new):
  `Part::installOcctFaultHandlers()` installs one process-wide SIGSEGV/SIGBUS
  handler (`SA_SIGINFO | SA_ONSTACK`, once only). Inside an OCCT try block it
  unblocks the signal and calls `Standard_ErrorHandler::Abort`. Otherwise it
  restores the previous action (FreeCAD's crash reporter) and re-raises.
  `Part::catchOcctFaults(fn)` runs `fn` inside `OCC_CATCH_SIGNALS`.
- `src/Mod/Part/App/CMakeLists.txt`: `OCC_CONVERT_SIGNALS` for Part on Apple and
  Linux (without it `OCC_CATCH_SIGNALS` sets no jump target). Adds
  `OcctFaultHandler.*`, removes `SignalException.*`.
- `src/Mod/Part/App/AppPart.cpp`: calls the installer (replaces the commented
  `OSD::SetSignal` block).
- `src/Mod/Part/App/PartFeature.cpp`: `OCC_CATCH_SIGNALS` in `Feature::recompute()`.
  On `OSD_SIGSEGV`/`OSD_SIGBUS` it restores `App::Recompute` and logs a warning to
  save the document under a new name.
- The old guard sites now call `Part::catchOcctFaults` around the OCCT call only:
  `FCBRepAlgoAPI_BooleanOperation.cpp` (`Build`), `FeatureFillet.cpp`,
  `FeatureChamfer.cpp`, `ExtrusionHelper.cpp`, `TopoShape.cpp`,
  `TopoShapeExpansion.cpp` (offset, chamfer, fillet), Sketcher
  `DrawSketchHandlerOffset.h`. Guards that a guarded callee already covers are
  deleted (`FeaturePartBoolean.cpp`, `FeatureExtrusion.cpp`, PartDesign
  `FeatureFillet.cpp`, `FeatureChamfer.cpp`).
- Removed: `Base::SignalException` (`src/Base/Exception.{h,cpp}`),
  `src/Mod/Part/App/SignalException.{h,cpp}`, `tests/src/Mod/Part/App/SignalException.cpp`.
- Tests: `tests/src/Mod/Part/App/OcctFaultHandler.cpp`, `TestFillet.py` with
  fixture `PartDesignTests/Fixtures/oversized-fillet-25134.brep`.

**26.3 specific.** 26.3 still supports OCCT < 7.6. In
`FCBRepAlgoAPI_BooleanOperation::Build` keep the `#if OCC_VERSION_HEX >= 0x070600`
check and wrap both calls (`Build(progressRange)` and `Build()`) in
`catchOcctFaults`. `main` dropped the old branch.

**Recreate.** Plan: `_bmad-output/initiative-occt-crash-protection/plan-occt-recompute-guard.md`
(Code Map lists every guard site). Source branch: `occt-signal-guards` (pushed
to `fork`).

**Tests.** `tests/Part_tests_run` (354 tests, includes the 11 `OcctFault*` tests,
filter `--gtest_filter='*OcctFault*'`) and `bin/FreeCADCmd -t PartDesignTests.TestFillet` (6).

---

## 4. patch/assembly-link-undo

**Intent.** Undo (or redo) segfaults when an `AssemblyLink` depends on the
assembly that the undo changes. Undo restores the assembly's `Group`;
`onChanged(Group)` then called `AssemblyLink::updateContents()` on the dependent
links. That creates and deletes objects while the transaction is still applied,
so the same undo later removes an object that no longer exists
(`Document::_removeObject` with a null name) or uses a freed one. Found by a crash
in the GUI on 2026-12-25. The same code is in `main`.

**Implementation:**
- `src/Mod/Assembly/App/AssemblyLink.cpp`, `onChanged`: after the `isRestoring()`
  check, if `getDocument()->isPerformingTransaction()`, then for `Group` only call
  `touch()` on the `AssemblyLink`s in `getInList()`, call `App::Part::onChanged`,
  and return. This also skips the `Rigid` branch, which deleted joints during undo.
- `src/Mod/Assembly/App/AssemblyObject.cpp`, `onChanged(Group)`: in a transaction
  call `touch()` on the dependent links instead of `updateContents()`.
- The next recompute runs `AssemblyLink::execute()` → `updateContents()`.

**Recreate.** About 20 lines in the two `onChanged` functions as described.

**Tests.** `AssemblyTests/TestCore.py::test_undo_redo_component_added_to_linked_assembly`
(segfault before the fix) and
`test_undo_redo_rigid_toggle_with_grounded_assembly_link` (Rigid/Flexible undo with a
grounded link; passes with and without the fix, guards the skipped Rigid branch).
Run `bin/FreeCADCmd -t TestAssemblyWorkbench`.

---

## 5. patch/qt-6.12

**Intent.** Use Qt 6.12.1. It fixes a macOS crash in `QMacAccessibilityElement`
when an accessibility client (for example Grammarly) reads the Model tree while
its rows change (QTBUG-149612, qtbase 8148c48deb). Qt did not backport the fix to
6.11. Upstream `main` made the same change in `ed540d761b`.

**Implementation** (2 commits):
1. Cherry-pick of upstream `2c123c56cb` "Dynamic .ui loading: fallback to PATH for
   Qt 6.12" (`src/Gui/UiLoader.cpp`). Upstream `60ffc051f7` (CMake fixes for Qt
   6.12) is already in 26.3. `a9d6ccba7c` (Q_OS_MAC → Q_OS_MACOS) only removes
   warnings and is not included.
2. `pixi.toml`: `qt6-main = ">=6.12.1,<6.13"` and `qt6-wayland = ">=6.12.1,<6.13"`
   (2 lines). Then `pixi lock` regenerates `pixi.lock`. Do not cherry-pick the
   upstream lock: it belongs to the `main` dependencies.

**Rebase conflicts.** When upstream changes the 26.3 lock, this patch conflicts on
`pixi.lock`. Resolution: take the upstream lock (during a rebase `--ours` is the
upstream side: `git checkout --ours pixi.lock`), run `pixi lock`, `git add pixi.lock`,
`git rebase --continue`.

**Lock side effects.** On macOS arm64 only `qt6-main` and `pyside6` changed. On
Linux `pixi lock` also changed other packages (graphviz 14 → 12, gtk3 → gtk2,
libpq 18 → 19, and more).

**Tests.** After `pixi run configure`, the configure log must show
`Qt version: 6.12.1`. All tests of the other patches. Help > About shows Qt 6.12.1.

---

## 6. patch/backport-crash-fixes

**Intent.** Crash fixes that upstream merged to `main` but not to
`releases/FreeCAD-26-3` (checked 2026-12-25). Found by a comparison of the two
branches (`git cherry` plus crash words in the commit titles), so the list may be
incomplete.

**Implementation** (6 commits, `git cherry-pick -x` from `main`, no conflicts):
1. `0cafef1e58` App: dangling pointer from `getUserParameterTemplatePath()`.
2. `7741ec4581` TechDraw: crash on cancel in line decoration.
3. `232e983da8` TechDraw: crash on undo after removal of a cosmetic edge, vertex
   or centerline.
4. `54157d9119` App: dangling name in `ElementMap::restore` with zero index.
5. `b56b89e88c` App: use after free in `ElementMap::getElementHistory`.
6. `5a3cbbb9ca` App: crash on `-c` with an invalid file name.

Not included: `6d7ecc400c` (Sketcher `setDatum`). 26.3 already has it as
`3829586022` (backport #34576).

**Recreate.** `git switch -c patch/backport-crash-fixes <base>`, then
`git cherry-pick -x` the commits above in this order.

**Drop.** These are upstream commits. When 26.3 gets a backport, or on a move to a
release that contains them, the rebase drops the commit or reports a conflict. Use
`git rebase --skip` for a commit that the base already has.

**Tests.** `tests/App_tests_run`, `tests/TechDraw_tests_run`. The undo tests in
`TDTest/DrawViewPartTest.py` need the GUI: `bin/FreeCAD -t TestTechDrawGui`.

---

## 7. patch/recompute-deleted-objects

**Intent.** Issue #27781. An observer of `signalRecomputed` can delete an object that
is still in the object list of the running recompute (the CAM tool bit observer does
this). The tree view then reads freed memory in `DocumentItem::slotRecomputed`.

**Implementation.** Cherry-pick of commit `06ea3538f8a9` by paddle from
https://github.com/AstoCAD/FreeCAD, extended locally for cross-document links.
`Document::recompute` shares a deferred deletion queue across the documents
that own objects in the dependency list. Nested recomputes keep the outer
queue alive. Removed objects survive the remaining observers and error
reporting (`src/App/Document.cpp`, `src/App/private/DocumentP.h`).

**Recreate.** `git fetch https://github.com/AstoCAD/FreeCAD.git 06ea3538f8a9cfc7a4e201f44c0bb71d8ca5cefc`,
then cherry-pick it and replay the cross-document changes from this branch.

**Tests.** `bin/FreeCADCmd -t Document` checks deletion in the same document and
through an external `App::Link`. The second observer can read the removed object
until recompute returns. Also run `bin/FreeCAD -t CAMTests.TestPathHelix` in the
sanitizer build.

---

## 8. patch/draft-tracker-points

**Intent.** The rectangle and polygon trackers passed 5 and 4 points to Coin3D but gave
a count of 50, so Coin3D read past the end of the array.

**Implementation.** `src/Mod/Draft/draftguitools/gui_trackers.py`: the rectangle uses a
count of 5. The polygon starts with four points. On construction and each change
of side count, `setNumVertices` adds zero-filled coordinates as needed before
publishing the vertex count to Coin. This includes the closing point even when
the polygon has 50 or more sides.

**Tests.** Run `bin/FreeCAD -t drafttests.test_pivy` with a fresh profile.
The rectangle test initializes its working plane. Polygon tests check point
initialization and resizing through 99 sides before the next redraw.

---

## 9. patch/camera-missing

**Intent.** `View3DInventor::deleteSelf` removes the scene and its camera, but Qt deletes
the view later. If the command timer runs in between, `getCamera()` threw an exception
that nothing caught, and FreeCAD stopped.

**Implementation.** `src/Gui/View3DInventor.cpp`: `getCamera()` returns an empty string
when there is no camera, like the Python `getCamera()`. The file has CRLF line endings.

**Tests.** `bin/FreeCAD -t TestMDIView` (1 new test).

---

## 10. patch/macos-quit-cleanup

**Intent.** On macOS a system quit request (Dock > Quit, `QApplication.quit()`) skipped
the FreeCAD cleanup, so settings changed since the last save were lost. Qt calls
`[NSApp terminate:]`, FreeCAD closes the main window inside that request
(`GUIApplication::commitData`), and `MainWindow::closeEvent` called `qApp->quit()` again.
AppKit answers the nested request with `exit()`, so `main()` never reached
`App::Application::destruct()`. The same early exit replaced the exit code of GUI test
runs and could crash in PySide (`recursive_mutex lock failed`).

**Implementation.** `src/Gui/MainWindow.cpp`, `closeEvent`: `qApp->exit()` instead of
`qApp->quit()`. It stops the event loop without a second macOS request.
`delayedStartup` stores the exit request of a GUI test run in
`GUIApplication::caughtException` and does not throw, because exceptions cannot pass
through Qt on macOS.

Unsaved documents at a system quit: see patch 11.

**Tests.** `bin/FreeCAD -t TestApplicationQuit` (new module, registered in
`src/Mod/Test/CMakeLists.txt` and `InitGui.py`). It starts FreeCAD as a subprocess with
temporary settings files.

---

## 11. patch/macos-quit-unsaved

**Intent.** A system quit request on macOS (Dock > Quit) discarded unsaved documents
without a question. `QCocoaSessionManager::allowsInteraction()` is always false, so
`GUIApplication::commitData` closed all documents. Release 26.3.0 does the same.

**Implementation.** `src/Gui/GuiApplication.cpp`, `commitData`: on macOS it closes the main
window as the window button does, so the save question appears and Cancel stops the quit.
GUI test runs (`caughtException`, set by patch 10) and hidden starts do not ask.

**Tests.** `bin/FreeCAD -t TestQuitUnsaved` (Cancel, then Save, and a test run that leaves
a modified document). Apply patch 10 first.

---

## 12. patch/undefined-behavior

**Intent.** Remove the undefined behavior that UBSan reported in the FreeCAD code
(2026-12-25). Two reports had a visible effect: far points wrapped to a wrong screen
position, and the Part progress bar jumped between 0 and 100.

**Implementation.** Two commits.
- Backport of `4fe2b64cc0` from `main` (`ProgressIndicator::Show`). Drop it when the base
  contains it.
- `View3DInventorViewer::getPointOnViewport` limits the pixels to the range of `short`.
  `CircularPatternExtension` limits the count before the conversion to `int`.
  `AreaClipper.cpp` and `Curve.cpp` (libarea) keep the `acos()` argument at -1 or more.
  `eDXFGroupCode_t` has the underlying type `int`. `ViewProviderDocumentObject::update`,
  `Gui::Document::slotChangedObject`, `Gui::Application::updateActions` and
  `DlgAddProperty::recordMacroAdd` check for null.

**Not fixed.** Coin (`SoCallbackList.cpp:156`, `SoNonIndexedShape.cpp:170`) is a submodule
and needs its own fork. `tests/.../OcctFaultHandler.cpp:50` crashes on purpose.

**Tests.** `bin/FreeCAD -t TestMDIView` (far points). For the other places, run the
sanitizer build and look for `runtime error` in the output.

---

## 13. patch/startup-lock-race

**Intent.** FreeCAD sometimes closed immediately when two instances started at almost the
same time ("Failed to create a file lock for the IPC"). A starting instance locks the lock
files of the other instances for a moment to look for crashes
(`DocumentRecoveryHandler::checkForPreviousCrashes`), and can delete them. Before the fix,
2 of 24 real starts failed with 4 instances at a time. After the fix, 0 of 40 failed.

**Implementation.** `src/Gui/Application.cpp`: `acquireInstanceLock` creates and locks the
file again, up to 40 times with 50 ms between the attempts. It also checks that the file
still exists after the lock, because crash recovery needs it.

**Tests.** `bin/FreeCAD -t TestStartupLock` (not on Windows). The test simulates the scan of
another instance. It is skipped if the simulated scan never locks the file first.

---

## 14. patch/backport-workbench-fixes

**Intent.** Two tests of the `Workbench` module failed, also in release 26.3.0. One showed
a real error: each call of the Python function `isSpinning()` of the 3D viewer failed.
Two tests of `TestAssemblyWorkbench` failed too, because a mocked object had no `Label`.

**Implementation.** Three commits from `main`. Drop the patch when the base contains them.
- `80686ab746`: `isSpinning()` is a varargs method (`View3DViewerPy.cpp`, `.h`).
- `e84c86b2d6`: the orientation test does not depend on the start orientation of the camera
  or on the animation setting (`src/Mod/Test/Workbench.py`).
- `3bc8b7d2e0`, only the `Label` line in `AssemblyTests/TestCommandCreateView.py`. The commit
  also splits `TestAssemblyWorkbench` into `TestAssemblyApp` and `TestAssemblyGui`.

**Tests.** `bin/FreeCAD -t Workbench` and `bin/FreeCAD -t TestAssemblyWorkbench`.

---

## 15. patch/assembly-insert-from-group

**Intent.** An assembly in a group or a Part could not insert the other objects beside it. The
part list of Insert Component skipped each parent of the active assembly with all its children.

**Implementation.** `buildPartList` in `src/Mod/Assembly/CommandInsertLink.py`: a parent that is a
group or an `App::Part` stays in the list as a container that cannot be inserted. Each child is
still checked, so a dependency loop stays impossible. A container without an entry is removed.
A parent assembly stays hidden, as upstream intends.

**Tests.** `bin/FreeCAD -t TestAssemblyWorkbench` (6 tests in `TestCommandInsertLink.py`).

---

## 16. patch/attachment-loop

**Intent.** Edit Attachment in the tree menu accepted a face of an object that depends on the
sketch, for example the pad made from it. This created a dependency loop ("The graph must be a
DAG"). The dialog of the Part menu (Python) and Attach Sketch already refuse this.

**Implementation.** `src/Mod/Part/Gui/TaskAttacher.cpp`: `canUseAsReference()` uses
`testIfLinkDAGCompatible()` and shows a message. `addToReference()` (selection) and
`onRefName()` (typed text) call it. A Python script can still create a loop.

**Tests.** `bin/FreeCAD -t TestPartGui` (`AttachmentDialogTestCases`).

---

## 17. patch/joint-error-label

**Intent.** The error of a joint with a broken reference showed the joint name twice.

**Implementation.** `execute` in `src/Mod/Assembly/JointObject.py` does not add the label. The
document adds it to each recompute error.

**Tests.** `bin/FreeCADCmd -t TestAssemblyWorkbench`
(`test_broken_joint_reference_message_has_no_label`).

---

## 18. patch/occt-worker

Based on patch 3. Installs FreeCADOcctWorker beside FreeCADCmd in bin.
The helper isolates PartDesign Fillet and Chamfer, Cut/Fuse/Common via the
supported TopoShape Boolean path, and the PerformByJoin part of 3D Offset.
Keep the signal handlers for local work, including extrusion, Sketcher offset,
local Part operations and explicit OFF. A missing helper fails the operation.
The caller never retries a crashed operation locally.

## 19. patch/occt-fillet-validity

Checks the final PartDesign fillet after refinement and solid extraction in
both paths. A failed recompute preserves the last published shape and placement.
Changing Refine alone cannot turn an invalid result into a success. The #25134
fixture at radius 34 exercises a self-intersecting result without a crash.

## 20. patch/occt-worker-persistent

Reuses a child on the calling thread for up to 1000 requests. The caller expires
an idle slot after 30 seconds. The child has a 35-second idle timeout and retires
after a request if peak RSS reaches 256 MiB. Crashes, exchange failures and
cancellation during a request discard the process. A separate child handles
the next request.

## 21. patch/occt-worker-defaults

FreeCAD Mine on macOS builds the helper and uses all supported operations with
reuse by default. If an existing CMake cache has the feature disabled, configure
once with `pixi run configure-rel-with-deb-info -DFREECAD_OCCT_WORKER=ON`.
Linux remains opt-in. The policy is read when Part loads. Restart after changes.

- Local computation with signal guards: `FREECAD_OCCT_WORKER=off pixi run freecad`.
- Single-use helper: `FREECAD_OCCT_WORKER_PERSISTENT=0 pixi run freecad`.
- Limit isolation by setting FREECAD_OCCT_WORKER to fillet, chamfer, dressup,
  boolean or offset. Unset both variables to restore the macOS defaults.
- Disable the helper at build time with `-DFREECAD_OCCT_WORKER=OFF`.

Run CTest OcctWorker tests and FreeCADCmd -t TestPartDesignApp. The integration
test checks launch count without either environment variable on macOS. Test
records are in `../_bmad-output/initiative-occt-crash-protection/stage-5`.
The separate daily checkout is managed by update-stable.sh.

## 22. patch/occt-compound-cut-history

RecursiveCutCompound saves Modified and Generated images after each local cut,
before the next Build replaces its history. Mark a source as removed only after
checking all siblings for surviving shapes and modified results. This keeps a
fillet on the first solid when the cutter moves. Worker history is unchanged.
Previously saved incorrect references may still need manual repair.

Run FreeCADCmd with each of `-t PartDesignTests.TestBoolean` and `-t TestPartApp`
both with default settings and with `FREECAD_OCCT_WORKER=off`. The regression
test is `testCompoundCutKeepsFilletOnFirstSolid`.

## 23. patch/occt-worker-part-dressup

Part Fillet and Chamfer, `Shape.makeFillet` and `Shape.makeChamfer` use the helper.
Each edge has its own pair of sizes. `OcctWorker::dressUp` in
`src/Mod/Part/Worker/PartBridge.h` holds the exchange, the naming and the errors for
Part and PartDesign. A failed operation is never retried locally. Keep patch 3:
the operations that patches 25 and 26 do not list, and explicit OFF, still run locally.

- A failed script call raises `CADKernelError`, not `Part.OCCError`. Escape raises
  `FreeCADAbort`, which `except Exception` does not catch.
- The result of a script call does not share topology (`isPartner`) with the source.
- The 30-second limit of the helper applies to Part fillets and chamfers.
- `FeatureFillet.cpp` and `FeatureChamfer.cpp` use CRLF line endings. Keep them.

Run CTest `OcctWorker|OcctFault|SignalHandlers`, `Part_tests_run`, and FreeCADCmd
with `-t TestPartApp` and `-t TestPartDesignApp`, both with default settings and with
`FREECAD_OCCT_WORKER=off`. Plan and test records:
`../_bmad-output/initiative-occt-crash-protection/plan-issue-4-part-fillet-chamfer-worker.md`
and `stage-6` in the same folder.

## 24. patch/nested-progress-cancel

`SequencerLauncher::stop()` ends the sequence only for its owner. Before, a progress
indicator inside a recompute erased the cancel request of the user. The cancellation
check of patch 26 for tapered extrusions needs this fix.

## 25. patch/occt-worker-part-boolean

Part Cut, Fuse, Common, Section, MultiFuse and MultiCommon use the helper. Before,
only `TopoShape::makeElementBoolean` did. `FeaturePartFuse.cpp` keeps its History property.
The helper does not trace a compound tool through its fusion, because local names do not.
`FeaturePartBoolean.cpp` and `FeaturePartFuse.cpp` use CRLF line endings. Keep them.

## 26. patch/occt-worker-wire-offset

Two commits. 2D Offset and tapered extrusion (Part and PartDesign) use the helper
operations `wireOffset` and `loft`. Sketcher Offset uses `wireOffset` for the preview,
with a limit of 2 seconds, and for the result.

- `FREECAD_OCCT_WORKER=extrusion` limits isolation to tapered extrusion. The mode `offset`
  now includes 2D Offset and Sketcher Offset.
- These makers report shapes that are not in the result. `Geometry.cpp` sends placeholders
  for them (`isLoose`), because the element names count them.
- The helper compiles `BRepOffsetAPI_MakeOffsetFix.cpp` from Part.
- FreeCAD adds a random number to duplicate names. The integration test ignores it.

Tests of patches 24 to 26: CTest `OcctWorker|OcctFault`, `Part_tests_run`, `Sketcher_tests_run`,
FreeCADCmd with `-t TestPartApp`, `-t TestPartDesignApp` and `-t TestSketcherApp`, and FreeCAD with
`-t SketcherTests.TestOffsetGui`. Inventory, measurements and the audit of patch 3:
`../_bmad-output/initiative-occt-crash-protection/stage-7/coverage.md`.

## 27. patch/dressup-outside-body-tests

GUI tests only, for the visibility of Pad, LinearPattern and Draft outside a Body.
Run FreeCAD with `-t TestPartDesignGui.TestDressUpOutsideBody`.

## 28. patch/occt-8-only

CMake refuses OCCT older than 8.0. The OCCT 7 code of patch 3 is removed. Do not send this
patch upstream: upstream still supports OCCT 7, and patch 3 keeps that support for its branch.
The OCCT 7 checks in upstream files stay. Their removal would cause rebase conflicts.

## 29. patch/occt-worker-sweeps

Loft, Sweep, PartDesign Pipe, Helix, modelled Hole threads, Thickness and general fuse (Slice,
BOPTools) use the helper. In the stack it comes before `patch/occt-8-only`.

- New policy modes: `loft`, `pipe`, `thickness`. General fuse belongs to `boolean`.
- `OcctWorker::share()` connects the copies of two replies. Without it a PartDesign Loft and a
  Recto-verso Thickness get other element names.
- FeaturePipe.cpp has the pipe settings twice: `setupAlgorithm()` and `isolatedParameters()`. If
  upstream changes the first, change the second too.
- The limit of 30 seconds for each request now also applies to sweeps and threads.

Tests: the same as for patches 24 to 26. Inventory and measurements:
`../_bmad-output/initiative-occt-crash-protection/stage-8/coverage.md`.

## 30. patch/occt-worker-projections

Hidden line removal (TechDraw, Sketcher, CAM, Import), C++ Booleans without element names,
cross-sections, draft angle, defeaturing, and extrusion or revolution up to a face use the helper.
In the stack it comes before `patch/occt-8-only`.

- New policy modes: `projection`, `draft`, `defeaturing`, `upto`. Booleans and slices belong to `boolean`.
- `OcctAlgo.cpp` compiles in Part and in the helper. `OcctIsolation.cpp` selects between the two.
- Foreground requests have a 30 s deadline, with a 2 s override for the Sketcher offset preview.
  Background requests have a 10 min deadline. The independent worker watchdog allows 60 s
  and 630 s respectively. Changing watchdog class retires the cached process.
- The client checks required history lists for general fuse and prism, and rejects a null
  revolution result. Boolean and Section clear the previous result before checking cancellation.
- Projections above 1000 iso lines run locally. The client detects the limit before dispatch.
- TechDraw runs alignment and cutting in one task. A failed task releases the waiting flag
  and skips the next build stage. A failed trim cannot publish the untrimmed cut.
- `OcctWorkerError` is a failure of the helper. Code that tries again after a model error must rethrow it.
- Also fixes two TechDraw errors: an exception in a background task ended FreeCAD, and a detail
  view without background threads computed twice.

Tests: the same as for patches 24 to 26, plus TestTechDrawApp, TestTechDrawGui and TestCAMApp.
Run CTest `OcctWorkerGuiRecovery` with a display. It copies the FreeCAD executable into
a temporary directory to test a missing helper in Sketcher and a failed cut followed by
a successful recompute in TechDraw. The macOS default-policy integration test checks
worker launches at requests 500, 1000 and 1001.
Inventory and measurements:
`../_bmad-output/initiative-occt-crash-protection/stage-9/coverage.md`.

## 31. patch/quit-failed-save

**Intent.** freecad-crashes issue 5. After a failed save, Return selected Don't Save and the latest
changes were lost. Upstream has the same code.

**Implementation.** Cancel is the default button in `MainWindow::closeAllDocuments` (quit, close all)
and in `Document::canClose` (close of one document). The new texts have no translations yet.

**Tests.** `bin/FreeCAD -t TestQuitUnsaved`: a failed save with Return, Escape, Cancel and Don't Save.
It extends the test of patch 11, so patch 11 is the parent. The test needs a display: with
`QT_QPA_PLATFORM=offscreen` one older test in this module stops with a timeout.

---

## 32. patch/workbench-regression-tests

Tests for two fixes from the 26.3 release branch. Run FreeCAD with `-t TestMaterialsGui`
to verify display mode selection under a temporary translator, and with
`-t bimtests.TestArchFence` to check wire creation from a path consisting of a single edge.
This patch depends only on the release branch.

## 33. patch/occt-worker-geometry

**Intent.** Each operation that creates or changes geometry runs in the helper. Reads stay in
FreeCAD. Before this patch, a crash of OCCT in refine, sewing, primitives, transforms, faces,
wires, surfaces, script classes or Part file import still closed FreeCAD.

**Implementation.** The branch starts at the full stack, because it changes code of patches 19
and 30. The script rebases it onto `my/freecad` after all patches before it. The start is in
`refs/mine/occt-worker-geometry-base`. In a new clone, set this ref by hand to the parent of
the first commit (`Part: run refine, sewing and solid construction in the OCCT worker`).

- New policy modes: `import`, `script`, `techdraw`, `export`, `mesh`.
- `ModelError` keeps the OCCT type of a model failure, or the nearest base type.
- `FollowUp` joins refine, orientation and validity checks to the request that builds the shape.
- `restoreElements` puts the source elements back into a result, so that shared edges stay shared.

- File > Open and Import of STEP, IGES and glTF: the helper reads the file and returns the document.
- The limits are 4 GiB of geometry and 512 MiB of metadata. Large requests get a longer deadline.
- `probe()` is for tools that change shapes in place (`ShapeFix`, `GeomPlate`, `HLRBRep.PolyAlgo`,
  `replaceShape`, `removeShape`). The helper runs the operation first as a crash test, then FreeCAD
  repeats it. These calls cost about twice as much.

- `OcctShapeTools.cpp` has the sweeps, projections, offsets, wire and face repairs, the Boolean
  check and the writers for STEP, IGES and STL. Export of a document also covers glTF.
- `makeElementWires` sends one repair request for all wires, then repairs only the ones that need it.

- `meshShape()` replaces `BRepMesh_IncrementalMesh`. The helper returns only triangles and lines, and
  `applyMesh()` attaches them to the shape of FreeCAD. A mesh that takes more than 30 s starts again
  with a deadline of 10 min. Escape does not stop a mesh that takes less.

**Stays in FreeCAD.** Models above the limits, Netgen and SMESH, BREP files, reads, and the Python
classes of curves and surfaces.

**Known limit.** The order of edges in `ProjectOnSurface` can change if a Boolean uses the same
source. A saved `Edge1` reference can then point to another edge.

**Cost.** Full recompute before and after this patch: BIMExample 2555 and 3087 ms, ArchDetail
3837 and 4299 ms, PartDesignExample 175 and 201 ms (M3 Pro).
Sweeps, repairs and export, without and with the helper: a sketch 0.6 and 1.0 ms, a sketch with
300 circles 36 and 52 ms, a mesh of 28000 triangles to a shape 0.78 and 1.17 s, STEP export of
500 solids 45 and 72 ms. Redraw of all visible objects: BIMExample 0.35 and 0.63 s, ArchDetail
0.15 and 0.27 s.
Import of a STEP file with 1501 objects: 15.64 s without the helper, 15.85 s with it. Mirror of a
model of about 296 MiB: 0.07 s and 8.4 s.

**Tests.** The same as for patch 30, plus TestPartApp, TestPartDesignApp, TestPartDesignGui,
TestSketcherApp, TestArch, TestArchGui and TestCAMGui. Tested only on macOS arm64.

## 34. patch/iges-loose-faces

IGES stores a solid as faces without a shell. The default import mode took only solids and shells
from a compound, so `Import.insert` gave an empty document. With `merge=True` the faces were lost.
The importer now keeps a compound without solids and shells as one object, and loose faces next
to solids as another one. Loose edges next to solids are still skipped.

This patch depends only on the release branch. Test: `FreeCADCmd -t TestImportApp`.

## 35. patch/draft-wpproxy

Double-clicking a working plane proxy in a reopened document could fail before Draft
registered `Draft_SelectPlane` ([issue #7](https://github.com/SergeySD/freecad-crashes/issues/7)).
When the command is missing, the view provider uses the same working plane alignment
as the command, selecting the proxy if the selection is empty. The current workbench
stays active.

This patch depends only on the release branch. Run `FreeCAD -t drafttests.test_creation`
in the GUI to check the plane position, orientation and selection cleanup.

## 36. patch/techdraw-export-unopened

**Intent.** Issue #33798. PDF export of a page that was never opened in a tab crashed, and its SVG
had no template. Only `showMDIViewPage()` filled the page scene.

**Implementation.** `ViewProviderPage::populateScene()` holds the scene calls of `showMDIViewPage()`.
`PagePrinter::preRenderSetUp()` (PDF and print) and `saveSVG()` call it when the page has no tab.
The export and `setTemplateMarkers()` also accept a page without a template.

This patch depends only on the release branch. `ViewProviderPage.cpp` and `.h` have CRLF line
endings. Upstream PR #33152 changes `postRenderCleanUp()` too, so a conflict is possible there.

**Tests.** `FreeCAD -t TestTechDrawGui` (GUI), class `DrawPageExportTest`. Printing to a printer
and "print all pages" are not tested.

## 37. patch/sketcher-hidden-layer-pick

**Intent.** Issue #34751, a regression from upstream PR #30412. A click in sketch edit mode could
select geometry on a hidden layer.

**Implementation.** `GeometryScreenPreselector` in `EditModeCoinManager.cpp` searches points and
curves in screen space and did not read the layer visibility. It now skips each layer that is off
in the `PointsGroup` switchboard, as Coin picking does. The file has CRLF line endings.

This patch depends only on the release branch. Remove it when upstream fixes the issue.

**Tests.** `FreeCAD -t TestSketcherGui` (GUI), `testGeometryOnHiddenLayerIsNotPreselected`. Three
tests of `TestCoincidentCommandGui` fail on macOS without this patch too: message boxes have an
empty title there. Box selection of hidden geometry is not tested.

## 38. patch/revolve-spline-on-axis

**Intent.** Issue #35391. On macOS a revolve gave an empty shape when a B-spline or Bezier edge has
both ends on the axis. A revolve up to a face gave a valid solid with a wrong volume.

**Cause.** `BRepSweep_Rotation::IsInvariant` in OCCT (8.0.2, and master of 2026-12-10) keeps a
reference to `aC.BSpline()->Poles()`. If the edge has a location, `BSpline()` returns a temporary
copy, so the poles are freed before the loop reads them. The edge then counts as lying on the axis.

**Implementation.** `bakeSplinesOnRevolveAxis()` in `TopoShapeExpansion.cpp` removes the locations
of the profile with `ShapeUpgrade_RemoveLocations`, only when such an edge exists.
`makeElementRevolve()` and `makeElementRevolution()` call it. The level must be `TopAbs_COMPOUND`:
the default keeps the location of a compound, and a sketch with more than one wire is a compound.

This patch depends only on the release branch. Remove it when OCCT holds the curve handle.

**Tests.** `Part_tests_run --gtest_filter='*SplineEndingOnAxis*'`, with `FREECAD_OCCT_WORKER` set to
`all` and to `off`. No automatic test covers the revolve up to a face.

## 39. patch/qt-file-dialog-cancel

**Intent.** [Crash log issue #8](https://github.com/SergeySD/freecad-crashes/issues/8).
Cancelling Save As or Merge Document logged a developer error about an empty filter.

**Implementation.** Qt returns an empty string on cancellation of a single-file dialog.
Appending it to a QStringList leaves one entry. In `FileDialogInternal::nativeFileDialog()`,
remove empty paths before checking for cancellation. Keep the diagnostic for an unknown
filter when a file was selected. This patch depends only on the release branch.

**Tests.** Run `Gui_tests_run --gtest_filter='FileDialog.*'`. With Qt-backed dialogs,
cancel Save As, Merge Document and Open Document and check the log for filter errors.
Save a document and merge it into a new document to verify accepted selections.

## Sanitizer build

`build/asan` in `FreeCAD-mine` (ASan and UBSan). Configure it with the preset
`conda-macos-rel-with-deb-info` and these options:

    -B build/asan -DFREECAD_USE_SANITIZER_ASAN=ON
    -DCMAKE_CXX_FLAGS="-fsanitize=undefined -fno-sanitize=vptr" -DCMAKE_C_FLAGS="-fsanitize=undefined"
    -DCMAKE_C_FLAGS_RELWITHDEBINFO="-O1 -gline-tables-only -DNDEBUG"
    -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O1 -gline-tables-only -DNDEBUG"

Build with `CCACHE_DISABLE=1 pixi run -- cmake --build build/asan`. Run tests with
`ASAN_OPTIONS=detect_container_overflow=0:detect_leaks=0`. Do not set `handle_segv=2` for
Part tests: it disables the OCCT fault guard of patch 3.
