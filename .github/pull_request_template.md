<!-- The title is the squash commit's subject and the release notes' line: a plain sentence saying what changes. -->

## What changes

<!--
New art (models, textures, images, icons, sounds, music, fonts)? Say who made it: AI may not (ADR
0137). List any new [PLACEHOLDER] text for players, and any art still missing.
-->

## Checked

<!--
CI builds and tests Windows, Android and the servers. A change to Apple code, the renderer, the
graphics modules or headers every platform builds is checked on a Mac by hand (ADR 0124): the
macos-debug workflow, tools/mac_checks.py on Metal and with --backend vulkan, and
tools/iphone_checks.py --simulator. Say which ran.
-->

## Upgrading

<!--
Only for `release: breaking`, where the Release label check requires it: what a game must change to
build and run on this version, step by step, with the old and new code or settings. Games read it
from the release notes' link to this pull request. Leave it empty for every other label.
-->

## Release label

<!--
Add exactly one of these labels; the "Release label" check fails until it has one.
- release: breaking  can break games: an interface, a CMake function, dream.toml or an asset format.
                     Also raise the version line in CMakeLists.txt and vcpkg.json (0.3.0 -> 0.4.0 while 0.x).
- release: feature   a feature that breaks nothing.
- release: fix       a fix.
- release: none      nothing a game gets: docs, CI, tests, samples, the roadmap. Makes no release.
See docs/release-plan.md, section 2.
-->
