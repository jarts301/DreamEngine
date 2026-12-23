#!/usr/bin/env python3
"""Tests for check_dependencies.py. Run with: python tools/test_check_dependencies.py"""

import http.client
import io
import json
import tempfile
import tomllib
import unittest
from pathlib import Path
from unittest import mock

import check_dependencies as check
import library_list
from check_dependencies import CheckError, Library

ALLOWED = {"MIT", "Zlib", "Apache-2.0", "Apache-2.0 WITH LLVM-exception"}


class PlatformTest(unittest.TestCase):
    def test_expressions(self):
        for expression, expected in [
                (None, True), ("windows", True), ("!windows", False), ("android | ios", False),
                ("!android & !ios", True), ("!(windows & x64)", False), ("linux, x64", True),
                ("!uwp & (windows | osx)", True)]:
            self.assertEqual(check.platform_matches(expression, {"windows", "x64"}), expected,
                             expression)

    def test_one_it_cannot_read(self):
        with self.assertRaises(CheckError):
            check.platform_matches("windows ; import", {"windows"})


class WantedPortsTest(unittest.TestCase):
    def wanted(self, dependencies, ports, names=("windows",)):
        return sorted(self.uses(dependencies, ports, names))

    def uses(self, dependencies, ports, names=("windows",)):
        return check.wanted_ports({"dependencies": dependencies}, [(set(names), [{"linux"}])],
                                  lambda name: {"name": name} | ports.get(name, {}))

    def test_what_each_is_for(self):
        dependencies = ["both", {"name": "both", "host": True}, {"name": "tool", "host": True}]
        ports = {"tool": {"dependencies": ["its-own"]}}
        self.assertEqual(self.uses(dependencies, ports, ["osx", "arm64"]), {
            "both": ({"macos"}, {"linux"}), "tool": (set(), {"linux"}),
            "its-own": (set(), {"linux"})})

    def test_follows_dependencies_and_default_features(self):
        ports = {"a": {"dependencies": ["b"], "default-features": ["zip"],
                       "features": {"zip": {"dependencies": ["z"]}, "x": {"dependencies": ["y"]}}}}
        self.assertEqual(self.wanted(["a"], ports), ["a", "b", "z"])

    def test_only_the_project_turns_default_features_off(self):
        ports = {"a": {"default-features": ["zip"], "features": {"zip": {"dependencies": ["z"]}}},
                 "b": {"dependencies": [{"name": "a", "default-features": False}]}}
        self.assertEqual(self.wanted([{"name": "a", "default-features": False}], ports), ["a"])
        self.assertEqual(self.wanted(["b"], ports), ["a", "b", "z"])

    def test_a_feature_that_asks_for_its_own_port(self):
        ports = {"a": {"features": {
            "all": {"dependencies": [{"name": "a", "features": ["one"]}]},
            "one": {"dependencies": ["z"]}}}}
        self.assertEqual(self.wanted([{"name": "a", "features": ["all"]}], ports), ["a", "z"])

    def test_platforms_of_the_target_and_of_the_build_machine(self):
        dependencies = [{"name": "target", "platform": "linux"},
                        {"name": "tool", "host": True, "platform": "windows"}]
        ports = {"tool": {"dependencies": [{"name": "for-linux", "platform": "linux"},
                                           {"name": "for-windows", "platform": "windows"}]}}
        self.assertEqual(self.wanted(dependencies, ports), ["for-linux", "tool"])


