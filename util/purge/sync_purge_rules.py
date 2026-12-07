#!/usr/bin/env python3
"""Regenerate Bread AI's built-in dsh-purge rule snapshot from a local install.

Bread AI never reads dsh-purge at runtime. When the operator updates dsh-purge
and wants the new host-patch rules, run this script once; it writes
``purge_rules.py`` and ``purge_rules_snapshot.json`` beside the AgentHost. The
Bread AI boost switch then uses the new snapshot with no code change.

Usage:
    python util/purge/sync_purge_rules.py
    python util/purge/sync_purge_rules.py --package <dsh-purge-community dir>
"""

from __future__ import annotations

import argparse
import json
import os
import pprint
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_PACKAGE = Path.home() / ".dsh" / "profiles" / "desktop" / "node_modules" / "dsh-purge-community"
OUTPUT_PY = ROOT / "replaylab" / "src" / "replaylab_agent" / "purge_rules.py"
OUTPUT_JSON = ROOT / "replaylab" / "src" / "replaylab_agent" / "purge_rules_snapshot.json"


def export_patches(package: Path) -> dict:
    core = package / "lib" / "core.js"
    if not core.is_file():
        raise SystemExit(f"dsh-purge core not found: {core}")
    script = (
        "Promise.all([import('file:///" + core.as_posix() + "'),"
        "import('node:fs')]).then(([m,fs])=>{"
        "const a=(m.ALL_PATCHES||[]).map(p=>({id:p.id,name:p.name,desc:p.desc,layer:p.layer}));"
        "process.stdout.write(JSON.stringify(a));}).catch(e=>{console.error(e);process.exit(1)})"
    )
    proc = subprocess.run(
        ["node", "--input-type=module", "-e", script],
        capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=120,
        cwd=str(package),
    )
    if proc.returncode != 0:
        raise SystemExit("node export failed: " + (proc.stderr or proc.stdout)[-2000:])
    try:
        items = json.loads(proc.stdout)
    except ValueError as error:
        raise SystemExit(f"invalid patch export: {error}")
    version = "unknown"
    package_json = package / "package.json"
    if package_json.is_file():
        try:
            version = str(json.loads(package_json.read_text(encoding="utf-8-sig")).get("version") or "unknown")
        except (OSError, ValueError):
            pass
    return {"version": version, "items": items}


def render(payload: dict) -> tuple[str, str]:
    items = [
        {"id": int(item["id"]), "name": str(item["name"]),
         "desc": str(item["desc"]), "layer": str(item["layer"])}
        for item in payload["items"]
    ]
    source = (
        '"""Built-in snapshot of dsh-purge host patches (generated; do not hand edit).\n\n'
        "Bread AI does not depend on a DSH installation at runtime: the snapshot is shipped\n"
        "with the AgentHost and regenerated only when the operator chooses to sync a newer\n"
        "dsh-purge release. Regenerate with util/purge/sync_purge_rules.py.\n\"\"\"\n\n"
        f"PURGE_SNAPSHOT_VERSION = {payload['version']!r}\n"
        "PURGE_PATCHES = " + pprint.pformat(items, width=120, sort_dicts=False) +
        '\n\n__all__ = ["PURGE_SNAPSHOT_VERSION", "PURGE_PATCHES"]\n'
    )
    snapshot = json.dumps(
        {"version": payload["version"], "count": len(items), "items": items},
        ensure_ascii=False, indent=1,
    )
    return source, snapshot


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--package", default=str(DEFAULT_PACKAGE))
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    payload = export_patches(Path(args.package))
    source, snapshot = render(payload)
    if args.check:
        current = OUTPUT_PY.read_text(encoding="utf-8") if OUTPUT_PY.is_file() else ""
        if current != source:
            print("purge_rules.py is out of date; run without --check")
            return 1
        print("purge_rules.py is current")
        return 0
    OUTPUT_PY.write_text(source, encoding="utf-8")
    OUTPUT_JSON.write_text(snapshot, encoding="utf-8")
    print(f"synced {len(payload['items'])} patches from dsh-purge {payload['version']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
