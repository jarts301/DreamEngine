#!/usr/bin/env python3
"""Finds a run of ci.yml's full checks that passed on a commit (ADR 0153).

    python3 tools/full_checks.py <commit>

Prints the address of the newest one, or nothing when the commit hasn't passed them. The full checks
are the runs every night and those started by hand; a pull request's or a merge's leave some
programs out. A night's run that skips its builds, since the commit had passed already, counts too.
Needs `gh`, with GH_TOKEN, and GITHUB_REPOSITORY. Fails when GitHub can't be asked, so that not
knowing is never taken for a pass.
"""

import json
import os
import re
import subprocess
import sys

FULL_EVENTS = ("schedule", "workflow_dispatch")


def passed_run(runs, commit):
    """The address of the newest full run in `runs` that passed on `commit`, or None."""
    passed = [
        run
        for run in runs
        if run["head_sha"] == commit
        and run["event"] in FULL_EVENTS
        and run["status"] == "completed"
        and run["conclusion"] == "success"
    ]
    if not passed:
        return None
    return max(passed, key=lambda run: run["created_at"])["html_url"]


def main(arguments):
    if len(arguments) != 1 or not re.fullmatch(r"[0-9a-f]{40}", arguments[0]):
        print("Usage: full_checks.py <commit, in full>", file=sys.stderr)
        return 2
    commit = arguments[0]
    runs = []
    # Each kind on its own, so that a commit's other runs can't push these off the page.
    for event in FULL_EVENTS:
        answer = subprocess.run(
            [
                "gh",
                "api",
                f"repos/{os.environ['GITHUB_REPOSITORY']}/actions/workflows/ci.yml/runs"
                f"?head_sha={commit}&event={event}&status=success&per_page=100",
            ],
            stdout=subprocess.PIPE,
            check=False,
        )
        if answer.returncode != 0:
            print("GitHub couldn't be asked about the full checks.", file=sys.stderr)
            return 1
        runs += json.loads(answer.stdout)["workflow_runs"]
    found = passed_run(runs, commit)
    if found:
        print(found)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