class SourcesTest(unittest.TestCase):
    def test_github_and_gitlab(self):
        text = '''
            # vcpkg_from_github(REPO old/one REF v1)
            string(REPLACE "." "-" WITH_HYPHENS "${VERSION}")
            vcpkg_from_gitlab(GITLAB_URL https://gitlab.example.org/ OUT_SOURCE_PATH P
                REPO fonts/fonts REF "VER-${WITH_HYPHENS}" SHA512 0)
            set(COMMIT abc)
            vcpkg_from_github(OUT_SOURCE_PATH P REPO a/b REF ${COMMIT} HEAD_REF main)'''
        self.assertEqual(check.port_sources(text, "2.14.3"), [
            ("https://gitlab.example.org/fonts/fonts", "VER-2-14-3"), ("https://github.com/a/b", "abc")])

    def test_a_ref_it_cannot_read(self):
        with self.assertRaises(CheckError):
            check.port_sources("vcpkg_from_github(REPO a/b REF v${SOMETHING})", "1")

    def test_a_port_with_no_source(self):
        with self.assertRaisesRegex(CheckError, "where zip's code comes from"):
            check.port_library("zip", {"version": "1"}, "", {})

    def test_a_commit_is_asked_as_one(self):
        self.assertEqual(check.osv_query("https://github.com/a/b", "a" * 40), {"commit": "a" * 40})

    def test_notes_read_at_another_version(self):
        with self.assertRaisesRegex(CheckError, "read it again"):
            check.port_library("a", {"version": "2"}, "", {"version": "1", "license": "MIT"})


class OtherTest(unittest.TestCase):
    OTHER = {"name": "Web", "files": ["one.yml", "two.yml"], "pattern": r"web:([\d.]+)",
             "ecosystem": "Go", "package": "web", "as": "v{version}"}

    def read(self, one, two):
        with tempfile.TemporaryDirectory() as folder:
            Path(folder, "one.yml").write_text(one)
            Path(folder, "two.yml").write_text(two)
            return check.other_library(Path(folder), self.OTHER)

    def test_version(self):
        library = self.read("image: web:1.2.3-alpine", "image: web:1.2.3-alpine")
        self.assertEqual(library.version, "1.2.3")
        self.assertEqual(library.queries[0]["version"], "v1.2.3")

    def test_files_that_disagree_or_say_nothing(self):
        for two in ("web:1.2.4", "web:"):
            with self.assertRaises(CheckError):
                self.read("web:1.2.3" if two != "web:" else "", two)


class LicenseTest(unittest.TestCase):
    def test_expressions(self):
        for expression, expected in [
                ("MIT", True), ("GPL-2.0-only", False), ("GPL-2.0-only OR MIT", True),
                ("MIT AND GPL-2.0-only", False), ("Zlib AND (GPL-3.0-only OR MIT)", True),
                ("MIT OR GPL-2.0-only AND LGPL-2.1-only", True),
                ("Apache-2.0 WITH LLVM-exception", True), ("Zlib WITH LLVM-exception", False)]:
            self.assertEqual(check.license_allowed(expression, ALLOWED), expected, expression)

    def test_one_it_cannot_read(self):
        for expression in ("(MIT", "MIT MIT", "MIT AND"):
            with self.assertRaises(CheckError, msg=expression):
                check.license_allowed(expression, ALLOWED)

    def test_problems(self):
        libraries = [Library("good", "1", "MIT"), Library("copyleft", "1", "GPL-3.0-only"),
                     Library("silent", "1"), Library("tool", "1", license_matters=False)]
        problems = check.check_licenses(libraries, ALLOWED)
        self.assertEqual([p.split()[0] for p in problems], ["copyleft", "silent"])


class VulnerabilitiesTest(unittest.TestCase):
    LIBRARY = Library("zip", "1.0", "MIT", [{"commit": "zip"}])
    FOUND = {"id": "GHSA-1", "aliases": ["CVE-1"]}

    def check(self, *answers, known=True):
        def ask(query):
            return [self.FOUND] if query == {"commit": "zip"} or known else []
        open_ones, unneeded = check.check_vulnerabilities([self.LIBRARY], list(answers), ask)
        return [v["id"] for _, v in open_ones], unneeded

    def answer(self, **changes):
        return {"id": "CVE-1", "library": "zip", "version": "1.0", "reason": "."} | changes

    def test_without_an_answer(self):
        self.assertEqual(self.check(), (["GHSA-1"], []))

    def test_answered_by_any_of_its_names(self):
        self.assertEqual(self.check(self.answer()), ([], []))

    def test_an_answer_for_another_version_or_library(self):
        for changes in ({"version": "0.9"}, {"library": "zap"}):
            answer = self.answer(**changes)
            self.assertEqual(self.check(answer), (["GHSA-1"], [answer]))

    def test_one_vulnerability_under_two_names(self):
        twice = [self.FOUND, {"id": "GO-1", "aliases": ["GHSA-1", "CVE-1"]}]
        open_ones, _ = check.check_vulnerabilities([self.LIBRARY], [], lambda query: twice)
        self.assertEqual(len(open_ones), 1)

    def test_an_osv_that_knows_nothing(self):
        with self.assertRaisesRegex(CheckError, "can't be trusted"):
            self.check(known=False)


