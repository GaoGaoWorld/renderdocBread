"""Install the sealed Windows Shader toolchain into a local Development application."""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import tempfile

from restore_dependencies import DEPENDENCIES, REPO, child, load_lock, restore, sha


def matches(path: Path, record: dict) -> bool:
    return path.is_file() and path.stat().st_size == record["size"] and sha(path) == record["sha256"]


def deploy(application: Path) -> int:
    application = application.resolve(strict=True)
    if not (application / "replaylab/replaylab-runtime-manifest.json").is_file():
        raise ValueError("The Development application must have a deployed Bread runtime")
    archive = next(row for row in load_lock()["archives"] if row["id"] == "application-tools")
    source = restore(DEPENDENCIES, REPO / "replaylab/output/build-inputs/expanded", archive)
    prefix = "replaylab/tools/"
    records = [row for row in archive["files"] if row["path"].startswith(prefix)
               and not row["path"].startswith(prefix + "unpackers/")]

    missing = []
    for record in records:
        relative = record["path"]
        source_file = child(source, relative)
        target = child(application, relative)
        local_path = target.relative_to(application)
        for part in (local_path, *local_path.parents):
            candidate = application / part
            if candidate.is_symlink() or candidate.is_junction():
                raise ValueError(f"Shader tool must not redirect an installed path: {candidate}")
        if target.exists():
            if not matches(target, record):
                raise ValueError(f"Existing Shader tool differs from the sealed input: {target}")
        else:
            missing.append((record, source_file, target))

    installed = 0
    for record, source_file, target in missing:
        target.parent.mkdir(parents=True, exist_ok=True)
        with tempfile.NamedTemporaryFile(prefix=".shader-tool-", dir=target.parent, delete=False) as staging:
            pending = Path(staging.name)
        try:
            shutil.copy2(source_file, pending)
            if not matches(pending, record):
                raise ValueError(f"Staged Shader tool does not match the sealed input: {target}")
            try:
                pending.rename(target)
            except FileExistsError:
                if not matches(target, record):
                    raise ValueError(f"Shader tool changed during deployment: {target}")
            else:
                installed += 1
        finally:
            pending.unlink(missing_ok=True)
    print(f"Verified {len(records)} Development Shader tool files ({installed} installed).")
    return installed


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--application-directory", type=Path, required=True)
    deploy(parser.parse_args().application_directory)
