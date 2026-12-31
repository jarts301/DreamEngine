#!/usr/bin/env python3
"""Runs the fuzzers in fuzz/ (ADR 0142), several at a time, and says which found something.

Usage: python tools/run_fuzzers.py --build build/linux-sanitize [--seconds 60 | --same]
           [--only model image] [--corpus <folder>] [--jobs 4] [--public]

Each fuzzer starts from its seeds and what earlier runs added to its corpus. An input that crashes
one, runs for over 25 seconds or takes over 2 GB is kept in <build>/fuzz/found/<fuzzer>/, and
running the fuzzer's program with that file as its only argument does it again.

--same tries the same inputs every time, from the seeds alone, so a pull request passes or fails by
what it changes and not by luck. It empties its corpus first, so it takes no --corpus.

--public prints nothing of what was found but the fuzzer's name, since a public log would tell
everyone how to crash the games that are out.

The status is 0 when no fuzzer found anything, 1 when one did, and 2 when one couldn't run.
"""

import argparse
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

PREFIX = "dream_fuzz_"
# With --same: enough to reach most of what a fuzzer reaches in its first minute.
SAME_RUNS = 20000
SAME_MOST_SECONDS = 120
SLOWEST_INPUT_SECONDS = 25
MOST_MEMORY_MB = 2048
LARGEST_INPUT = 16384


def find_fuzzers(build):
    """Every fuzzer's name and program in a build folder."""
    fuzzers = {}
    for seeds in sorted((build / "fuzz" / "seeds").glob("*")):
        for suffix in ("", ".exe"):
            program = build / "fuzz" / f"{PREFIX}{seeds.name}{suffix}"
            if program.is_file():
                fuzzers[seeds.name] = program
    return fuzzers


def command_for(name, program, build, corpus, seconds, same):
    """The fuzzer's command line, making the folders it writes to."""
    folder = build / "fuzz"
    found = folder / "found" / name
    found.mkdir(parents=True, exist_ok=True)
    own = corpus / name
    if same and own.exists():
        shutil.rmtree(own)
    own.mkdir(parents=True, exist_ok=True)
    command = [
        str(program),
        f"-artifact_prefix={found}{os.sep}",
        f"-timeout={SLOWEST_INPUT_SECONDS}",
        f"-rss_limit_mb={MOST_MEMORY_MB}",
        f"-max_len={LARGEST_INPUT}",
        "-print_final_stats=1",
    ]
    if same:
        command += ["-seed=1", f"-runs={SAME_RUNS}", f"-max_total_time={SAME_MOST_SECONDS}"]
    else:
        command += [f"-max_total_time={seconds}"]
    words = folder / f"{name}.dict"
    if words.is_file():
        command.append(f"-dict={words}")
    # New inputs go to the first folder.
    return command + [str(own), str(folder / "seeds" / name)]


def run(command):
    """The program's status, output and time."""
    start = time.monotonic()
    try:
        done = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                              encoding="utf-8", errors="replace", check=False)
    except OSError as error:
        return None, str(error), 0.0
    return done.returncode, done.stdout, time.monotonic() - start


def stat(output, name):
    """One of the numbers libFuzzer prints at the end, or '?'."""
    for line in output.splitlines():
        if line.startswith(f"stat::{name}:"):
            return line.split(":")[-1].strip()
    return "?"


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=60, help="for each fuzzer")
    parser.add_argument("--same", action="store_true", help="the same inputs every time")
    parser.add_argument("--only", nargs="+", metavar="NAME", help="run only these fuzzers")
    parser.add_argument("--corpus", type=Path, help="default: <build>/fuzz/corpus")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    parser.add_argument("--public", action="store_true", help="don't print what was found")
    options = parser.parse_args(arguments)
    if options.same and options.corpus:
        parser.error("--same starts from the seeds alone and would empty the --corpus folder")

    build = options.build.resolve()
    # --same empties its corpus, so it has one of its own.
    corpus = (options.corpus or build / "fuzz" / ("corpus-same" if options.same else "corpus"))
    fuzzers = find_fuzzers(build)
    if options.only:
        unknown = sorted(set(options.only) - set(fuzzers))
        if unknown:
            print(f"No such fuzzer in {build}: {', '.join(unknown)}", file=sys.stderr)
            return 2
        fuzzers = {name: fuzzers[name] for name in options.only}
    if not fuzzers:
        print(f"No fuzzers in {build}: build a *-sanitize preset first", file=sys.stderr)
        return 2

    failed = []
    with ThreadPoolExecutor(max(1, options.jobs)) as pool:
        running = {
            name: pool.submit(run, command_for(name, program, build, corpus.resolve(),
                                               options.seconds, options.same))
            for name, program in fuzzers.items()
        }
        for name, future in running.items():
            status, output, seconds = future.result()
            if status is None:
                print(f"{name}: couldn't run: {output}", file=sys.stderr)
                return 2
            if status == 0:
                runs = stat(output, "number_of_executed_units")
                print(f"{name}: nothing found in {runs} inputs, {seconds:.0f} s", flush=True)
                continue
            failed.append(name)
            print(f"{name}: FOUND SOMETHING after {seconds:.0f} s", flush=True)
            if not options.public:
                print("\n".join(output.splitlines()[-60:]), flush=True)

    if failed:
        print(f"\n{len(failed)} of {len(fuzzers)} fuzzers found something: {', '.join(failed)}.")
        if options.public:
            print("What they found isn't shown here. Run them on your own computer to see it: "
                  "docs/guides/fuzzing.md")
        else:
            print(f"The inputs are in {build / 'fuzz' / 'found'}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