class ActionsTest(unittest.TestCase):
    COMMIT = "0123456789abcdef0123456789abcdef01234567"

    def read(self, *uses):
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / ".github/workflows/ci.yml"
            file.parent.mkdir(parents=True)
            file.write_text("steps:\n" + "".join(f"      - uses: {u}\n" for u in uses),
                            encoding="utf-8")
            return check.read_actions(Path(folder))

    def test_each_action_once_by_its_repository(self):
        found = self.read(f"actions/cache/save@{self.COMMIT} # v6.1.0", "./.github/actions/ours",
                          f"actions/cache/restore@{self.COMMIT} # v6.1.0")
        self.assertEqual([(a.name, a.version) for a in found], [("actions/cache", "6.1.0")])
        self.assertIn({"commit": self.COMMIT}, found[0].queries)

    def test_one_it_cannot_read(self):
        for used in ("actions/cache@v6", f"actions/cache@{self.COMMIT}", "docker://alpine:3"):
            with self.assertRaisesRegex(CheckError, "can't read which action"):
                self.read(used)

    def test_versions_inside_and_outside_a_range(self):
        def affects(version, *events, versions=()):
            return check.affects({"affected": [{
                "package": {"name": "A/b"}, "versions": list(versions),
                "ranges": [{"type": "ECOSYSTEM", "events": list(events)}]}]}, {"name": "a/b"}, version)
        fixed = [{"introduced": "4.0.0"}, {"fixed": "4.1.3"}]
        for version, expected in [("3.9", False), ("4", True), ("4.1.2", True), ("4.1.3", False),
                                  ("4.10", False), ("10.0.0", False)]:
            self.assertEqual(affects(version, *fixed), expected, version)
        self.assertTrue(affects("45.0.7", {"introduced": "0"}, {"last_affected": "45.0.7"}))
        self.assertFalse(affects("45.0.8", {"introduced": "0"}, {"last_affected": "45.0.7"}))
        self.assertTrue(affects("5", *fixed, {"introduced": "5"}))
        self.assertTrue(affects("9", versions=["v9"]))
        self.assertTrue(affects("1", {"introduced": "0"}, {"fixed": "2-beta"}))

    def test_asks_by_name_alone_and_compares_the_version_itself(self):
        answer = json.dumps({"vulns": [{"id": "G", "affected": [{"package": {"name": "a/b"}, "ranges": [
            {"type": "ECOSYSTEM", "events": [{"introduced": "0"}, {"fixed": "2"}]}]}]}]}).encode()
        for version, expected in (("1", ["G"]), ("2", [])):
            with mock.patch("urllib.request.urlopen", return_value=io.BytesIO(answer)) as asked:
                found = check.ask_osv({"package": {"ecosystem": "GitHub Actions", "name": "a/b"},
                                       "version": version})
            self.assertEqual([v["id"] for v in found], expected)
            self.assertNotIn("version", json.loads(asked.call_args[0][0].data))


