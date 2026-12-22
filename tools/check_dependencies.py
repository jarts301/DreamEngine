#!/usr/bin/env python3
"""Checks the libraries the engine is built with (docs/adr/0141-checking-libraries.md).

Usage: python tools/check_dependencies.py licenses
       python tools/check_dependencies.py vulnerabilities [--public]
       python tools/check_dependencies.py list

`licenses` fails if a library's license isn't one ADR 0022 allows. `vulnerabilities` asks OSV, at
osv.dev, which published vulnerabilities each library's version has, and fails on any that
tools/dependencies.toml doesn't answer. With --public it says only how many, for logs anyone can
read. `list` prints the libraries, their sources and their licenses.

The libraries are every port that vcpkg.json and tools/server/vcpkg.json bring on any platform, read
from cmake/ports and from vcpkg at the pinned baseline, without building anything, and what
tools/dependencies.toml adds, such as Gradle and the online services' containers. vcpkg is read from
VCPKG_ROOT, or from GitHub when that is unset or doesn't have the baseline.

Exits with status 1 when a check fails, and 2 when it couldn't be made, such as without a network.
"""

import argparse
import concurrent.futures
import json
import os
import re
import subprocess
import sys
import tempfile
import time
import tomllib
import urllib.error
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path

VCPKG_URL = "https://github.com/microsoft/vcpkg"
OSV_URL = "https://api.osv.dev/v1/query"

# Versions with published vulnerabilities, one for each way of asking. If OSV knows of none for one of
# them, its other answers mean nothing either.
KNOWN_BAD = [
    {"package": {"ecosystem": "GIT", "name": "https://github.com/google/brotli"},
     "version": "v1.2.0"},
    {"commit": "b2197b2eb7bb609df76315bebf44db4ec2a1aed0"},  # dr_libs
    {"package": {"ecosystem": "Go", "name": "github.com/caddyserver/caddy/v2"},
     "version": "2.10.0"},
    {"package": {"ecosystem": "Bitnami", "name": "postgresql"}, "version": "16.1.0"},
]

# What vcpkg calls each platform the engine is built for, and those of the machines that build it.
WINDOWS, LINUX, MAC = ({"windows", "x64"}, {"linux", "x64"}, {"osx", "arm64"})
ENGINE_BUILDS = [
    (WINDOWS | {"static"}, [WINDOWS]),
    ({"android", "arm64", "static"}, [WINDOWS, LINUX, MAC]),
    (MAC | {"static"}, [MAC]),
    ({"ios", "arm64", "static"}, [MAC]),
]
SERVER_BUILDS = [(LINUX | {"static"}, [LINUX])]

# vcpkg's own build scripts, which put no code in the engine or its tools.
BUILD_SCRIPTS = re.compile(r"vcpkg-")


class CheckError(Exception):
    """The check couldn't be made, or its data is wrong."""


@dataclass
class Library:
    name: str
    version: str
    license: str | None = None
    queries: list = field(default_factory=list)
    license_matters: bool = True


# --- What vcpkg would install ---------------------------------------------------------------------

def platform_matches(expression, names):
    """Whether a vcpkg platform expression, such as `!android & (x64 | arm64)`, holds."""
    words = []
    for token in re.findall(r"[\w-]+|\S", expression or ""):
        if token in "()":
            words.append(token)
        elif token in "&|,!":
            words.append({"&": " and ", "!": " not "}.get(token, " or "))
        elif re.fullmatch(r"[\w-]+", token):
            words.append({"not": " not ", "and": " and "}.get(token, str(token in names)))
        else:
            raise CheckError(f"can't read the platform expression {expression!r}")
    return eval("".join(words) or "True", {"__builtins__": {}})  # Only the words made above.


