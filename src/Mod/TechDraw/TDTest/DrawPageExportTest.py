# SPDX-License-Identifier: LGPL-2.1-or-later

import os
import tempfile
import unittest

import FreeCAD
import TechDrawGui

from .TechDrawTestUtilities import createPageWithSVGTemplate


class DrawPageExportTest(unittest.TestCase):
    """Export pages that were never opened in a tab (issue #33798)"""

    def setUp(self):
        self.doc = FreeCAD.newDocument("TDPageExport")
        self.page = createPageWithSVGTemplate(self.doc)
        self.annotation = self.doc.addObject("TechDraw::DrawViewAnnotation", "Annotation")
        self.annotation.Text = ["ExportedAnnotation"]
        self.page.addView(self.annotation)
        self.doc.recompute()
        self.tempDir = tempfile.TemporaryDirectory()

    def tearDown(self):
        FreeCAD.closeDocument(self.doc.Name)
        self.tempDir.cleanup()

    def export(self, exporter, name):
        path = os.path.join(self.tempDir.name, name)
        exporter(self.page, path)
        with open(path, "rb") as file:
            return file.read()

    def testPdfOfUnopenedPage(self):
        content = self.export(TechDrawGui.exportPageAsPdf, "unopened.pdf")
        self.assertTrue(content.startswith(b"%PDF"))
        self.assertIn(b"%%EOF", content[-16:])

    def testSvgOfUnopenedPageHasTemplate(self):
        content = self.export(TechDrawGui.exportPageAsSvg, "unopened.svg")
        self.assertIn(b'id="DrawingContent"', content)
        # an element of TestTemplate.svg
        self.assertIn(b'id="metadata849"', content)

    def testExportOfPageWithoutTemplateRaises(self):
        self.page.Template = None
        with self.assertRaises(RuntimeError):
            self.export(TechDrawGui.exportPageAsPdf, "no-template.pdf")
