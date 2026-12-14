#!/usr/bin/env python3
"""Works out the engine version a merge releases (docs/release-plan.md, section 2).

    python3 tools/release_version.py --label "release: fix"

prints the version, such as 0.3.0-beta.2, or nothing for `release: none`, which releases nothing.
It reads:

- the version line in CMakeLists.txt, such as 0.3.0: the next stable release is in 0.3;
- the repository's engine-v* tags, from `git tag`, or from --tags for a test;
- the pull request's release label.

The next stable number is the line's own until it is released, then one patch past the newest
stable in the line: with engine-v0.3.2 tagged, it is 0.3.3. The beta is one past the newest beta of
that number. A breaking change raises the line in CMakeLists.txt itself (the Release label check
makes sure it does), so features, fixes and breaking changes all number the same way here.

From 1.0, a feature raises the minor version rather than the patch. That needs the line to work
differently, so until this tool learns it, it refuses a line of 1.0 or later.
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

TAG_PREFIX = "engine-v"
RELEASING_LABELS = ("release: breaking", "release: feature", "release: fix")
ALL_LABELS = RELEASING_LABELS + ("release: none",)

_PROJECT_VERSION = re.compile(r"^\s*project\s*\(\s*DreamEngine\s+VERSION\s+(\d+)\.(\d+)\.(\d+)", re.M)
_TAG = re.compile(r"^" + re.escape(TAG_PREFIX) + r"(\d+)\.(\d+)\.(\d+)(?:-beta\.(\d+))?$")


class VersionError(Exception):
    pass


def cmake_line(text):
    """The version line from the text of CMakeLists.txt, as (major, minor, patch)."""
    match = _PROJECT_VERSION.search(text)
    if not match:
        raise VersionError("CMakeLists.txt has no `project(DreamEngine VERSION x.y.z ...)` line")
    return tuple(int(part) for part in match.groups())


def parse_tag(tag):
    """(major, minor, patch, beta) for an engine tag, beta None for a stable; None for others."""
    match = _TAG.match(tag.strip())
    if not match:
        return None
    major, minor, patch, beta = match.groups()
    return int(major), int(minor), int(patch), (int(beta) if beta is not None else None)


def format_version(major, minor, patch, beta=None):
    text = f"{major}.{minor}.{patch}"
    return f"{text}-beta.{beta}" if beta is not None else text


def next_version(line, tags, label):
    """The version a merge with `label` releases, as text, or None when it releases nothing.

    line: (major, minor, patch) from CMakeLists.txt. tags: the repository's tag names; those that
    aren't engine-v tags are ignored.
    """
    if label not in ALL_LABELS:
        raise VersionError(f"'{label}' isn't a release label; one of: {', '.join(ALL_LABELS)}")
    if label == "release: none":
        return None
    major, minor, line_patch = line
    if major >= 1:
        raise VersionError(f"The line is {format_version(*line)}: from 1.0 a feature raises the "
                           "minor version, which this tool doesn't do yet (docs/release-plan.md)")

    parsed = [version for version in (parse_tag(tag) for tag in tags) if version is not None]
    in_line = [version for version in parsed if version[:2] == (major, minor)]
    stables = [version[2] for version in in_line if version[3] is None]
    patch = max(line_patch, max(stables) + 1) if stables else line_patch
    betas = [version[3] for version in in_line if version[2] == patch and version[3] is not None]
    return format_version(major, minor, patch, max(betas, default=0) + 1)


def _git_tags(root):
    result = subprocess.run(["git", "-C", str(root), "tag", "--list", f"{TAG_PREFIX}*"],
                            capture_output=True, text=True)
    if result.returncode != 0:
        raise VersionError(f"git tag failed: {result.stderr.strip()}")
    return result.stdout.split()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--label", required=True, help="the merged pull request's release label")
    parser.add_argument("--root", default=".", help="the repository (default: .)")
    parser.add_argument("--tags", nargs="*", help="the tags to use instead of the repository's")
    arguments = parser.parse_args(argv)

    root = Path(arguments.root)
    try:
        line = cmake_line((root / "CMakeLists.txt").read_text(encoding="utf-8"))
        tags = arguments.tags if arguments.tags is not None else _git_tags(root)
        version = next_version(line, tags, arguments.label)
    except (OSError, VersionError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if version is not None:
        print(version)
    return 0


if __name__ == "__main__":
    sys.exit(main())
