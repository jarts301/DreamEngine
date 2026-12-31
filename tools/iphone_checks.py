#!/usr/bin/env python3
"""Runs the samples' checks on an iPhone: compares the Metal and Vulkan checks' pictures (ADR 0092),
and reads the online checks' logs (ADR 0126).

Usage: python3 tools/iphone_checks.py --device <udid> [--build build/ios-arm64-debug]
                                      [--out iphone-checks] [--bundle-id <id>] [names...]
       python3 tools/iphone_checks.py --simulator <udid> [--build build/ios-simulator-debug] ...

With --simulator, the checks run in a booted Simulator, whose GPU is the Mac's, through simctl
(ADR 0124); its build needs no provisioning profile, since the Simulator takes apps signed ad hoc.

The build folder must be configured with DREAM_IOS_TEST_APPLICATION_ID set to the bundle identifier
its provisioning profile names, given here as --bundle-id, and its *_check_package targets built:
each check is then installed over the one before, run to its end, and its capture copied into
--out. A phone's screen is never the size of the references in tests/reference, so each sample's
Metal picture is compared with its MoltenVK one, as Android's pictures are compared across
backends on the same phone. Names, such as `lights` or `cube`, limit the run to those samples.

Each check runs --runs times, 2 by default, and each run's start time is read from the line the
runtime logs with the first frame. Metal keeps compiled shaders in the app's data, which every
check shares through the one bundle identifier, so a first run is only cold with --fresh, which
uninstalls the app before each check and so deletes its saved data on the phone.

A sample's other checks, such as arcade_duo's matches over ENet, a server and the relay in one
program, are listed in its device_checks.tsv in the build, with the regular expression its log must
have, as its tests have on a computer. Each runs once, and passes when its log has it.

Writes <out>/<check>.log and <out>/<check>.png for each check, <out>/<check>.crash.txt for one that
crashed, and <out>/summary.md. Needs Xcode's devicectl, and Pillow for the comparison. Exits with
status 1 if a check crashed, timed out, logged an error or took a picture that couldn't be copied, a
sample's two pictures differ by more than the screenshot checks allow, or an online check's log
lacks what it must have.
"""

import argparse
import re
import subprocess
import sys
import time
from pathlib import Path

# As runtime/src/screenshot.cpp: a pixel differs when a channel is off by more than TOLERANCE, and
# a picture matches when no more than MAX_DIFFERING of its pixels do.
TOLERANCE = 24
MAX_DIFFERING = 0.01

# Seconds between runs of one check.
PAUSE = 3

CHECK = re.compile(r"^dream_(?P<sample>\w+)_(?P<backend>metal|vulkan)_check_package$")
CAPTURE = re.compile(r"capture is in '([^']+)'|Screenshot saved to '([^']+)'")
PROBLEM = re.compile(r"\[(ERROR|FATAL)\]")
START = re.compile(r"Started in (\d+) ms")
CRASH_REPORT = re.compile(r"Crash report: \S.*?(crash_reports/[^/\s]+\.txt)")


def run(command, timeout=None):
    return subprocess.run(command, capture_output=True, text=True, timeout=timeout)


def find_checks(build: Path, names: list[str]) -> list[tuple[str, str, Path]]:
    checks = []
    for package in sorted(build.glob("samples/*/dream_*_check_package")):
        match = CHECK.match(package.name)
        apps = list(package.glob("*.app"))
        if match is None or not apps:
            continue
        if names and match["sample"] not in names:
            continue
        checks.append((match["sample"], match["backend"], apps[0]))
    return checks


def find_device_checks(build: Path, names: list[str]) -> list[tuple[str, str, Path]]:
    """The checks device_checks.tsv lists, built: each one's target, what its log must have, and
    its app. Names are samples, such as arcade_duo, or checks, such as relay."""
    checks = []
    for listing in sorted(build.glob("samples/*/device_checks.tsv")):
        sample = listing.parent.name
        for line in listing.read_text().splitlines():
            if not line.strip():
                continue
            target, _, expected = line.partition("\t")
            short = target.removeprefix(f"dream_{sample}_").removesuffix("_check")
            if names and sample not in names and short not in names:
                continue
            apps = list((listing.parent / f"{target}_package").glob("*.app"))
            if apps:
                checks.append((target, expected, apps[0]))
    return checks


