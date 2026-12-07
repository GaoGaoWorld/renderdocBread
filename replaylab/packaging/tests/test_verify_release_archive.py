import hashlib
import json
from pathlib import Path
import sys
import zipfile

import pytest


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from verify_release_archive import RUNTIME_MANIFEST, file_sha256, verify_archive


VERSION = "1.46.146"
SOURCE_HASH = "a" * 64


@pytest.fixture
def config():
    return {
        "product": "RenderDocBread",
        "platform": "windows-x64",
        "portableLayout": {
            "archiveRoot": "RenderDocBread",
            "manifestFile": "RenderDocBread.manifest.json",
            "portableMarker": "RenderDocBread.portable",
            "launcherExecutable": "RenderDocBread.exe",
            "mainExecutable": "RdcBread.exe",
            "legacyCoreAlias": {"path": "renderdoc.dll", "source": "BreadCore.dll"},
        },
        "autoUpdate": {
            "archiveTemplate": "RenderDocBread-{version}-win-x64.zip",
            "checksumSuffix": ".sha256",
            "manifestSchema": "renderdocbread-release/v1",
            "profile": "standard",
            "versionPattern": r"\d+\.\d+\.\d+",
        },
        "requiredFiles": ["tools/required.txt"],
    }


def write_archive(tmp_path, config, *, omit=None, alias=b"core", manifest_changes=None,
                  member_changes=None, extra_members=(), archive_version=VERSION):
    layout, update = config["portableLayout"], config["autoUpdate"]
    archive = tmp_path / update["archiveTemplate"].format(version=archive_version)
    prefix = layout["archiveRoot"] + "/"
    files = {
        layout["launcherExecutable"]: b"launcher",
        layout["mainExecutable"]: b"native gui",
        layout["portableMarker"]: b"portable",
        layout["legacyCoreAlias"]["source"]: b"core",
        layout["legacyCoreAlias"]["path"]: alias,
        "tools/required.txt": b"required tool",
        RUNTIME_MANIFEST: json.dumps({"version": VERSION, "sourceInputsSha256": SOURCE_HASH}).encode(),
    }
    if omit is not None:
        del files[omit]
    manifest = {
        "product": config["product"],
        "platform": config["platform"],
        "schema": update["manifestSchema"],
        "profile": update["profile"],
        "breadVersion": VERSION,
        "versioning": {"version": VERSION},
        "files": [
            {"path": name, "size": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in files.items()
        ],
    }
    if manifest_changes:
        manifest.update(manifest_changes)
    with zipfile.ZipFile(archive, "w") as package:
        for name, data in {**files, **(member_changes or {})}.items():
            package.writestr(prefix + name, data)
        for name in extra_members:
            package.writestr(name, b"extra")
        package.writestr(prefix + layout["manifestFile"], json.dumps(manifest))
    checksum_path(archive).write_text(f"{file_sha256(archive)}  {archive.name}\n", encoding="ascii")
    return archive


def checksum_path(archive):
    return archive.with_name(archive.name + ".sha256")


def test_verify_archive_matches_audit_and_build_outputs(tmp_path, config):
    archive = write_archive(tmp_path, config)
    binary = tmp_path / "RdcBread.exe"
    binary.write_bytes(b"native gui")
    audit = tmp_path / "audit.json"
    audit.write_text(json.dumps({
        "schema": "bread-package-audit/v1",
        "mode": "package",
        "passed": True,
        "checks": ["native-version"],
        "product": config["product"],
        "platform": config["platform"],
        "profile": config["autoUpdate"]["profile"],
        "fileCount": 7,
        "sourceInputsSha256": SOURCE_HASH,
        "breadVersion": VERSION,
    }), encoding="utf-8")
    receipt = verify_archive(archive, config, audit_path=audit, build_outputs={binary.name: binary})
    assert receipt["fileCount"] == 7
    assert receipt["version"] == VERSION
    assert receipt["sha256"] == file_sha256(archive)
    assert receipt["verifiedBuildOutputs"][binary.name]["buildOutput"] == str(binary)
    assert receipt["assemblyChecks"] == ["native-version"]

    binary.write_bytes(b"wrong data")
    with pytest.raises(ValueError, match="differs from its build output"):
        verify_archive(archive, config, build_outputs={binary.name: binary})


@pytest.mark.parametrize(("kwargs", "error"), [
    ({"archive_version": "1.46.145"}, "differs between filename and manifest"),
    ({"manifest_changes": {"profile": "core"}}, "differs from configuration"),
    ({"omit": "tools/required.txt"}, "Required standard files are missing"),
    ({"alias": b"fake"}, "legacy core alias differs"),
    ({"member_changes": {"tools/required.txt": b"new"}}, "member size differs"),
    ({"member_changes": {"tools/required.txt": b"different due"}}, "member SHA-256 differs"),
    ({"extra_members": ("RenderDocBread/tools/unlisted.txt",)}, "member set differs"),
    ({"extra_members": ("RenderDocBread/rdcbread.EXE",)}, "case-colliding ZIP member"),
    ({"extra_members": ("RenderDocBread/../unlisted.txt",)}, "Unsafe ZIP member path"),
    ({"extra_members": ("RenderDocBread/tools/CON.txt",)}, "Unsafe ZIP member path"),
    ({"extra_members": ("RenderDocBread/RdcBread.exe/hidden",)}, "member used as a directory"),
    ({"extra_members": ("SomewhereElse/file",)}, "Unsafe ZIP member path"),
])
def test_verify_archive_rejects_invalid_artifacts(tmp_path, config, kwargs, error):
    archive = write_archive(tmp_path, config, **kwargs)
    with pytest.raises(ValueError, match=error):
        verify_archive(archive, config)


def test_verify_archive_rejects_checksum_for_different_filename(tmp_path, config):
    archive = write_archive(tmp_path, config)
    checksum_path(archive).write_text(f"{file_sha256(archive)}  different.zip\n", encoding="ascii")
    with pytest.raises(ValueError, match="differs from its companion checksum"):
        verify_archive(archive, config)
