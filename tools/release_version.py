#!/usr/bin/env python3
"""Works out the engine version a merge releases (docs/release-plan.md, section 2).

    python3 tools/release_version.py --label "release: fix" [--label ...]

prints the version, such as 0.3.0-beta.2, or nothing when every label is `release: none`, which
releases nothing. A beta holds every merge since the last release, so the release workflow passes
each one's label, and the strongest counts. It reads:

- the version line in CMakeLists.txt, such as 0.3.0: the next stable release is in 0.3;
- the repository's engine-v* tags, from `git tag`, or from --tags for a test;
- the merged pull requests' release labels.

    python3 tools/release_version.py --promote engine-v0.3.0-beta.4

is for the Promote workflow: it prints, as name=value lines for $GITHUB_OUTPUT, the stable version
the beta becomes (stable=0.3.0), the newest stable before it, whose notes the new ones follow
(previous=engine-v0.2.3, or empty), and the betas that promoting deletes
(betas=engine-v0.3.0-beta.1 ...): that number's, and any left of a number already stable, as when a
beta was still building while its number was promoted. It fails when the stable is already tagged.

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


def strongest_label(labels):
    """The label that counts among several merges': breaking, then feature, then fix, then none."""
    for label in labels:
        if label not in ALL_LABELS:
            raise VersionError(f"'{label}' isn't a release label; one of: {', '.join(ALL_LABELS)}")
    for label in ALL_LABELS:
        if label in labels:
            return label
    raise VersionError("No release label was given")


def promotion(beta_tag, tags):
    """What promoting beta_tag makes: (stable version, previous stable tag or None, betas to delete)."""
    parsed = parse_tag(beta_tag)
    if parsed is None or parsed[3] is None:
        raise VersionError(f"'{beta_tag}' isn't a beta tag, such as {TAG_PREFIX}0.3.0-beta.4")
    if beta_tag not in tags:
        raise VersionError(f"There is no tag '{beta_tag}'")
    stable = parsed[:3]
    versions = [version for version in (parse_tag(tag) for tag in tags) if version is not None]
    if (*stable, None) in versions:
        raise VersionError(f"{TAG_PREFIX}{format_version(*stable)} is already released")
    earlier = [version[:3] for version in versions if version[3] is None and version[:3] < stable]
    previous = TAG_PREFIX + format_version(*max(earlier)) if earlier else None
    # Betas of a number that isn't stable yet stay, such as a fix being prepared for an older line.
    done = {version[:3] for version in versions if version[3] is None} | {stable}
    betas = sorted(version for version in versions if version[3] is not None and version[:3] in done)
    return format_version(*stable), previous, [TAG_PREFIX + format_version(*beta) for beta in betas]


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
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--label", action="append",
                        help="a merged pull request's release label; repeat it for each merge")
    action.add_argument("--promote", metavar="BETA_TAG", help="a beta tag to promote to stable")
    parser.add_argument("--root", default=".", help="the repository (default: .)")
    parser.add_argument("--tags", nargs="*", help="the tags to use instead of the repository's")
    arguments = parser.parse_args(argv)

    root = Path(arguments.root)
    try:
        tags = arguments.tags if arguments.tags is not None else _git_tags(root)
        if arguments.promote:
            stable, previous, betas = promotion(arguments.promote, tags)
            print(f"stable={stable}\nprevious={previous or ''}\nbetas={' '.join(betas)}")
            return 0
        line = cmake_line((root / "CMakeLists.txt").read_text(encoding="utf-8"))
        version = next_version(line, tags, strongest_label(arguments.label))
    except (OSError, VersionError) as error:
        print(f"error: {error}", file=sys.stderr)
        return 1
    if version is not None:
        print(version)
    return 0


if __name__ == "__main__":
    sys.exit(main())
