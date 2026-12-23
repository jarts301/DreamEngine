#!/usr/bin/env python3
"""Tests for release_version.py. Run with: python tools/test_release_version.py"""

import contextlib
import io
import tempfile
import unittest
from pathlib import Path

from release_version import (VersionError, cmake_line, main, next_version, parse_tag, promotion,
                             strongest_label)

FIX = "release: fix"


class NextVersionTest(unittest.TestCase):
    def test_first_beta_of_a_new_line(self):
        self.assertEqual(next_version((0, 3, 0), [], FIX), "0.3.0-beta.1")

    def test_betas_count_up(self):
        tags = ["engine-v0.3.0-beta.1", "engine-v0.3.0-beta.2"]
        self.assertEqual(next_version((0, 3, 0), tags, FIX), "0.3.0-beta.3")

    def test_betas_count_from_the_highest_not_how_many(self):
        tags = ["engine-v0.3.0-beta.1", "engine-v0.3.0-beta.7"]
        self.assertEqual(next_version((0, 3, 0), tags, FIX), "0.3.0-beta.8")

    def test_after_a_stable_the_next_patch(self):
        tags = ["engine-v0.3.0-beta.1", "engine-v0.3.0-beta.2", "engine-v0.3.0"]
        self.assertEqual(next_version((0, 3, 0), tags, FIX), "0.3.1-beta.1")

    def test_after_several_stables(self):
        tags = ["engine-v0.3.0", "engine-v0.3.1", "engine-v0.3.2", "engine-v0.3.3-beta.1"]
        self.assertEqual(next_version((0, 3, 0), tags, FIX), "0.3.3-beta.2")

    def test_other_lines_are_ignored(self):
        tags = ["engine-v0.2.0", "engine-v0.2.1-beta.4", "engine-v0.4.0-beta.1"]
        self.assertEqual(next_version((0, 3, 0), tags, FIX), "0.3.0-beta.1")

    def test_a_raised_line_starts_over(self):
        tags = ["engine-v0.3.0", "engine-v0.3.1", "engine-v0.3.2-beta.3"]
        self.assertEqual(next_version((0, 4, 0), tags, "release: breaking"), "0.4.0-beta.1")

    def test_the_lines_own_patch_counts(self):
        self.assertEqual(next_version((0, 3, 2), ["engine-v0.3.0"], FIX), "0.3.2-beta.1")

    def test_tags_that_arent_engine_tags_are_ignored(self):
        tags = ["0.2.0", "v0.3.0", "engine-v0.3.0-rc.1", "engine-v0.3", "game-v0.3.0", "engine-v0.3.0x"]
        self.assertEqual(next_version((0, 3, 0), tags, FIX), "0.3.0-beta.1")

    def test_every_releasing_label_numbers_the_same(self):
        for label in ("release: breaking", "release: feature", "release: fix"):
            self.assertEqual(next_version((0, 3, 0), ["engine-v0.3.0"], label), "0.3.1-beta.1")

    def test_none_releases_nothing(self):
        self.assertIsNone(next_version((0, 3, 0), ["engine-v0.3.0-beta.1"], "release: none"))

    def test_unknown_label_is_refused(self):
        with self.assertRaisesRegex(VersionError, "isn't a release label"):
            next_version((0, 3, 0), [], "bug")

    def test_lines_from_1_0_are_refused(self):
        with self.assertRaisesRegex(VersionError, "from 1.0"):
            next_version((1, 0, 0), [], FIX)


class StrongestLabelTest(unittest.TestCase):
    def test_strongest_wins(self):
        self.assertEqual(strongest_label(["release: none", FIX, "release: feature"]), "release: feature")
        self.assertEqual(strongest_label([FIX, "release: breaking", "release: none"]), "release: breaking")
        self.assertEqual(strongest_label(["release: none", "release: none"]), "release: none")

    def test_refuses_others_and_nothing(self):
        with self.assertRaisesRegex(VersionError, "isn't a release label"):
            strongest_label([FIX, "bug"])
        with self.assertRaisesRegex(VersionError, "No release label"):
            strongest_label([])


