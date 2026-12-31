#!/usr/bin/env python3
"""Tests for check.sh and make-secrets.sh in tools/online/production (ADR 0130), with a made-up
`docker` in place of Docker. Run with: python3 tools/test_hosting_scripts.py

They need a POSIX `sh`, as the machines that run the services have."""

import json
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent / "online" / "production"
SH = shutil.which("sh")


@unittest.skipIf(SH is None, "there is no sh here")
class HostingScriptsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        for script in ("check.sh", "make-secrets.sh"):
            shutil.copy(SCRIPTS / script, self.folder)
        self.programs = self.folder / "programs"
        self.programs.mkdir()

    def program(self, name, body):
        """A program the scripts find before the computer's own."""
        path = self.programs / name
        path.write_text("#!/bin/sh\n" + body, newline="\n")
        path.chmod(0o755)

    def run_script(self, *arguments):
        path = os.pathsep.join([str(self.programs), os.environ["PATH"]])
        return subprocess.run([SH, *arguments], cwd=self.folder, env={**os.environ, "PATH": path},
                              capture_output=True, encoding="utf-8", check=False)

    def secret(self, name):
        return (self.folder / "secrets" / name).read_text()

    # check.sh

    def docker(self, state):
        """A docker with one service, `relay`, whose container is as `state` says."""
        self.program("docker", 'case "$*" in\n'
                               '    *config*) echo relay ;;\n'
                               '    *"ps -q"*) echo 0123 ;;\n'
                               f"    inspect*) printf '%s\\n' '{state}' ;;\n"
                               'esac\n')

    def test_all_well(self):
        self.docker("running healthy")
        done = self.run_script("check.sh", "relay.yml")
        self.assertEqual((done.returncode, done.stdout), (0, "All well\n"))

    def test_an_unhealthy_service_is_a_problem(self):
        self.docker("running unhealthy")
        done = self.run_script("check.sh", "relay.yml")
        self.assertEqual((done.returncode, done.stdout),
                         (1, "relay (relay.yml) is running unhealthy\n"))

    def test_a_docker_that_fails_is_a_problem(self):
        self.program("docker", "exit 1\n")
        done = self.run_script("check.sh", "relay.yml")
        self.assertEqual((done.returncode, done.stdout),
                         (1, "Docker can't read the services of relay.yml\n"))

    def test_an_alert_is_json_whatever_the_problem_says(self):
        self.docker('running "C:\\relay"')
        self.program("curl", 'while [ $# -gt 0 ]; do\n'
                             '    if [ "$1" = -d ]; then printf "%s" "$2" > posted; fi\n'
                             '    shift\n'
                             'done\n')
        (self.folder / ".env").write_text("ALERT_WEBHOOK=https://alerts.example\n", newline="\n")
        self.assertEqual(self.run_script("check.sh", "relay.yml").returncode, 1)
        posted = json.loads((self.folder / "posted").read_text())
        self.assertIn('relay (relay.yml) is running "C:\\relay"', posted["text"])

    # make-secrets.sh

    def test_secrets_are_kept(self):
        self.assertEqual(self.run_script("make-secrets.sh").returncode, 0)
        before = {path.name: path.read_text() for path in (self.folder / "secrets").iterdir()}
        self.assertEqual(before["relay.toml"], f'[relay]\nsecret = "{before["relay_secret"]}"\n')
        self.assertEqual(before["server.toml"],
                         f'[online_services.nakama]\nhttp_key = "{before["nakama_http_key"]}"\n')
        self.assertEqual(self.run_script("make-secrets.sh").returncode, 0)
        self.assertEqual(before,
                         {path.name: path.read_text()
                          for path in (self.folder / "secrets").iterdir()})

    def test_a_changed_secret_reaches_the_file_that_holds_it(self):
        self.run_script("make-secrets.sh")
        old = self.secret("relay_secret")
        relay = self.folder / "secrets" / "relay.toml"
        relay.write_text(relay.read_text() + 'code_prefix = "E"\n', newline="\n")
        (self.folder / "secrets" / "relay_secret").unlink()
        self.assertEqual(self.run_script("make-secrets.sh").returncode, 0)
        new = self.secret("relay_secret")
        self.assertNotEqual(old, new)
        self.assertEqual(self.secret("relay.toml"),
                         f'[relay]\nsecret = "{new}"\ncode_prefix = "E"\n')

    def test_a_file_with_no_place_for_the_secret_is_named(self):
        self.run_script("make-secrets.sh")
        (self.folder / "secrets" / "server.toml").write_text("[online_services.nakama]\n")
        done = self.run_script("make-secrets.sh")
        self.assertEqual(done.returncode, 1)
        self.assertIn("secrets/server.toml has no http_key", done.stderr)


if __name__ == "__main__":
    unittest.main()
