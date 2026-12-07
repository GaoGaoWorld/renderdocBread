#!/usr/bin/env python3
"""Repair identifiers accidentally rewritten outside string literals.

The first literal-rebrand pass tracked quotes without understanding comments,
so a quotation mark inside a comment could flip its state and let it rewrite
``RenderDoc::Inst`` in code. This pass walks C/C++ with a real lexer and puts
back every occurrence that is *outside* a string/character literal.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ROOTS = ["renderdoc", "renderdoccmd", "renderdocshim", "qrenderdoc"]
SKIP_PARTS = {".git", "3rdparty", "third_party", "output", "x64", "dist", "tests",
              "translations"}
NEW = "BreadUltra"
OLD = "RenderDoc"


def repair(text: str) -> tuple[str, int]:
    out: list[str] = []
    i = 0
    n = len(text)
    state = "code"
    raw_delim = ""
    fixed = 0
    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if state == "code":
            if ch == "/" and nxt == "/":
                state = "line"
                out.append("//")
                i += 2
                continue
            if ch == "/" and nxt == "*":
                state = "block"
                out.append("/*")
                i += 2
                continue
            if ch == "R" and nxt == '"':
                # raw string: R"delim(...)delim"
                end_delim = text.find("(", i + 2)
                if end_delim != -1 and end_delim - (i + 2) <= 16:
                    raw_delim = text[i + 2:end_delim]
                    out.append(text[i:end_delim + 1])
                    i = end_delim + 1
                    state = "raw"
                    continue
            if ch == '"':
                state = "string"
                out.append(ch)
                i += 1
                continue
            if ch == "'":
                state = "char"
                out.append(ch)
                i += 1
                continue
            if text.startswith(NEW, i):
                prev_ok = i == 0 or not (text[i - 1].isalnum() or text[i - 1] == "_")
                after = text[i + len(NEW):i + len(NEW) + 1]
                next_ok = after == "" or not (after.isalnum() or after == "_")
                if prev_ok and next_ok:
                    out.append(OLD)
                    fixed += 1
                    i += len(NEW)
                    continue
            out.append(ch)
            i += 1
            continue

        if state == "line":
            out.append(ch)
            if ch == "\n":
                state = "code"
            i += 1
            continue

        if state == "block":
            out.append(ch)
            if ch == "*" and nxt == "/":
                out.append("/")
                i += 2
                state = "code"
                continue
            i += 1
            continue

        if state == "raw":
            marker = ")" + raw_delim + '"'
            if text.startswith(marker, i):
                out.append(marker)
                i += len(marker)
                state = "code"
                continue
            out.append(ch)
            i += 1
            continue

        # string / char
        out.append(ch)
        if ch == "\\" and i + 1 < n:
            out.append(text[i + 1])
            i += 2
            continue
        if (state == "string" and ch == '"') or (state == "char" and ch == "'"):
            state = "code"
        i += 1
    return "".join(out), fixed


def iter_files() -> list[Path]:
    files: list[Path] = []
    for rel in ROOTS:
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
        if NEW not in text:
            continue
        updated, count = repair(text)
        if not count:
            continue
        total += count
        touched += 1
        print(f"{path.relative_to(ROOT)}: {count}")
        if args.apply:
            path.write_text(updated, encoding="utf-8")
    print(f"{touched} file(s), {total} identifier(s) to restore"
          f"{' applied' if args.apply else ' pending'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
