#!/usr/bin/env python3
"""Tests full_checks.py: python3 tools/test_full_checks.py"""

import unittest

import full_checks

COMMIT = "a" * 40


def run(**changes):
    values = {
        "head_sha": COMMIT,
        "event": "schedule",
        "status": "completed",
        "conclusion": "success",
        "created_at": "2026-12-24T07:41:00Z",
        "html_url": "night",
    }
    values.update(changes)
    return values


class PassedRun(unittest.TestCase):
    def test_none(self):
        self.assertIsNone(full_checks.passed_run([], COMMIT))

    def test_night_and_by_hand_count(self):
        self.assertEqual(full_checks.passed_run([run()], COMMIT), "night")
        by_hand = run(event="workflow_dispatch", html_url="hand")
        self.assertEqual(full_checks.passed_run([by_hand], COMMIT), "hand")

    def test_newest(self):
        later = run(created_at="2026-12-25T07:41:00Z", html_url="later")
        self.assertEqual(full_checks.passed_run([later, run()], COMMIT), "later")

    def test_shorter_checks_dont_count(self):
        for event in ("push", "pull_request"):
            self.assertIsNone(full_checks.passed_run([run(event=event)], COMMIT))

    def test_only_a_pass_of_this_commit_counts(self):
        for changes in (
            {"conclusion": "failure"},
            {"conclusion": "cancelled"},
            {"status": "in_progress", "conclusion": None},
            {"head_sha": "b" * 40},
        ):
            self.assertIsNone(full_checks.passed_run([run(**changes)], COMMIT))

    def test_needs_a_whole_commit(self):
        for arguments in ([], ["abc"], ["main"], [COMMIT, COMMIT]):
            self.assertEqual(full_checks.main(arguments), 2)


if __name__ == "__main__":
    unittest.main()
