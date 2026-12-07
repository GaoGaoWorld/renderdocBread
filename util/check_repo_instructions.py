"""Check that AI clients share the repository's instruction index."""

import re
from pathlib import Path
from urllib.parse import unquote, urlsplit


ROOT = Path(__file__).resolve().parents[1]
NATIVE_IMPORTS = ("CLAUDE.md", "GEMINI.md")
LINKED_ENTRY_POINTS = (".github/copilot-instructions.md", ".cursor/rules/release-policy.mdc")
MARKDOWN_LINK = re.compile(r"\[[^\]\n]+\]\(\s*(<[^>\n]+>|[^()\s]+)")
FILE_IMPORT = re.compile(r"^@([^\s]+)\s*$", re.MULTILINE)
RULE_INDEX = re.compile(r"^## Repository rules[^\S\n]*\n(.*?)(?=^## |\Z)", re.MULTILINE | re.DOTALL)


def read_instruction(path):
    try:
        return path.read_text(encoding="utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{path}: repository instruction is not UTF-8") from exc


def local_targets(root, source, references):
    targets = set()
    for reference in references:
        url = urlsplit(reference.strip("<>"))
        if url.scheme or url.netloc or not url.path:
            continue
        target = (source.parent / unquote(url.path)).resolve()
        if not target.is_relative_to(root) or not target.exists():
            raise ValueError(f"{source.relative_to(root).as_posix()}: invalid local rule link {reference}")
        targets.add(target)
    return targets


def check_repo_instructions(root=ROOT):
    root = root.resolve()
    shared = root / "AGENTS.md"
    index = RULE_INDEX.search(read_instruction(shared))
    if index is None:
        raise ValueError("AGENTS.md: missing Repository rules index")
    topics = local_targets(root, shared, MARKDOWN_LINK.findall(index.group(1)))
    if not topics:
        raise ValueError("AGENTS.md: Repository rules index has no local rule links")

    for filename in NATIVE_IMPORTS + LINKED_ENTRY_POINTS:
        source = root / filename
        contents = read_instruction(source)
        pattern = FILE_IMPORT if filename in NATIVE_IMPORTS else MARKDOWN_LINK
        if shared not in local_targets(root, source, pattern.findall(contents)):
            raise ValueError(f"{filename}: missing shared AGENTS.md entry point")

    for topic in sorted(topics):
        if topic.is_file():
            read_instruction(topic)


def main():
    try:
        check_repo_instructions()
    except (OSError, ValueError) as exc:
        raise SystemExit(f"Repository instructions check failed: {exc}") from None
    print("Repository instruction entry points and rule index are valid.")


if __name__ == "__main__":
    main()
