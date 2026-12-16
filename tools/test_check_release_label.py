#!/usr/bin/env python3
"""Tests for check_release_label.py. Run with: python tools/test_check_release_label.py"""

import unittest

from check_release_label import check, cmake_version, raises_line, upgrading_notes


def cmake(version):
    return f"cmake_minimum_required(VERSION 3.28)\n\nproject(DreamEngine VERSION {version} LANGUAGES CXX)\n"


NOTES = "## What changes\n\nA change.\n\n## Upgrading\n\nRename `old()` to `new()`.\n\n## Release label\n"


class CheckReleaseLabelTest(unittest.TestCase):
    def test_reads_the_version(self):
        self.assertEqual(cmake_version(cmake("0.2.0")), (0, 2, 0))
        self.assertEqual(cmake_version(cmake("12.34.56")), (12, 34, 56))
        self.assertIsNone(cmake_version("project(Other VERSION 1.0.0)\n"))
        self.assertIsNone(cmake_version(""))

    def test_one_label_of_each_kind_passes(self):
        for label in ("release: feature", "release: fix", "release: none"):
            self.assertEqual(check([label, "documentation"]), [], label)

    def test_no_release_label_fails(self):
        problems = check(["bug", "enhancement"])
        self.assertEqual(len(problems), 1)
        self.assertIn("no release label", problems[0])
        self.assertIn("'release: fix'", problems[0])

    def test_no_labels_at_all_fails(self):
        self.assertIn("no release label", check([])[0])

    def test_two_release_labels_fail(self):
        problems = check(["release: fix", "release: feature"])
        self.assertEqual(len(problems), 1)
        self.assertIn("more than one", problems[0])

    def test_lookalike_labels_dont_count(self):
        self.assertIn("no release label", check(["release:fix", "Release: fix", "release"])[0])

    def test_breaking_passes_when_the_minor_rises_while_0x(self):
        self.assertEqual(check(["release: breaking"], cmake("0.2.0"), cmake("0.3.0"), NOTES), [])

    def test_breaking_passes_on_reaching_1_0(self):
        self.assertEqual(check(["release: breaking"], cmake("0.9.0"), cmake("1.0.0"), NOTES), [])

    def test_breaking_fails_when_the_version_stays(self):
        problems = check(["release: breaking"], cmake("0.2.0"), cmake("0.2.0"), NOTES)
        self.assertEqual(len(problems), 1)
        self.assertIn("from 0.2.0 to 0.3.0", problems[0])
        self.assertIn("it is 0.2.0", problems[0])

    def test_breaking_fails_when_only_the_patch_rises(self):
        self.assertIn("to 0.3.0", check(["release: breaking"], cmake("0.2.0"), cmake("0.2.1"), NOTES)[0])

    def test_breaking_fails_when_the_version_falls(self):
        self.assertEqual(len(check(["release: breaking"], cmake("0.3.0"), cmake("0.2.0"), NOTES)), 1)

    def test_breaking_from_1_0_needs_a_new_major(self):
        problems = check(["release: breaking"], cmake("1.3.0"), cmake("1.4.0"), NOTES)
        self.assertIn("to 2.0.0", problems[0])
        self.assertEqual(check(["release: breaking"], cmake("1.3.0"), cmake("2.0.0"), NOTES), [])

    def test_breaking_fails_without_a_readable_version(self):
        self.assertIn("base", check(["release: breaking"], None, cmake("0.3.0"), NOTES)[0])
        self.assertIn("head", check(["release: breaking"], cmake("0.2.0"), "project(Other)", NOTES)[0])

    def test_breaking_fails_without_upgrade_notes(self):
        template = ("## What changes\n\n## Upgrading\n\n<!--\nOnly for breaking changes.\n-->\n\n"
                    "## Release label\n")
        for body in (None, "", "## What changes\n\nA change.\n", template):
            problems = check(["release: breaking"], cmake("0.2.0"), cmake("0.3.0"), body)
            self.assertEqual(len(problems), 1, repr(body))
            self.assertIn("Upgrading", problems[0])

    def test_breaking_reports_the_version_and_the_notes_together(self):
        self.assertEqual(len(check(["release: breaking"], cmake("0.2.0"), cmake("0.2.0"), "")), 2)

    def test_other_labels_need_no_upgrade_notes(self):
        self.assertEqual(check(["release: feature"], body=""), [])

    def test_reads_the_upgrading_section(self):
        self.assertEqual(upgrading_notes(NOTES), "Rename `old()` to `new()`.")
        self.assertEqual(upgrading_notes(NOTES.replace("\n", "\r\n")), "Rename `old()` to `new()`.")
        self.assertEqual(upgrading_notes("## Upgrading\n\nLast section."), "Last section.")
        self.assertEqual(upgrading_notes("### upgrading ###\nSteps.\n## Next\n"), "Steps.")
        self.assertEqual(upgrading_notes("## Upgrading games\n\nSteps."), "")

    def test_raises_line(self):
        self.assertTrue(raises_line((0, 2, 5), (0, 3, 0)))
        self.assertTrue(raises_line((0, 2, 0), (1, 0, 0)))
        self.assertFalse(raises_line((0, 2, 0), (0, 2, 9)))
        self.assertFalse(raises_line((1, 2, 0), (1, 3, 0)))
        self.assertTrue(raises_line((1, 2, 0), (2, 0, 0)))


if __name__ == "__main__":
    unittest.main()
