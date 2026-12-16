#!/usr/bin/env python3
"""The Release label check (docs/release-plan.md, section 2).

A pull request into main or a release branch carries exactly one of the four release labels, which
say what kind of version its merge makes. A `release: breaking` pull request must also raise the
version line in CMakeLists.txt: the minor version while the engine is 0.x, the major from 1.0; and
say in its description's "Upgrading" section what games must change.

In CI it reads the pull request from GitHub's event file:

    python3 tools/check_release_label.py --event "$GITHUB_EVENT_PATH"

It reads the head's CMakeLists.txt from the working tree and the base's with `git show`, so the
base commit must have been fetched.
"""

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

LABELS = ("release: breaking", "release: feature", "release: fix", "release: none")

_COMMENT = re.compile(r"<!--.*?-->", re.S)
_HEADING = re.compile(r"^#{1,6}\s+(.*?)\s*#*\s*$", re.M)

_PROJECT_VERSION = re.compile(r"^\s*project\s*\(\s*DreamEngine\s+VERSION\s+(\d+)\.(\d+)\.(\d+)", re.M)


def cmake_version(text):
    """The engine's version from the text of CMakeLists.txt, as (major, minor, patch), or None."""
    match = _PROJECT_VERSION.search(text)
    return tuple(int(part) for part in match.groups()) if match else None


def upgrading_notes(body):
    """The text of the description's "Upgrading" section, without comments; empty without one."""
    text = _COMMENT.sub("", (body or "").replace("\r\n", "\n"))
    headings = list(_HEADING.finditer(text))
    for index, heading in enumerate(headings):
        if heading.group(1).strip().lower() == "upgrading":
            end = headings[index + 1].start() if index + 1 < len(headings) else len(text)
            return text[heading.end():end].strip()
    return ""


def raises_line(base, head):
    """Whether head starts a new line after base: a new minor while 0.x, a new major from 1.0."""
    if head[0] != base[0]:
        return head[0] > base[0]
    return base[0] == 0 and head[1] > base[1]


def check(labels, base_cmake=None, head_cmake=None, body=None):
    """The problems with a pull request's labels; empty when it passes.

    labels: the names of the pull request's labels. base_cmake and head_cmake: the text of
    CMakeLists.txt at the pull request's base and head, and body its description, read only for
    `release: breaking`.
    """
    chosen = [label for label in labels if label in LABELS]
    if not chosen:
        return ["The pull request has no release label. Add one of: " + ", ".join(f"'{l}'" for l in LABELS)
                + " (docs/release-plan.md, section 2)."]
    if len(chosen) > 1:
        return ["The pull request has more than one release label: " + ", ".join(f"'{l}'" for l in chosen)
                + ". Keep one."]
    if chosen[0] != "release: breaking":
        return []

    problems = []
    base = cmake_version(base_cmake or "")
    head = cmake_version(head_cmake or "")
    if base is None or head is None:
        side = "base" if base is None else "head"
        problems.append(f"Couldn't read the engine's version from CMakeLists.txt at the pull request's {side}.")
    elif not raises_line(base, head):
        wanted = f"{base[0]}.{base[1] + 1}.0" if base[0] == 0 else f"{base[0] + 1}.0.0"
        problems.append(f"A 'release: breaking' pull request raises the version line in CMakeLists.txt, "
                        f"here from {'.'.join(map(str, base))} to {wanted} (and vcpkg.json with it); "
                        f"it is {'.'.join(map(str, head))}.")
    if not upgrading_notes(body):
        problems.append("A 'release: breaking' pull request says what games must change in its description's "
                        "'## Upgrading' section, which is empty or missing (docs/release-plan.md, section 2).")
    return problems


def _base_cmake(sha):
    result = subprocess.run(["git", "show", f"{sha}:CMakeLists.txt"], capture_output=True, text=True)
    return result.stdout if result.returncode == 0 else None


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--event", required=True, help="GitHub's pull_request event file")
    parser.add_argument("--root", default=".", help="the repository's working tree (default: .)")
    arguments = parser.parse_args(argv)

    event = json.loads(Path(arguments.event).read_text(encoding="utf-8"))
    pull_request = event["pull_request"]
    labels = [label["name"] for label in pull_request.get("labels", [])]

    base_cmake = head_cmake = None
    if "release: breaking" in labels:
        head_cmake = (Path(arguments.root) / "CMakeLists.txt").read_text(encoding="utf-8")
        base_cmake = _base_cmake(pull_request["base"]["sha"])

    problems = check(labels, base_cmake, head_cmake, pull_request.get("body"))
    for problem in problems:
        print(f"::error::{problem}")
    if not problems:
        kind = next(label for label in labels if label in LABELS)
        print(f"Release label: '{kind}'.")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
