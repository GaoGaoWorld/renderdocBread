#!/usr/bin/env python3
"""Apply the BreadUltra product identity to source, project and runtime files.

The migration is deliberately a byte-preserving text replacement pass so the
same mapping can be re-run (and audited) after an upstream sync.  Binary/UTF-16
resources are decoded and re-encoded in their original encoding.

Usage:
    python util/branding/apply_identity.py --check
    python util/branding/apply_identity.py --apply
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# Longest-first: every entry is applied in order so a shorter token never
# partially consumes a longer file name.
IDENTITY_RULES: list[tuple[str, str]] = [
    ("BreadUltra.package.json", "BreadUltra.package.json"),
    ("RenderDocBread-", "BreadUltra-"),
    ("RenderDocBread.portable", "BreadUltra.portable"),
    ("RenderDocBread/ui", "BreadUltra/ui"),
    ("renderdocbread.exe", "breadultra.exe"),
    ("rdcbread.exe", "breadultra.exe"),
    ("RdcBread.exe", "BreadUltra.exe"),
    ("RdcBread", "BreadUltra"),
    ("RenderDocBread", "BreadUltra"),
    ("render_soco_docshim", "BreadShim"),
    ("render_soco_doccmd", "BreadLaunch"),
    ("rdc_shim64.dll", "BreadShim64.dll"),
    ("rdc_shim32.dll", "BreadShim32.dll"),
    ("rdc_shim", "BreadShim"),
    ("rdc_replay__replay__marker", "BreadCore__replay__marker"),
    ("rdc_replay.json", "BreadCore.json"),
    ("rdc_replay.dll", "BreadCore.dll"),
    ("rdc_replay", "BreadCore"),
    ("rdc_capture.json", "BreadCapture.json"),
    ("rdc_capture.dll", "BreadCapture.dll"),
    ("rdc_capture", "BreadCapture"),
    ("rdc_cmd.exe", "BreadLaunch.exe"),
    ("rdc_cmd", "BreadLaunch"),
    ("VK_LAYER_RDC_Capture", "VK_LAYER_Bread_Capture"),
    ("ENABLE_VULKAN_RDC_CAPTURE", "ENABLE_VULKAN_BREAD_CAPTURE"),
    (r"Local\\RdcInjectInit_", r"Local\\BreadHandoff_"),
    ("RdcInjectInit_", "BreadHandoff_"),
    ("RenderDoc_FirstTargetControlPort = 38920", "RenderDoc_FirstTargetControlPort = 47100"),
]

# Never rewrite Python module names or protocol/storage identifiers that are
# imported by path.
PROTECTED_TOKENS = ("rdc_replay_identity", "rdc_project_index", "rdc_shader_inventory_cache")

SOURCE_SUFFIXES = {
    ".py",
    ".h",
    ".hh",
    ".hpp",
    ".c",
    ".cc",
    ".cpp",
    ".cxx",
    ".rc",
    ".ui",
    ".vcxproj",
    ".sln",
    ".ps1",
    ".cmd",
    ".bat",
    ".json",
    ".yaml",
    ".yml",
}

SOURCE_ROOTS = [
    "renderdoc",
    "renderdoccmd",
    "renderdocshim",
    "qrenderdoc",
    "replaylab/mcp_host/src",
    "replaylab/packaging",
    "replaylab/renderdoc_mcp_bridge",
    "replaylab/src/replaylab_agent",
    "util",
    "scripts",
]

EXCLUDED_PARTS = {
    ".git",
    "output",
    "x64",
    "dist",
    "third_party",
    "3rdparty",
    "fixture",
    "node_modules",
    "__pycache__",
    "tests",
}

EXCLUDED_NAMES = {
    "apply_identity.py",
}


def _decode(raw: bytes) -> tuple[str, str]:
    if raw.startswith(b"\xff\xfe") or raw.startswith(b"\xfe\xff"):
        return raw.decode("utf-16"), "utf-16"
    if raw.startswith(b"\xef\xbb\xbf"):
        return raw.decode("utf-8-sig"), "utf-8-sig"
    try:
        return raw.decode("utf-8"), "utf-8"
    except UnicodeDecodeError:
        return raw.decode("latin-1"), "latin-1"


def _encode(text: str, encoding: str) -> bytes:
    if encoding == "utf-8-sig":
        return b"\xef\xbb\xbf" + text.encode("utf-8")
    return text.encode(encoding)


# Lines that intentionally keep a legacy spelling (backward-compatible reads or
# migration fallbacks) must survive re-running this tool.
PROTECTED_LINE_MARKERS = ("i18n-ignore: legacy", "identity-keep")


def _apply_rules(text: str) -> tuple[str, list[tuple[str, str, int]]]:
    hits: list[tuple[str, str, int]] = []
    out_lines: list[str] = []
    for line in text.splitlines(keepends=True):
        if any(marker in line for marker in PROTECTED_LINE_MARKERS):
            out_lines.append(line)
            continue
        for old, new in IDENTITY_RULES:
            if old not in line:
                continue
            skip = False
            for token in PROTECTED_TOKENS:
                if old in token and line.count(token) == line.count(old):
                    skip = True
                    break
            if skip:
                continue
            count = line.count(old)
            line = line.replace(old, new)
            hits.append((old, new, count))
        out_lines.append(line)
    return "".join(out_lines), hits


def iter_files() -> list[Path]:
    seen: list[Path] = []
    for rel in SOURCE_ROOTS:
        root = ROOT / rel
        if not root.exists():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in SOURCE_SUFFIXES:
                continue
            if path.name in EXCLUDED_NAMES:
                continue
            parts = {p.lower() for p in path.relative_to(ROOT).parts}
            if parts & EXCLUDED_PARTS:
                continue
            seen.append(path)
    for name in ("build-dev.ps1", "PACKAGE_BREADULTRA.cmd", "renderdoc.sln",
                 "CLAUDE.md", "AGENTS.md", "README.md"):
        candidate = ROOT / name
        if candidate.exists():
            seen.append(candidate)
    return sorted(set(seen))


def main() -> int:
    parser = argparse.ArgumentParser()
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--check", action="store_true", help="Report remaining legacy identities")
    mode.add_argument("--apply", action="store_true", help="Rewrite legacy identities")
    parser.add_argument("--json", action="store_true", help="Machine readable output")
    args = parser.parse_args()

    changed: list[dict] = []
    for path in iter_files():
        raw = path.read_bytes()
        text, encoding = _decode(raw)
        updated, hits = _apply_rules(text)
        if not hits:
            continue
        rel = str(path.relative_to(ROOT)).replace("\\", "/")
        changed.append({"file": rel, "hits": hits})
        if args.apply:
            path.write_bytes(_encode(updated, encoding))

    report = {
        "mode": "apply" if args.apply else "check",
        "file_count": len(changed),
        "files": changed,
    }
    if args.json:
        print(json.dumps(report, indent=2, ensure_ascii=False))
    else:
        for entry in changed:
            summary = ", ".join(f"{old}->{new} x{count}" for old, new, count in entry["hits"])
            print(f"{entry['file']}: {summary}")
        print(f"\n{len(changed)} file(s) {'rewritten' if args.apply else 'still contain legacy identities'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
