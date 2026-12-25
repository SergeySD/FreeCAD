# SPDX-License-Identifier: LGPL-2.1-or-later
# /****************************************************************************
#                                                                           *
#    Copyright (c) 2025 Weston Schmidt <weston_schmidt@alumni.purdue.edu>   *
#                                                                           *
#    This file is part of FreeCAD.                                          *
#                                                                           *
#    FreeCAD is free software: you can redistribute it and/or modify it     *
#    under the terms of the GNU Lesser General Public License as            *
#    published by the Free Software Foundation, either version 2.1 of the   *
#    License, or (at your option) any later version.                        *
#                                                                           *
#    FreeCAD is distributed in the hope that it will be useful, but         *
#    WITHOUT ANY WARRANTY; without even the implied warranty of             *
#    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU       *
#    Lesser General Public License for more details.                        *
#                                                                           *
#    You should have received a copy of the GNU Lesser General Public       *
#    License along with FreeCAD. If not, see                                *
#    <https://www.gnu.org/licenses/>.                                       *
#                                                                           *
# ***************************************************************************/

"""
Unit tests for CommandInsertLink module.

This module contains unit tests to verify the proper handling of null
LinkedObject references in the TaskAssemblyInsertLink.accept() method.
Tests ensure that invalid objects are gracefully skipped without causing
AttributeError crashes.
"""

from AssemblyTests.TestCore import AssemblyTestBase
import unittest
from unittest.mock import patch, MagicMock

import FreeCAD as App

# Only import CommandInsertLink if GUI is available
if App.GuiUp:
    import CommandInsertLink


def _msg(text, end="\n"):
    """Write messages to the console including the line ending."""
    App.Console.PrintMessage(text + end)


