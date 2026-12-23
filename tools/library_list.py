"""Writes and reads a release's list of libraries (docs/adr/0145-libraries-of-each-release.md).

The list is a CycloneDX 1.6 file, a form of "software bill of materials" that vulnerability scanners
read. check_dependencies.py makes it, and asks about the libraries in one.
"""

import json
import re
import uuid
from urllib.parse import quote

REPOSITORY = "https://github.com/jarts301/DreamEngine"
LICENSE = "MIT"
# What CycloneDX has no field for goes in properties, whose names start with whose they are.
OSV, PORT_VERSION, BUILT_FOR, BUILD_TOOL_ON = (
    "dream:osv", "dream:vcpkg-port-version", "dream:built-for", "dream:build-tool-on")


class ListError(Exception):
    """A file isn't a list that write() made."""


def package_url(query):
    """The name other tools know a library by (a purl), from how OSV is asked about it, or None."""
    package = query.get("package")
    if not package:
        return None
    ecosystem, name = package["ecosystem"], package["name"]
    if ecosystem == "GIT":
        return repository_url(name, query["version"])
    if ecosystem == "Maven":
        return f"pkg:maven/{name.replace(':', '/')}@{query['version']}"
    # Go's own versions start with a v, which OSV leaves out.
    kinds = {"Go": f"pkg:golang/{name}@v", "Bitnami": f"pkg:bitnami/{name}@"}
    return kinds[ecosystem] + query["version"] if ecosystem in kinds else None


def repository_url(repository, ref):
    match = re.fullmatch(r"https://(github|gitlab)\.com/(.+)", repository)
    if match:
        return f"pkg:{match[1]}/{match[2].lower()}@{quote(ref, safe='.-_~')}"
    return None


def component(library, commit):
    """One library, as CycloneDX has it."""
    made = {"type": "library", "bom-ref": reference(library.name, library.version),
            "name": library.name, "version": library.version,
            # What no game can have in it, such as a tool that compiles shaders, is excluded.
            "scope": "required" if library.built_for else "excluded"}
    if library.license:
        made["licenses"] = [{"expression": library.license}]
    urls = [repository_url(*source) for source in library.sources]
    urls += [package_url(query) for query in library.queries]
    purl = next((url for url in urls if url), None)
    if purl:
        made["purl"] = purl
    if library.sources:
        made["externalReferences"] = [
            {"type": "vcs", "url": repository, "comment": f"At {ref}"}
            for repository, ref in library.sources]
    if library.patches:
        made["pedigree"] = {"patches": [
            {"type": "unofficial", "diff": {"url": f"{REPOSITORY}/blob/{commit}/{patch}"}}
            for patch in library.patches]}
    properties = [(OSV, json.dumps(query, sort_keys=True)) for query in library.queries]
    if library.port_version:
        properties.append((PORT_VERSION, str(library.port_version)))
    if library.built_for:
        properties.append((BUILT_FOR, ", ".join(sorted(library.built_for))))
    if library.build_tool_on:
        properties.append((BUILD_TOOL_ON, ", ".join(sorted(library.build_tool_on))))
    made["properties"] = [{"name": name, "value": value} for name, value in properties]
    return made


def reference(name, version):
    return f"{name}@{version}"


def write(libraries, answers, version, commit, time):
    """The list's text for the engine at `version`, built from `commit`, made at `time`. The same
    release gives the same text."""
    engine = {"type": "framework", "bom-ref": reference("DreamEngine", version),
              "name": "DreamEngine", "version": version,
              "licenses": [{"license": {"id": LICENSE}}], "purl": repository_url(REPOSITORY, commit),
              "externalReferences": [{"type": "vcs", "url": REPOSITORY, "comment": f"At {commit}"}]}
    components = [component(library, commit) for library in libraries]
    references = {c["bom-ref"] for c in components}
    vulnerabilities = []
    for answer in answers:
        affected = reference(answer["library"], answer["version"])
        if affected in references:
            vulnerabilities.append({
                "id": answer["id"],
                "analysis": {"state": "not_affected", "detail": answer["reason"]},
                "affects": [{"ref": affected}]})
    made = {"$schema": "http://cyclonedx.org/schema/bom-1.6.schema.json",
            "bomFormat": "CycloneDX", "specVersion": "1.6",
            "serialNumber": f"urn:uuid:{uuid.uuid5(uuid.NAMESPACE_URL, f'{REPOSITORY}@{version}@{commit}')}",
            "version": 1, "metadata": {"timestamp": time, "component": engine},
            "components": components,
            "dependencies": [{"ref": engine["bom-ref"],
                              "dependsOn": sorted(references)}],
            "vulnerabilities": vulnerabilities}
    return json.dumps(made, indent=2, ensure_ascii=False) + "\n"


def read(text):
    """The release's version, its libraries as (name, version, what to ask OSV), and its answers."""
    try:
        made = json.loads(text)
        release = made["metadata"]["component"]
        if release["name"] != "DreamEngine":
            raise ListError("it isn't a list of DreamEngine's libraries")
        libraries, named = [], {}
        for one in made["components"]:
            queries = [json.loads(p["value"]) for p in one["properties"] if p["name"] == OSV]
            libraries.append((one["name"], one["version"], queries))
            named[one["bom-ref"]] = (one["name"], one["version"])
        answers = [{"id": v["id"], "library": named[a["ref"]][0], "version": named[a["ref"]][1],
                    "reason": v["analysis"]["detail"]}
                   for v in made["vulnerabilities"] for a in v["affects"]]
    except (ValueError, KeyError, TypeError) as error:
        raise ListError(f"it isn't a list of a release's libraries: {error!r}") from error
    if not libraries or not all(queries for _, _, queries in libraries):
        raise ListError("it has a library with nothing to ask about, or none at all")
    return release["version"], libraries, answers
