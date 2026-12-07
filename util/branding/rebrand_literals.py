#!/usr/bin/env python3
"""Replace the legacy display name inside C++ string literals only.

Symbol names (``RenderDoc::Inst``), macros (``RENDERDOC_*``) and protocol
identifiers are intentionally untouched: renaming those would break the
codebase and the capture/replay ABI. Only text that can end up in a log,
message box, dialog or embedded module string is rebranded.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SEARCH_ROOTS = ["renderdoc", "renderdoccmd", "renderdocshim", "qrenderdoc"]
SKIP_PARTS = {".git", "3rdparty", "third_party", "output", "x64", "dist", "tests",
              "translations"}
OLD = "RenderDoc"
NEW = "BreadUltra"


def rewrite_literals(text: str) -> tuple[str, int]:
    out: list[str] = []
    in_string = False
    in_char = False
    escape = False
    i = 0
    replacements = 0
    while i < len(text):
        ch = text[i]
        if in_string:
            if escape:
                escape = False
                out.append(ch)
                i += 1
                continue
            if ch == "\\":
                escape = True
                out.append(ch)
                i += 1
                continue
            if ch == '"':
                in_string = False
                out.append(ch)
                i += 1
                continue
            if text.startswith(OLD, i):
                out.append(NEW)
                replacements += 1
                i += len(OLD)
                continue
            out.append(ch)
            i += 1
            continue
        if in_char:
            if escape:
                escape = False
            elif ch == "\\":
                escape = True
            elif ch == "'":
                in_char = False
            out.append(ch)
            i += 1
            continue
        if ch == '"':
            in_string = True
        elif ch == "'":
            in_char = True
        out.append(ch)
        i += 1
    return "".join(out), replacements


def iter_files() -> list[Path]:
    files: list[Path] = []
    for rel in SEARCH_ROOTS:
        root = ROOT / rel
        if not root.exists():
            continue
        for path in root.rglob("*"):
            if not path.is_file() or path.suffix.lower() not in (".cpp", ".h", ".c"):
                continue
            parts = {p.lower() for p in path.relative_to(ROOT).parts}
            if parts & SKIP_PARTS:
                continue
            files.append(path)
    return files


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--apply", action="store_true")
    args = parser.parse_args()
    total = 0
    touched = 0
    for path in iter_files():
        try:
            text = path.read_text(encoding="utf-8")
        except UnicodeDecodeError:
            continue
        updated, count = rewrite_literals(text)
        if not count:
            continue
        total += count
        touched += 1
        print(f"{path.relative_to(ROOT)}: {count}")
        if args.apply:
            path.write_text(updated, encoding="utf-8")
    print(f"{touched} file(s), {total} literal replacement(s)"
          f"{' applied' if args.apply else ' pending'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