def wanted_ports(manifest, builds, read_manifest):
    """The names of every port `manifest` brings, with its features, in any of `builds`."""
    # Only the project's own manifest can turn a port's default features off: vcpkg ignores it when
    # another port asks for that.
    without_defaults = {d["name"] for d in manifest["dependencies"]
                        if isinstance(d, dict) and not d.get("default-features", True)}
    found = set()
    for target, hosts in builds:
        for host in hosts:
            seen = set()
            pending = [(manifest["dependencies"], target)]
            while pending:
                dependencies, names = pending.pop()
                for item in dependencies:
                    item = {"name": item} if isinstance(item, str) else item
                    if not platform_matches(item.get("platform"), names):
                        continue
                    name = item["name"]
                    its_names = host | {"native"} if item.get("host") else names
                    port = read_manifest(name)
                    features = list(item.get("features", []))
                    if name not in without_defaults:
                        features += port.get("default-features", [])
                    for feature in [None, *features]:
                        if isinstance(feature, dict):
                            if not platform_matches(feature.get("platform"), its_names):
                                continue
                            feature = feature["name"]
                        step = (name, feature, frozenset(its_names))
                        if step in seen:
                            continue
                        seen.add(step)
                        found.add(name)
                        source = port if feature is None else port["features"][feature]
                        more = [d for d in source.get("dependencies", [])
                                # A port's feature may ask for the port itself, with others.
                                if d != name]
                        pending.append((more, its_names))
    return sorted(found)


def port_version(manifest):
    for key in ("version", "version-semver", "version-date", "version-string"):
        if key in manifest:
            return manifest[key]
    raise CheckError(f"{manifest.get('name')} has no version")


def port_sources(portfile, version):
    """The (repository, ref) pairs a portfile downloads from GitHub or GitLab."""
    portfile = re.sub(r"(?m)^\s*#.*$", "", portfile)
    values = dict(re.findall(r'(?i)\bset\(\s*(\w+)\s+"?([^\s")]+)"?\s*\)', portfile))
    values["VERSION"] = version
    for old, new, name in re.findall(
            r'string\(\s*REPLACE\s+"([^"]+)"\s+"([^"]*)"\s+(\w+)\s+"?\$\{VERSION\}"?\s*\)', portfile):
        values[name] = version.replace(old, new)

    def expand(text):
        for _ in range(4):
            text = re.sub(r"\$\{(\w+)\}", lambda m: values.get(m.group(1), m.group(0)), text)
        return text

    sources = []
    for kind, body in re.findall(r"vcpkg_from_(github|gitlab)\(([^)]*)\)", portfile):
        words = dict(re.findall(r'\b(GITLAB_URL|REPO|REF)\s+"?([^\s"]+)"?', body))
        host = "https://github.com" if kind == "github" else expand(words["GITLAB_URL"]).rstrip("/")
        ref = expand(words["REF"])
        if "${" in ref:
            raise CheckError(f"can't read the ref {ref}")
        sources.append((f"{host}/{expand(words['REPO'])}", ref))
    return sources


class Ports:
    """Reads ports as vcpkg would: the engine's own first, then vcpkg's at the baseline."""

    def __init__(self, root, baseline, vcpkg):
        self.root, self.baseline, self.vcpkg = root, baseline, vcpkg
        self.manifests = {}

    def read(self, port, file):
        own = self.root / "cmake" / "ports" / port / file
        if own.exists():
            return own.read_text(encoding="utf-8")
        done = git(self.vcpkg, "show", f"{self.baseline}:ports/{port}/{file}")
        if done.returncode != 0:
            raise CheckError(f"there is no port {port} in vcpkg at the baseline")
        return done.stdout

    def manifest(self, port):
        if port not in self.manifests:
            self.manifests[port] = json.loads(self.read(port, "vcpkg.json"))
        return self.manifests[port]


def git(folder, *arguments):
    return subprocess.run(["git", "-C", str(folder), *arguments], capture_output=True,
                          encoding="utf-8")


def find_vcpkg(baseline, scratch):
    """A git repository that has vcpkg's files at `baseline`."""
    installed = os.environ.get("VCPKG_ROOT")
    if installed and git(installed, "cat-file", "-e", f"{baseline}^{{commit}}").returncode == 0:
        return installed
    subprocess.run(["git", "init", "--quiet", scratch], check=True)
    if git(scratch, "fetch", "--quiet", "--depth=1", VCPKG_URL, baseline).returncode != 0:
        raise CheckError(f"couldn't fetch vcpkg {baseline} from GitHub")
    return scratch


# --- Reading everything ---------------------------------------------------------------------------

def osv_query(repository, ref):
    if re.fullmatch(r"[0-9a-f]{40}", ref):
        return {"commit": ref}
    return {"package": {"ecosystem": "GIT", "name": repository}, "version": ref}