@unittest.skipIf(not App.GuiUp, "GUI tests require FreeCAD GUI mode")
class TestCommandInsertLink(AssemblyTestBase):
    """Unit tests for CommandInsertLink module."""

    @patch("FreeCADGui.PySideUic.loadUi")
    @patch("CommandInsertLink.TaskAssemblyInsertLink.adjustTreeWidgetSize")
    def test_mixed_valid_and_invalid_objects(self, _mock_adjustTreeSize, _mock_loadUi):
        """Test that accept() handles a mix of valid and invalid objects correctly."""
        operation = "Handle mixed valid/invalid objects"
        _msg(f"  Test '{operation}'")

        mock_view = MagicMock()
        mock_view.getSize = MagicMock(return_value=(800, 600))
        task = CommandInsertLink.TaskAssemblyInsertLink(self.assembly, mock_view)

        # Create a mix of valid and invalid objects
        test_objects = [
            # Valid object (would work in real scenario)
            {
                "addedObject": type(
                    "ValidObject",
                    (),
                    {
                        "Name": "ValidObject",
                        "Label": "Valid Object",
                        "LinkedObject": type(
                            "ValidLinkedObject", (), {"Name": "ValidLinkedObjectName"}
                        )(),
                    },
                )(),
                "translation": App.Vector(1, 1, 1),
            },
            # Invalid: LinkedObject is None
            {
                "addedObject": type(
                    "InvalidObject1",
                    (),
                    {"Name": "InvalidObject1", "Label": "Invalid Object 1", "LinkedObject": None},
                )(),
                "translation": App.Vector(2, 2, 2),
            },
            # Invalid: No LinkedObject attribute
            {
                "addedObject": type(
                    "InvalidObject2", (), {"Name": "InvalidObject2", "Label": "Invalid Object 2"}
                )(),
                "translation": App.Vector(3, 3, 3),
            },
            # Invalid: LinkedObject.Name is None
            {
                "addedObject": type(
                    "InvalidObject3",
                    (),
                    {
                        "Name": "InvalidObject3",
                        "Label": "Invalid Object 3",
                        "LinkedObject": type("LinkedObjectWithNoneName", (), {"Name": None})(),
                    },
                )(),
                "translation": App.Vector(4, 4, 4),
            },
            # Invalid: No Name attribute
            {
                "addedObject": type(
                    "InvalidObject4",
                    (),
                    {
                        "Label": "Invalid Object 4",
                        "LinkedObject": type("LinkedObject", (), {"Name": "Something"})(),
                    },
                )(),
                "translation": App.Vector(5, 5, 5),
            },
        ]

        # Add all objects to insertion stack
        for obj_data in test_objects:
            task.insertionStack.append(obj_data)

        # Should handle the mix gracefully - invalid objects skipped, valid ones processed
        result = task.accept()
        self.assertTrue(result, "accept() should return True even with mixed valid/invalid objects")
        _msg("  Successfully handled mixed valid/invalid objects")

    @patch("FreeCADGui.PySideUic.loadUi")
    @patch("CommandInsertLink.TaskAssemblyInsertLink.adjustTreeWidgetSize")
    def test_empty_insertion_stack(self, _mock_adjustTreeSize, _mock_ui):
        """Test that accept() handles empty insertion stack correctly."""
        operation = "Handle empty insertion stack"
        _msg(f"  Test '{operation}'")

        mock_view = MagicMock()
        mock_view.getSize = MagicMock(return_value=(800, 600))
        task = CommandInsertLink.TaskAssemblyInsertLink(self.assembly, mock_view)

        # Don't add anything to insertion stack - it should remain empty
        self.assertEqual(len(task.insertionStack), 0, "Insertion stack should be empty")

        result = task.accept()
        self.assertTrue(result, "accept() should return True even with empty insertion stack")
        _msg("  Successfully handled empty insertion stack")

    def _listed(self, assembly):
        """Return the part list of the task as {path of labels: object}."""
        view = MagicMock()
        task = CommandInsertLink.TaskAssemblyInsertLink(assembly, view)
        # The tests with a mocked form can leave this preference on
        task.form.CheckBox_ShowOnlyParts.setChecked(False)
        listed = {}

        def collect(item, path):
            for i in range(item.childCount()):
                child = item.child(i)
                child_path = path + (child.text(0),)
                listed[child_path] = child.data(0, CommandInsertLink.QtCore.Qt.UserRole)
                collect(child, child_path)

        for item, doc in task.doc_item_map.items():
            if doc == self.doc:
                collect(item, ())
        task.reject()
        return listed

    def test_assembly_in_group_lists_objects_of_the_group(self):
        """An assembly in a group can use the other objects of that group."""
        outer = self.doc.addObject("App::DocumentObjectGroup", "Outer")
        group = outer.newObject("App::DocumentObjectGroup", "Group")
        box = group.newObject("Part::Box", "GroupedBox")
        group.addObject(self.assembly)
        self.doc.recompute()

        listed = self._listed(self.assembly)

        self.assertEqual(listed.get(("Outer", "Group", "GroupedBox")), box)
        self.assertIsNone(listed[("Outer", "Group")], "A group is not a component")
        self.assertNotIn(self.assembly, listed.values())

        link = self.assembly.newObject("App::Link", "Link")
        link.LinkedObject = box
        self.doc.recompute()
        self.assertTrue(link.isValid())
        self.assertNotIn(self.assembly, box.OutListRecursive)

    def test_group_with_only_the_active_assembly_is_not_listed(self):
        """A group without a usable component does not appear."""
        group = self.doc.addObject("App::DocumentObjectGroup", "Group")
        group.addObject(self.assembly)
        self.doc.recompute()

        self.assertNotIn(("Group",), self._listed(self.assembly))

    def test_objects_that_depend_on_the_assembly_are_not_listed(self):
        """A dependency loop stays impossible inside a group."""
        group = self.doc.addObject("App::DocumentObjectGroup", "Group")
        group.newObject("Part::Box", "GroupedBox")
        group.addObject(self.assembly)
        parent = group.newObject("Assembly::AssemblyObject", "ParentAssembly")
        link = parent.newObject("App::Link", "Link")
        link.LinkedObject = self.assembly
        self.doc.recompute()

        listed = self._listed(self.assembly)

        self.assertIn(("Group", "GroupedBox"), listed)
        self.assertNotIn(parent, listed.values())

    def test_assembly_in_part_lists_objects_of_the_part(self):
        """An assembly in a Part can use the other objects of that Part, but not the Part."""
        group = self.doc.addObject("App::DocumentObjectGroup", "Group")
        part = group.newObject("App::Part", "Part")
        box = part.newObject("Part::Box", "BoxInPart")
        empty = part.newObject("App::Part", "EmptyPart")
        part.addObject(self.assembly)
        self.doc.recompute()

        listed = self._listed(self.assembly)

        self.assertEqual(listed.get(("Group", "Part", "BoxInPart")), box)
        self.assertEqual(listed.get(("Group", "Part", "EmptyPart")), empty)
        self.assertNotIn(part, listed.values())
        self.assertNotIn(self.assembly, listed.values())

        link = self.assembly.newObject("App::Link", "Link")
        link.LinkedObject = box
        self.doc.recompute()
        self.assertTrue(link.isValid())
        self.assertNotIn(self.assembly, box.OutListRecursive)

    def test_part_with_only_the_active_assembly_is_not_listed(self):
        """A Part that contains the assembly and no usable component does not appear."""
        part = self.doc.addObject("App::Part", "Part")
        part.addObject(self.assembly)
        self.doc.recompute()

        self.assertNotIn(("Part",), self._listed(self.assembly))

    def test_parent_assembly_is_not_listed(self):
        """A parent assembly stays hidden with its components."""
        parent = self.doc.addObject("Assembly::AssemblyObject", "ParentAssembly")
        parent.newObject("Part::Box", "BoxInParent")
        parent.addObject(self.assembly)
        self.doc.recompute()

        self.assertNotIn(("ParentAssembly",), self._listed(self.assembly))
