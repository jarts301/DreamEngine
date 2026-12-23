#!/usr/bin/env python3
"""Runs a command that downloads, and runs it again when a server didn't answer (ADR 0140).

Usage: python tools/retry.py [--if-download-fails] -- <command> [arguments]

A command that only downloads runs again after any failure. One that does more, such as CMake's
configuration, which has vcpkg download and build libraries, takes --if-download-fails: it runs
again only if its output has a failed download, so a mistake in the code fails at once. A file that
isn't the one expected fails at once too. Don't run tests with this: one that fails sometimes
would pass.
"""

import argparse
import re
import subprocess
import sys
import time

WAITS = (15, 60, 120)  # Seconds before each new try. Servers' bad moments often last minutes.

# What vcpkg, curl, Git, Gradle and Java say when a download fails.
FAILED_DOWNLOAD = re.compile(
    rb"won't retry download|curl operation failed|Download failed, halting portfile|WinHttp\w+ got"
    rb"|curl: \(\d+\)|unable to access 'http|RPC failed|Could not resolve host"
    rb"|Could not (GET|HEAD) 'http|java\.net\.\w+Exception|Server returned HTTP response code")
WRONG_FILE = re.compile(rb"unexpected hash|[Hh]ash mismatch|Verification of Gradle distribution failed")


def run(command):
    """Runs it, showing its output as it comes. Its exit code, whether a download failed and whether
    a file was the wrong one."""
    failed_download = wrong_file = False
    with subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as process:
        for line in process.stdout:
            sys.stdout.buffer.write(line)
            sys.stdout.buffer.flush()
            failed_download |= bool(FAILED_DOWNLOAD.search(line))
            wrong_file |= bool(WRONG_FILE.search(line))
    return process.returncode, failed_download, wrong_file


def retry(command, only_downloads, waits=WAITS, sleep=time.sleep):
    for wait in (*waits, None):
        code, failed_download, wrong_file = run(command)
        if code == 0 or wait is None or wrong_file or (only_downloads and not failed_download):
            return code
        print(f"retry.py: failed with exit code {code}. Trying again in {wait} seconds.", flush=True)
        sleep(wait)


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--if-download-fails", action="store_true",
                        help="try again only if the output has a failed download")
    parser.add_argument("command", nargs="+", help="the command, after --")
    options = parser.parse_args(arguments)
    try:
        code = retry(options.command, options.if_download_fails)
    except OSError as error:
        print(f"retry.py: can't run {options.command[0]}: {error}", file=sys.stderr)
        return 127
    return code if 0 <= code < 256 else 1  # Windows' codes and Unix's signals don't all fit.


if __name__ == "__main__":
    sys.exit(main())
