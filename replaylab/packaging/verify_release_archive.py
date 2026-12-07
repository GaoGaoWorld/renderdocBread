"""Verify a standard portable ZIP and its SHA-256 companion without extracting it."""
from __future__ import annotations

import argparse
from collections.abc import Mapping
import hashlib
import json
from pathlib import Path, PurePosixPath, PureWindowsPath
import re
import stat
import zipfile

from release_policy import CONFIG_PATH, load_policy

RUNTIME_MANIFEST = "replaylab/replaylab-runtime-manifest.json"
SHA256 = re.compile(r"[a-f0-9]{64}")
INVALID_WIN32_CHAR = re.compile(r'[\x00-\x1f<>:"\\|?*]')
DOS_DIRECTORY_OR_REPARSE = 0x10 | 0x400


def require(condition, message):
    if not condition:
        raise ValueError(message)


def file_sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def safe_relative_name(name):
    return isinstance(name, str) and all(
        part not in ("", ".", "..")
        and part == part.rstrip(". ")
        and INVALID_WIN32_CHAR.search(part) is None
        and not PureWindowsPath(part).is_reserved()
        for part in name.split("/")
    )


def member_index(package, prefix):
    by_name = {}
    casefold_paths = set()
    for member in package.infolist():
        name = member.orig_filename
        require(name == member.filename and name.startswith(prefix) and safe_relative_name(name),
                f"Unsafe ZIP member path: {name!r}")
        mode = stat.S_IFMT(member.external_attr >> 16)
        require(not member.is_dir() and not (member.external_attr & DOS_DIRECTORY_OR_REPARSE)
                and mode in (0, stat.S_IFREG) and not (member.flag_bits & 1),
                f"ZIP member is not an ordinary unencrypted file: {name!r}")
        folded = name.casefold()
        require(folded not in casefold_paths, f"Duplicate or case-colliding ZIP member: {name!r}")
        by_name[name] = member
        casefold_paths.add(folded)

    directories = {}
    for name in by_name:
        for parent in PurePosixPath(name).parents:
            if parent == PurePosixPath("."):
                break
            directory = parent.as_posix()
            folded = directory.casefold()
            require(folded not in casefold_paths, f"ZIP member used as a directory: {directory!r}")
            require(directories.setdefault(folded, directory) == directory,
                    f"Case-colliding ZIP directory: {directory!r}")
    return by_name


def manifest_file_index(manifest, manifest_name):
    records = manifest.get("files")
    require(isinstance(records, list), "Package manifest has no file list")
    by_name = {}
    casefold_paths = {manifest_name.casefold()}
    for record in records:
        require(isinstance(record, dict), "Manifest file record must be an object")
        name = record.get("path")
        require(safe_relative_name(name), f"Unsafe manifest file path: {name!r}")
        folded = name.casefold()
        require(folded not in casefold_paths, f"Duplicate or case-colliding manifest file: {name!r}")
        size = record.get("size")
        checksum = record.get("sha256")
        require(type(size) is int and size >= 0
                and isinstance(checksum, str) and SHA256.fullmatch(checksum),
                f"Invalid size or SHA-256 in manifest: {name!r}")
        casefold_paths.add(folded)
        by_name[name] = record
    return by_name