def port_library(name, manifest, portfile, notes):
    version = port_version(manifest)
    license = manifest.get("license")
    if notes.get("version", version) != version:
        raise CheckError(f"{name} is now {version}, and what tools/dependencies.toml says of it was "
                         f"read at {notes['version']}: read it again, and change both")
    license = notes.get("license", license)
    sources = [(s["repository"], s["ref"].replace("${VERSION}", version))
               for s in notes.get("sources", [])]
    sources += port_sources(portfile, version)
    if not sources:
        raise CheckError(f"can't tell where {name}'s code comes from: give its sources in "
                         "tools/dependencies.toml")
    return Library(name, version, license, [osv_query(*s) for s in dict.fromkeys(sources)],
                   not notes.get("build-only", False))


def other_library(root, other):
    """Something outside vcpkg, whose version a pattern finds in one of the repository's files."""
    versions = {m for file in other["files"]
                for m in re.findall(other["pattern"], (root / file).read_text(encoding="utf-8"))}
    if len(versions) != 1:
        raise CheckError(f"{other['name']} has {len(versions)} versions in "
                         f"{', '.join(other['files'])}, not one: {', '.join(sorted(versions))}")
    version = versions.pop()
    package = {"ecosystem": other["ecosystem"], "name": other["package"]}
    asked = other.get("as", "{version}").replace("{version}", version)
    return Library(other["name"], version, None, [{"package": package, "version": asked}], False)


def read_libraries(root, data, scratch):
    engine = json.loads((root / "vcpkg.json").read_text(encoding="utf-8"))
    server = json.loads((root / "tools/server/vcpkg.json").read_text(encoding="utf-8"))
    baseline = engine["builtin-baseline"]
    if server["builtin-baseline"] != baseline:
        raise CheckError("vcpkg.json and tools/server/vcpkg.json have different baselines")
    ports = Ports(root, baseline, find_vcpkg(baseline, scratch))
    names = set(wanted_ports(engine, ENGINE_BUILDS, ports.manifest))
    names |= set(wanted_ports(server, SERVER_BUILDS, ports.manifest))
    # The engine's own tools are ports too, so that vcpkg builds them for the build machine.
    names = {n for n in names if not n.startswith("dream-") and not BUILD_SCRIPTS.match(n)}
    notes = data.get("ports", {})
    unused = sorted(set(notes) - names)
    if unused:
        raise CheckError(f"tools/dependencies.toml has ports nothing uses: {', '.join(unused)}")
    libraries = [port_library(n, ports.manifest(n), ports.read(n, "portfile.cmake"),
                              notes.get(n, {})) for n in sorted(names)]
    return libraries + [other_library(root, other) for other in data.get("other", [])]


# --- Licenses -------------------------------------------------------------------------------------

def license_allowed(expression, allowed):
    """Whether an SPDX expression can be met with allowed licenses alone: any side of an OR is
    enough, and every side of an AND is needed."""
    tokens = re.findall(r"[()]|[^\s()]+", expression)

    def either():
        result = both()
        while tokens and tokens[0] == "OR":
            tokens.pop(0)
            result = both() or result
        return result

    def both():
        result = one()
        while tokens and tokens[0] == "AND":
            tokens.pop(0)
            result = one() and result
        return result

    def one():
        if not tokens:
            raise CheckError(f"can't read the license {expression!r}")
        token = tokens.pop(0)
        if token == "(":
            result = either()
            if not tokens or tokens.pop(0) != ")":
                raise CheckError(f"can't read the license {expression!r}")
            return result
        if tokens and tokens[0] == "WITH":
            tokens.pop(0)
            token += f" WITH {tokens.pop(0)}" if tokens else ""
        return token in allowed

    result = either()
    if tokens:
        raise CheckError(f"can't read the license {expression!r}")
    return result


def check_licenses(libraries, allowed):
    problems = []
    for library in libraries:
        if not library.license_matters:
            continue
        if not library.license:
            problems.append(f"{library.name} {library.version}: vcpkg doesn't say its license. Read "
                            "it, and write it in tools/dependencies.toml")
        elif not license_allowed(library.license, allowed):
            problems.append(f"{library.name} {library.version}: {library.license} isn't a license "
                            "that ADR 0022 allows")
    return problems


# --- Vulnerabilities ------------------------------------------------------------------------------