class Target:
    """Where checks run: an iPhone through devicectl, or a Simulator through simctl."""

    def __init__(self, device: str, simulator: bool):
        self.device = device
        self.simulator = simulator

    def uninstall(self, bundle_id: str):
        if self.simulator:
            return run(["xcrun", "simctl", "uninstall", self.device, bundle_id])
        return run(["xcrun", "devicectl", "device", "uninstall", "app", "--device", self.device,
                    bundle_id])

    def install(self, app: Path):
        if self.simulator:
            return run(["xcrun", "simctl", "install", self.device, str(app)])
        return run(["xcrun", "devicectl", "device", "install", "app", "--device", self.device,
                    str(app)])

    def launch_command(self, bundle_id: str) -> list[str]:
        if self.simulator:
            return ["xcrun", "simctl", "launch", "--console-pty", "--terminate-running-process",
                    self.device, bundle_id]
        return ["xcrun", "devicectl", "device", "process", "launch", "--device", self.device,
                "--console", "--terminate-existing", bundle_id]

    def copy_from_data(self, bundle_id: str, source: str, destination: Path) -> bool:
        if self.simulator:
            container = run(["xcrun", "simctl", "get_app_container", self.device, bundle_id,
                             "data"])
            path = Path(container.stdout.strip()) / "Library/Application Support" / source
            if container.returncode != 0 or not path.is_file():
                return False
            destination.write_bytes(path.read_bytes())
            return True
        copied = run(["xcrun", "devicectl", "device", "copy", "from", "--device", self.device,
                      "--domain-type", "appDataContainer", "--domain-identifier", bundle_id,
                      "--source", f"Library/Application Support/{source}",
                      "--destination", str(destination)])
        return copied.returncode == 0


def launch(target: Target, bundle_id: str, timeout: int) -> tuple[str, bool]:
    """Runs the installed app to its end: its output, and whether it timed out."""
    try:
        launched = run(target.launch_command(bundle_id), timeout=timeout)
        return launched.stdout + launched.stderr, False
    except subprocess.TimeoutExpired as expired:
        output = expired.stdout or ""
        return (output.decode(errors="replace") if isinstance(output, bytes) else output), True


def run_check(target: Target, bundle_id: str, app: Path, out: Path, name: str, timeout: int,
              runs: int, fresh: bool) -> dict:
    result = {"name": name, "status": "ran", "seconds": 0.0, "capture": None, "problems": [],
              "starts": []}
    if fresh:
        # Takes Metal's shader cache away with the app's data, for a first start.
        target.uninstall(bundle_id)
    installed = target.install(app)
    if installed.returncode != 0:
        result["status"] = "not installed"
        result["problems"] = installed.stderr.strip().splitlines()[-1:]
        return result
    log = ""
    for attempt in range(runs):
        if attempt > 0:
            # Launched at once, a run overlaps the last one's ending, and starts slower.
            time.sleep(PAUSE)
        start = time.monotonic()
        output, timed_out = launch(target, bundle_id, timeout)
        if attempt == 0:
            log = output
            result["seconds"] = time.monotonic() - start
            if timed_out:
                result["status"] = "timed out"
        started = START.search(output)
        result["starts"].append(int(started[1]) if started else None)
    (out / f"{name}.log").write_text(log)

    # A phone's picture never matches a reference's size, which the log reports as an error.
    result["problems"] = [line.strip() for line in log.splitlines()
                          if PROBLEM.search(line) and "sizes differ" not in line]
    if "crashed" in log:
        result["status"] = "crashed"
        # Kept in the app's data, which the next check's install replaces: copied out first.
        report = CRASH_REPORT.search(log)
        if report is not None:
            target.copy_from_data(bundle_id, report[1], out / f"{name}.crash.txt")
    for match in CAPTURE.finditer(log):
        source = match[1] or match[2]
        destination = out / f"{name}.png"
        if target.copy_from_data(bundle_id, source, destination):
            result["capture"] = destination
        elif result["status"] == "ran":
            result["status"] = "no picture"
        break
    return result


def run_device_check(target: Target, bundle_id: str, app: Path, out: Path, name: str,
                     expected: str, timeout: int) -> dict:
    """Runs a check once: passed when its log has `expected`, as its test does on a computer."""
    result = {"name": name, "status": "ran", "seconds": 0.0}
    installed = target.install(app)
    if installed.returncode != 0:
        result["status"] = "not installed"
        return result
    start = time.monotonic()
    log, timed_out = launch(target, bundle_id, timeout)
    result["seconds"] = time.monotonic() - start
    (out / f"{name}.log").write_text(log)
    if timed_out:
        result["status"] = "timed out"
    elif "crashed" in log:
        result["status"] = "crashed"
        report = CRASH_REPORT.search(log)
        if report is not None:
            target.copy_from_data(bundle_id, report[1], out / f"{name}.crash.txt")
    else:
        result["status"] = "passed" if re.search(expected, log) else "failed"
    return result