def verify_archive(
    archive: Path,
    config: dict,
    *,
    audit_path: Path | None = None,
    build_outputs: Mapping[str, Path] | None = None,
) -> dict:
    """Return a receipt only after every final ZIP member matches the manifest."""
    archive = archive.resolve(strict=True)
    layout = config["portableLayout"]
    update = config["autoUpdate"]
    prefix = layout["archiveRoot"] + "/"
    manifest_name = layout["manifestFile"]
    checksum = archive.with_name(archive.name + update["checksumSuffix"])
    archive_hash = file_sha256(archive)
    require(checksum.read_text(encoding="ascii").splitlines() == [f"{archive_hash}  {archive.name}"],
            "ZIP SHA-256 or filename differs from its companion checksum")

    with zipfile.ZipFile(archive) as package:
        members = member_index(package, prefix)
        manifest_path = prefix + manifest_name
        require(manifest_path in members, f"Missing release manifest: {manifest_path}")
        manifest_bytes = package.read(members[manifest_path])
        manifest = json.loads(manifest_bytes)
        require(isinstance(manifest, dict)
                and manifest.get("schema") == update["manifestSchema"]
                and manifest.get("product") == config["product"]
                and manifest.get("platform") == config["platform"]
                and manifest.get("profile") == update["profile"],
                "Release manifest schema, product, platform or profile differs from configuration")
        version = manifest.get("breadVersion")
        versioning = manifest.get("versioning")
        require(isinstance(version, str) and re.fullmatch(update["versionPattern"], version)
                and isinstance(versioning, dict) and versioning.get("version") == version
                and archive.name == update["archiveTemplate"].format(version=version),
                "Release version differs between filename and manifest")

        records = manifest_file_index(manifest, manifest_name)
        require(set(members) == {prefix + name for name in records} | {manifest_path},
                "ZIP member set differs from the manifest")
        legacy_core = layout["legacyCoreAlias"]
        required = set(config["requiredFiles"]) | {
            layout["launcherExecutable"], layout["mainExecutable"], layout["portableMarker"],
            legacy_core["path"], legacy_core["source"], RUNTIME_MANIFEST,
        }
        missing = required.difference(records)
        require(not missing, f"Required standard files are missing: {', '.join(sorted(missing))}")
        alias, core = records[legacy_core["path"]], records[legacy_core["source"]]
        require(alias["size"] == core["size"] and alias["sha256"] == core["sha256"],
                "The legacy core alias differs from the current core")
        for name, record in records.items():
            member = members[prefix + name]
            require(member.file_size == record["size"], f"ZIP member size differs: {name}")
            with package.open(member) as stream:
                actual = hashlib.file_digest(stream, "sha256").hexdigest()
            require(actual == record["sha256"], f"ZIP member SHA-256 differs: {name}")

        runtime_manifest = json.loads(package.read(prefix + RUNTIME_MANIFEST))
        require(isinstance(runtime_manifest, dict), "Frozen runtime manifest must be an object")
        source_hash = runtime_manifest.get("sourceInputsSha256")
        require(isinstance(source_hash, str) and SHA256.fullmatch(source_hash)
                and runtime_manifest.get("version") == version,
                "Frozen runtime version or source fingerprint is invalid")

    receipt = {
        "schema": "bread-zip-verification/v1",
        "ok": True,
        "archive": str(archive),
        "archiveBytes": archive.stat().st_size,
        "sha256": archive_hash,
        "checksumFile": str(checksum),
        "product": manifest["product"],
        "platform": manifest["platform"],
        "profile": manifest["profile"],
        "version": version,
        "versioning": versioning,
        "manifestSha256": hashlib.sha256(manifest_bytes).hexdigest(),
        "sourceInputsSha256": source_hash,
        "fileCount": len(records),
        "extractedBytes": sum(record["size"] for record in records.values()) + len(manifest_bytes),
        "files": manifest["files"],
        "checks": ["archive-sha256", "exact-safe-unique-member-set", "member-sizes-and-sha256",
                   "standard-release-inventory", "legacy-core-alias", "frozen-runtime-source-fingerprint"],
    }
    if audit_path is not None:
        audit_path = audit_path.resolve(strict=True)
        audit = json.loads(audit_path.read_text(encoding="utf-8-sig"))
        require(isinstance(audit, dict) and audit.get("schema") == "bread-package-audit/v1"
                and audit.get("mode") == "package" and audit.get("passed") is True
                and audit.get("checks"), "The assembly audit did not record successful package checks")
        for field in ("product", "platform", "profile", "fileCount", "sourceInputsSha256"):
            require(audit.get(field) == receipt[field], f"Release archive differs from assembly audit: {field}")
        require(audit.get("breadVersion") == version, "Release version differs from assembly audit")
        receipt.update(assemblyAudit=str(audit_path), assemblyChecks=audit["checks"])
        receipt["checks"].append("assembly-audit")

    if build_outputs:
        verified = {}
        for name, output in build_outputs.items():
            require(name in records, f"Build output does not identify a release file: {name}")
            record = records[name]
            path = output.resolve(strict=True)
            require(path.stat().st_size == record["size"] and file_sha256(path) == record["sha256"],
                    f"Packaged binary differs from its build output: {name}")
            verified[name] = {**record, "buildOutput": str(path)}
        receipt["verifiedBuildOutputs"] = verified
        receipt["checks"].append("packaged-binaries-match-build-outputs")

    return receipt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, required=True)
    parser.add_argument("--config", type=Path, default=CONFIG_PATH)
    parser.add_argument("--audit", type=Path)
    parser.add_argument("--output", type=Path, help="Write a new JSON verification receipt")
    parser.add_argument("--binary", action="append", default=[], metavar="ZIP_PATH=BUILD_OUTPUT")
    args = parser.parse_args()
    build_outputs = {}
    for pair in args.binary:
        name, separator, path = pair.partition("=")
        if not separator or not name or not path or name in build_outputs:
            parser.error(f"Expected a unique ZIP_PATH=BUILD_OUTPUT mapping: {pair!r}")
        build_outputs[name] = Path(path)
    try:
        config = load_policy(args.config)
        receipt = verify_archive(args.archive, config, audit_path=args.audit, build_outputs=build_outputs)
        if args.output:
            with args.output.open("x", encoding="utf-8") as stream:
                json.dump(receipt, stream, ensure_ascii=False, indent=2)
                stream.write("\n")
    except (OSError, ValueError, KeyError, TypeError, zipfile.BadZipFile) as error:
        parser.exit(1, f"Release verification failed: {error}\n")
    print(f"Verified {receipt['fileCount']} files in {receipt['archive']}")
    print(f"SHA-256: {receipt['sha256']}")


if __name__ == "__main__":
    main()