class PromotionTest(unittest.TestCase):
    TAGS = ["engine-v0.2.0", "engine-v0.2.1", "engine-v0.3.0-beta.1", "engine-v0.3.0-beta.10",
            "engine-v0.3.0-beta.2", "engine-v0.3.1-beta.1", "0.2.0"]

    def test_promotes_a_beta(self):
        self.assertEqual(promotion("engine-v0.3.0-beta.2", self.TAGS),
                         ("0.3.0", "engine-v0.2.1",
                          ["engine-v0.3.0-beta.1", "engine-v0.3.0-beta.2", "engine-v0.3.0-beta.10"]))

    def test_the_first_stable_has_no_previous(self):
        self.assertEqual(promotion("engine-v0.3.0-beta.1", ["engine-v0.3.0-beta.1"]),
                         ("0.3.0", None, ["engine-v0.3.0-beta.1"]))

    def test_the_previous_is_the_newest_lower_stable(self):
        tags = ["engine-v0.3.0", "engine-v0.3.1-beta.1", "engine-v0.4.0", "engine-v0.2.9"]
        self.assertEqual(promotion("engine-v0.3.1-beta.1", tags)[1], "engine-v0.3.0")

    def test_deletes_betas_left_of_a_number_already_stable(self):
        tags = ["engine-v0.5.2", "engine-v0.5.2-beta.9", "engine-v0.5.3-beta.1", "engine-v0.5.3-beta.2"]
        self.assertEqual(promotion("engine-v0.5.3-beta.2", tags)[2],
                         ["engine-v0.5.2-beta.9", "engine-v0.5.3-beta.1", "engine-v0.5.3-beta.2"])

    def test_keeps_betas_of_other_numbers_not_stable_yet(self):
        tags = ["engine-v0.4.0", "engine-v0.4.1-beta.1", "engine-v0.5.0-beta.1", "engine-v0.6.0-beta.1"]
        self.assertEqual(promotion("engine-v0.5.0-beta.1", tags)[2], ["engine-v0.5.0-beta.1"])

    def test_refuses_what_isnt_a_beta(self):
        for tag in ("engine-v0.3.0", "0.3.0-beta.1", "engine-v0.3.0-rc.1"):
            with self.assertRaisesRegex(VersionError, "isn't a beta tag"):
                promotion(tag, [tag])

    def test_refuses_a_missing_beta(self):
        with self.assertRaisesRegex(VersionError, "There is no tag"):
            promotion("engine-v0.3.0-beta.3", self.TAGS)

    def test_refuses_a_stable_already_released(self):
        with self.assertRaisesRegex(VersionError, "already released"):
            promotion("engine-v0.3.0-beta.1", ["engine-v0.3.0-beta.1", "engine-v0.3.0"])


class ParsingTest(unittest.TestCase):
    def test_cmake_line(self):
        text = "cmake_minimum_required(VERSION 3.25)\n\nproject(DreamEngine VERSION 0.12.3 LANGUAGES CXX)\n"
        self.assertEqual(cmake_line(text), (0, 12, 3))
        with self.assertRaises(VersionError):
            cmake_line("project(Other VERSION 1.0.0)\n")

    def test_parse_tag(self):
        self.assertEqual(parse_tag("engine-v0.3.0"), (0, 3, 0, None))
        self.assertEqual(parse_tag("engine-v0.3.1-beta.12"), (0, 3, 1, 12))
        self.assertIsNone(parse_tag("0.3.0"))
        self.assertIsNone(parse_tag("engine-v0.3.0-beta"))


class CommandTest(unittest.TestCase):
    def run_main(self, *arguments, version="0.3.0"):
        with tempfile.TemporaryDirectory() as directory:
            Path(directory, "CMakeLists.txt").write_text(
                f"project(DreamEngine VERSION {version} LANGUAGES CXX)\n", encoding="utf-8")
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = main(["--root", directory, *arguments])
            return code, out.getvalue(), err.getvalue()

    def test_prints_the_version(self):
        self.assertEqual(self.run_main("--label", FIX, "--tags", "engine-v0.3.0-beta.1"),
                         (0, "0.3.0-beta.2\n", ""))

    def test_prints_nothing_for_none(self):
        self.assertEqual(self.run_main("--label", "release: none", "--tags"), (0, "", ""))

    def test_several_labels_take_the_strongest(self):
        self.assertEqual(self.run_main("--label", "release: none", "--label", FIX, "--tags"),
                         (0, "0.3.0-beta.1\n", ""))

    def test_prints_a_promotion(self):
        self.assertEqual(self.run_main("--promote", "engine-v0.3.0-beta.1", "--tags",
                                       "engine-v0.3.0-beta.1", "engine-v0.2.0"),
                         (0, "stable=0.3.0\nprevious=engine-v0.2.0\nbetas=engine-v0.3.0-beta.1\n", ""))

    def test_fails_on_a_bad_label(self):
        code, out, err = self.run_main("--label", "fix", "--tags")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("isn't a release label", err)


if __name__ == "__main__":
    unittest.main()