def ask_osv(query):
    """The published vulnerabilities that match one query, every page of them."""
    found, page = [], None
    while True:
        body = json.dumps(query | ({"page_token": page} if page else {})).encode()
        request = urllib.request.Request(OSV_URL, body, {"Content-Type": "application/json"})
        for attempt in range(4):
            try:
                with urllib.request.urlopen(request, timeout=30) as response:
                    answer = json.load(response)
                break
            except (urllib.error.URLError, TimeoutError, json.JSONDecodeError) as error:
                if attempt == 3:
                    raise CheckError(f"osv.dev didn't answer: {error}") from error
                time.sleep(2 ** attempt)
        found += answer.get("vulns", [])
        page = answer.get("next_page_token")
        if not page:
            return [v for v in found if "withdrawn" not in v]


def check_vulnerabilities(libraries, answers, ask=ask_osv):
    """The vulnerabilities no answer covers, as (library, vulnerability), and the answers nothing
    needs any more."""
    asked = [(library, query) for library in libraries for query in library.queries]
    with concurrent.futures.ThreadPoolExecutor(8) as pool:
        known = list(pool.map(ask, KNOWN_BAD))
        results = list(pool.map(ask, [query for _, query in asked]))
    if not all(known):
        raise CheckError("osv.dev no longer knows a vulnerability it knew, so its answers can't be "
                         "trusted: look at KNOWN_BAD in tools/check_dependencies.py")

    open_ones, used = {}, set()
    for (library, _), vulnerabilities in zip(asked, results):
        for vulnerability in vulnerabilities:
            names = {vulnerability["id"], *vulnerability.get("aliases", [])}
            matching = [i for i, a in enumerate(answers)
                        if a["id"] in names and a["library"] == library.name
                        and a["version"] == library.version]
            used.update(matching)
            # OSV can have one vulnerability more than once, under names that the others list.
            if not matching and not any((library.name, name) in open_ones for name in names):
                open_ones[library.name, vulnerability["id"]] = (library, vulnerability)
    return list(open_ones.values()), [a for i, a in enumerate(answers) if i not in used]


def summary_of(vulnerability):
    text = vulnerability.get("summary") or ""
    if not text or text == vulnerability["id"]:
        text = vulnerability.get("details", "")
    text = " ".join(text.split())
    return text if len(text) <= 200 else text[:197] + "..."


# --- The command ----------------------------------------------------------------------------------

def run(command, root, public):
    data = tomllib.loads((root / "tools/dependencies.toml").read_text(encoding="utf-8"))
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as scratch:
        libraries = read_libraries(root, data, scratch)

    if command == "list":
        for library in libraries:
            sources = ", ".join(q.get("commit") or f"{q['package']['name']} {q['version']}"
                                for q in library.queries)
            print(f"{library.name} {library.version} | {library.license} | {sources}")
        return 0

    if command == "licenses":
        problems = check_licenses(libraries, set(data["allowed-licenses"]))
        checked = sum(library.license_matters for library in libraries)
        print("\n".join(problems) or f"The licenses of {checked} libraries are allowed.")
        return 1 if problems else 0

    open_ones, unneeded = check_vulnerabilities(libraries, data.get("answered", []))
    for answer in unneeded:
        print(f"Nothing needs the answer about {answer['id']} in {answer['library']} "
              f"{answer['version']} any more: remove it from tools/dependencies.toml.")
    if not open_ones:
        print(f"No published vulnerability without an answer in {len(libraries)} libraries.")
        return 0
    if public:
        print(f"Published vulnerabilities without an answer: {len(open_ones)}. See which on your "
              "PC, with: python tools/check_dependencies.py vulnerabilities")
        return 1
    for library, vulnerability in open_ones:
        names = ", ".join([vulnerability["id"], *vulnerability.get("aliases", [])])
        print(f"{library.name} {library.version}: {names}\n    {summary_of(vulnerability)}\n"
              f"    https://osv.dev/vulnerability/{vulnerability['id']}")
    print("Move each library to a fixed version, patch it, or answer it in tools/dependencies.toml.")
    return 1


def main(arguments=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("command", choices=["licenses", "vulnerabilities", "list"])
    parser.add_argument("--public", action="store_true",
                        help="say how many vulnerabilities there are, and not which")
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    options = parser.parse_args(arguments)
    try:
        return run(options.command, options.root, options.public)
    except CheckError as error:
        print(f"error: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
