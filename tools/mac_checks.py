#!/usr/bin/env python3
"""Runs the samples' checks on a Mac, each comparing its picture with its reference (ADR 0124).

Usage: python3 tools/mac_checks.py [--build build/macos-debug] [--out mac-checks]
                                   [--backend metal] [--timeout 180] [names...]

Each check, such as samples/cube/dream_cube_metal_check, is a program that draws a fixed view in a
hidden window, saves frame 60 and compares it with its reference picture in tests/reference, then
ends by itself; it fails when the pictures differ by more than its [screenshot] settings allow. A
check without a picture, such as the physics demo's scripted run, is judged by its run alone. A
Mac's window is the size the check asks for, so, unlike a phone's, its picture is compared with the
reference itself.

Writes <out>/<check>.log and, when the check saved one, <out>/<check>.png for each check, and
<out>/summary.md. Exits with status 1 if a check failed, crashed, timed out, logged an error, or
took a picture it didn't match. Names, such as `lights` or `cube`, limit the run to those
samples. With MTL_DEBUG_LAYER=1 in the environment, Metal's validation checks every call.
"""

import argparse
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

CHECK = re.compile(r"^dream_(?P<sample>\w+)_(?P<backend>metal|vulkan)_check$")
CAPTURE = re.compile(r"capture is in '([^']+)'|Screenshot saved to '([^']+)'")
MATCHED = re.compile(r"Screenshot matches '[^']+': (.*)")
DIFFERS = re.compile(r"Screenshot differs from '[^']+': (.*?)(?:\. The capture is in|$)")
PROBLEM = re.compile(r"\[(ERROR|FATAL)\]")


def find_checks(build: Path, backend: str, names: list[str]) -> list[tuple[str, Path]]:
    checks = []
    for folder in sorted(build.glob(f"samples/*/dream_*_{backend}_check")):
        match = CHECK.match(folder.name)
        program = folder / folder.name
        if match is None or not program.is_file():
            continue
        if names and match["sample"] not in names:
            continue
        checks.append((match["sample"], program))
    return checks


def run_check(program: Path, out: Path, name: str, timeout: int) -> dict:
    result = {"name": name, "status": "passed", "seconds": 0.0, "detail": "", "problems": []}
    start = time.monotonic()
    try:
        # From its own folder, where its assets and its saved picture are.
        finished = subprocess.run([str(program.resolve())], cwd=program.parent, capture_output=True,
                                  text=True, errors="replace", timeout=timeout)
        log = finished.stdout + finished.stderr
        if finished.returncode != 0:
            result["status"] = "crashed" if finished.returncode < 0 else "failed"
    except subprocess.TimeoutExpired as expired:
        output = expired.stdout or b""
        log = output.decode(errors="replace") if isinstance(output, bytes) else output
        result["status"] = "timed out"
    result["seconds"] = time.monotonic() - start
    (out / f"{name}.log").write_text(log)

    result["problems"] = [line.strip() for line in log.splitlines() if PROBLEM.search(line)]
    if result["problems"] and result["status"] == "passed":
        result["status"] = "failed"
    if matched := MATCHED.search(log):
        result["detail"] = matched[1]
    elif differs := DIFFERS.search(log):
        result["detail"] = differs[1]
    if "Screenshot" not in log:
        # A check with no [screenshot], such as the physics demo's, is judged by its run alone.
        result["detail"] = result["detail"] or "no picture taken"
    elif not MATCHED.search(log):
        # A picture taken and never matched is a failure, however the program ended.
        if result["status"] == "passed":
            result["status"] = "failed"
        result["detail"] = result["detail"] or "no picture compared"
    capture = CAPTURE.search(log)
    saved = [program.parent / (capture[1] or capture[2])] if capture else []
    if "Screenshot" in log:
        # A picture that matched isn't named. A run that took none may leave an earlier run's.
        saved += sorted(program.parent.glob("*_screenshot.png"))
    for picture in saved:
        if picture.is_file():
            shutil.copyfile(picture, out / f"{name}.png")
            break
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", type=Path, default=Path("build/macos-debug"))
    parser.add_argument("--out", type=Path, default=Path("mac-checks"))
    parser.add_argument("--backend", choices=["metal", "vulkan"], default="metal",
                        help="Whose checks to run: Metal's, or MoltenVK's through Vulkan")
    parser.add_argument("--timeout", type=int, default=180, help="Seconds a check may take")
    parser.add_argument("names", nargs="*", help="Samples to run, such as lights; all by default")
    arguments = parser.parse_args()

    checks = find_checks(arguments.build, arguments.backend, arguments.names)
    if not checks:
        print(f"No {arguments.backend} checks in {arguments.build}: build the engine first.")
        return 1
    arguments.out.mkdir(parents=True, exist_ok=True)

    lines = ["| Check | Result | Seconds | Picture |", "|---|---|---|---|"]
    failed = 0
    for sample, program in checks:
        name = f"{sample}_{arguments.backend}"
        result = run_check(program, arguments.out, name, arguments.timeout)
        if result["status"] != "passed":
            failed += 1
        print(f"{name}: {result['status']}, {result['seconds']:.0f} s, {result['detail']}",
              flush=True)
        for problem in result["problems"][:3]:
            print(f"    {problem}", flush=True)
        lines.append(f"| {name} | {result['status']} | {result['seconds']:.0f} | "
                     f"{result['detail']} |")
    lines.append("")
    lines.append(f"{len(checks) - failed} of {len(checks)} checks passed.")
    summary = "\n".join(lines) + "\n"
    (arguments.out / "summary.md").write_text(summary)
    print(summary)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