class ReleaseListTest(unittest.TestCase):
    ANSWERS = [{"id": "CVE-1", "library": "zip", "version": "1.0", "reason": "Patched."},
               {"id": "CVE-2", "library": "zip", "version": "0.9", "reason": "An older one."}]
    LIBRARIES = [
        Library("zip", "1.0", "MIT", [check.osv_query("https://github.com/A/Zip", "v1.0")],
                sources=[("https://github.com/A/Zip", "v1.0")], port_version=2,
                patches=["cmake/ports/zip/fix.patch"], built_for={"windows", "ios"}),
        Library("Caddy", "2.11", None, [{"package": {
            "ecosystem": "Go", "name": "github.com/caddyserver/caddy/v2"}, "version": "2.11"}])]

    def text(self):
        return library_list.write(self.LIBRARIES, self.ANSWERS, "0.6.0", "c0", "2026-01-02T03:04:05Z")

    def test_what_it_says_of_a_library(self):
        zip_, caddy = json.loads(self.text())["components"]
        self.assertEqual((zip_["name"], zip_["version"], zip_["scope"], zip_["purl"]),
                         ("zip", "1.0", "required", "pkg:github/a/zip@v1.0"))
        self.assertEqual(zip_["licenses"], [{"expression": "MIT"}])
        self.assertTrue(zip_["pedigree"]["patches"][0]["diff"]["url"].endswith(
            "/blob/c0/cmake/ports/zip/fix.patch"))
        self.assertIn({"name": "dream:built-for", "value": "ios, windows"}, zip_["properties"])
        self.assertEqual((caddy["scope"], caddy["purl"]),
                         ("excluded", "pkg:golang/github.com/caddyserver/caddy/v2@v2.11"))
        self.assertNotIn("licenses", caddy)

    def test_the_same_release_gives_the_same_text(self):
        self.assertEqual(self.text(), self.text())

    def test_reads_back_what_to_ask_and_the_answers_of_its_versions(self):
        version, libraries, answers = library_list.read(self.text())
        self.assertEqual(version, "0.6.0")
        self.assertEqual(libraries, [(l.name, l.version, l.queries) for l in self.LIBRARIES])
        self.assertEqual(answers, self.ANSWERS[:1])

    def test_a_file_that_is_not_one(self):
        other = json.loads(self.text())
        other["metadata"]["component"]["name"] = "Another"
        nothing_to_ask = json.loads(self.text())
        nothing_to_ask["components"][0]["properties"] = []
        for text in ("", "[]", "{}", json.dumps(other), json.dumps(nothing_to_ask)):
            with self.assertRaises(library_list.ListError, msg=text[:20]):
                library_list.read(text)

    def test_the_command_on_a_release_uses_its_own_answers(self):
        with tempfile.TemporaryDirectory() as folder:
            file = Path(folder) / "DreamEngine-0.6.0-libraries.cdx.json"
            file.write_text(self.text(), encoding="utf-8")
            version, libraries, answers = check.read_release(file)
        found = {"id": "CVE-1"}
        open_ones, _ = check.check_vulnerabilities(libraries, answers, lambda query: [found])
        self.assertEqual((version, [l.name for l, _ in open_ones]), ("0.6.0", ["Caddy"]))


class AskOsvTest(unittest.TestCase):
    def ask(self, *answers):
        with mock.patch("urllib.request.urlopen", side_effect=answers), mock.patch("time.sleep"):
            return check.ask_osv({"commit": "zip"})

    def test_tries_again_after_a_network_error(self):
        errors = [http.client.RemoteDisconnected("closed"), http.client.IncompleteRead(b""),
                  TimeoutError()]
        answer = io.BytesIO(b'{"vulns": [{"id": "CVE-1"}, {"id": "CVE-2", "withdrawn": "2026"}]}')
        self.assertEqual(self.ask(*errors, answer), [{"id": "CVE-1"}])

    def test_gives_up_as_a_check_that_could_not_be_made(self):
        with self.assertRaisesRegex(CheckError, "didn't answer"):
            self.ask(*[http.client.RemoteDisconnected("closed")] * 4)


class DataTest(unittest.TestCase):
    def test_reads_every_action_of_the_repository(self):
        actions = {a.name for a in check.read_actions(Path(__file__).resolve().parents[1])}
        self.assertLessEqual({"actions/checkout", "softprops/action-gh-release"}, actions)

    def test_every_answer_is_whole(self):
        root = Path(__file__).resolve().parent
        data = tomllib.loads((root / "dependencies.toml").read_text(encoding="utf-8"))
        for answer in data["answered"]:
            self.assertEqual(set(answer), {"id", "library", "version", "reason"}, json.dumps(answer))


if __name__ == "__main__":
    unittest.main()