def compare(first: Path, second: Path) -> tuple[float, int]:
    """The share of pixels off by more than TOLERANCE in a channel, and the largest difference."""
    from PIL import Image, ImageChops

    a = Image.open(first).convert("RGB")
    b = Image.open(second).convert("RGB")
    if a.size != b.size:
        return 1.0, 255
    difference = ImageChops.difference(a, b)
    largest = max(high for _, high in difference.getextrema())
    channels = difference.split()
    over = [channel.point(lambda value: 255 if value > TOLERANCE else 0) for channel in channels]
    mask = ImageChops.lighter(ImageChops.lighter(over[0], over[1]), over[2])
    differing = mask.histogram()[255]
    return differing / (a.size[0] * a.size[1]), largest


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    where = parser.add_mutually_exclusive_group(required=True)
    where.add_argument("--device", help="The iPhone's UDID, from devicectl")
    where.add_argument("--simulator", help="A booted Simulator's UDID, from simctl, or 'booted'")
    parser.add_argument("--build", type=Path, default=None,
                        help="build/ios-arm64-debug, or build/ios-simulator-debug with --simulator")
    parser.add_argument("--out", type=Path, default=Path("iphone-checks"))
    parser.add_argument("--bundle-id", default="org.dreamengine.toppler")
    parser.add_argument("--timeout", type=int, default=180, help="Seconds a check may take")
    parser.add_argument("--runs", type=int, default=2,
                        help="Times each check runs, for its start times; the first is compared")
    parser.add_argument("--fresh", action="store_true",
                        help="Uninstall the app before each check, so its first start is with "
                             "Metal's cache empty. Deletes the app's saved data on the phone")
    parser.add_argument("names", nargs="*", help="Samples to run, such as lights; all by default")
    arguments = parser.parse_args()
    target = Target(arguments.simulator or arguments.device, arguments.simulator is not None)
    if arguments.build is None:
        arguments.build = Path("build/ios-simulator-debug" if target.simulator
                               else "build/ios-arm64-debug")

    checks = find_checks(arguments.build, arguments.names)
    device_checks = find_device_checks(arguments.build, arguments.names)
    if not checks and not device_checks:
        print(f"No check packages in {arguments.build}: build the *_check_package targets.")
        return 1
    arguments.out.mkdir(parents=True, exist_ok=True)

    results = {}
    for sample, backend, app in checks:
        name = f"{sample}_{backend}"
        result = run_check(target, arguments.bundle_id, app, arguments.out, name,
                           arguments.timeout, max(arguments.runs, 1), arguments.fresh)
        results[(sample, backend)] = result
        picture = "picture" if result["capture"] else "no picture"
        starts = ", ".join("—" if ms is None else f"{ms} ms" for ms in result["starts"])
        print(f"{name}: {result['status']}, {result['seconds']:.0f} s, {picture}, "
              f"{len(result['problems'])} problems, started in {starts}", flush=True)

    failed = False
    lines = ["| Sample | Metal | MoltenVK | Pictures | Metal starts | MoltenVK starts |",
             "|---|---|---|---|---|---|"]
    for sample in sorted({sample for sample, _ in results}):
        cells = []
        for backend in ("metal", "vulkan"):
            result = results.get((sample, backend))
            if result is None:
                cells.append("not built")
                continue
            bad = result["status"] != "ran" or result["problems"]
            failed |= bool(bad)
            cells.append(result["status"] if not result["problems"]
                         else f"{result['status']}, {len(result['problems'])} errors")
        metal = results.get((sample, "metal"), {}).get("capture")
        vulkan = results.get((sample, "vulkan"), {}).get("capture")
        if metal and vulkan:
            share, largest = compare(metal, vulkan)
            verdict = "match" if share <= MAX_DIFFERING else "differ"
            failed |= verdict == "differ"
            cells.append(f"{verdict}: {share:.3%} off by more than {TOLERANCE} "
                         f"(largest {largest})")
        else:
            cells.append("—")
        for backend in ("metal", "vulkan"):
            starts = results.get((sample, backend), {}).get("starts", [])
            cells.append(", ".join("—" if ms is None else f"{ms} ms" for ms in starts) or "—")
        lines.append(f"| {sample} | " + " | ".join(cells) + " |")
    if not checks:
        lines = []

    device_results = []
    for target_name, expected, app in device_checks:
        result = run_device_check(target, arguments.bundle_id, app, arguments.out,
                                  target_name.removeprefix("dream_"), expected, arguments.timeout)
        device_results.append(result)
        failed |= result["status"] != "passed"
        print(f"{result['name']}: {result['status']}, {result['seconds']:.0f} s", flush=True)
    if device_results:
        lines += ["", "| Check | Result | Seconds |", "|---|---|---|"]
        lines += [f"| {result['name']} | {result['status']} | {result['seconds']:.0f} |"
                  for result in device_results]
    summary = "\n".join(lines).lstrip("\n") + "\n"
    (arguments.out / "summary.md").write_text(summary)
    print(summary)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
