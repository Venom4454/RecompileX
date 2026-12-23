#!/usr/bin/env python3
import pathlib
import re
import sys
import urllib.parse

root = pathlib.Path(__file__).resolve().parents[2]
readmes = [root / "README.md", root / "docs/upstream/README.md", *sorted((root / "docs/upstream/translations").glob("README.*.md"))]
description = "Native PS5-to-ARM64 game recompilation for iOS. Convert games entirely on your iPhone, resume interrupted conversions, and play supported titles natively through RecompileX and LiveContainer. No game uploads or cloud compilation required."
root_readme = (root / "README.md").read_text(encoding="utf-8")
if description not in root_readme or "Recompile locally. Play natively." not in root_readme:
    sys.exit("RecompileX README is missing its repository description or official tagline")
if "docs/assets/branding/recompilex-logo.webp" not in root_readme or "docs/assets/gameplay/dreaming-sarah-gameplay.webp" not in root_readme or "docs/assets/gameplay/dreaming-sarah-menu.png" not in root_readme:
    sys.exit("RecompileX README is missing supplied branding or gameplay screenshots")

for readme in readmes:
    text = readme.read_text(encoding="utf-8")
    targets = [match.group(1) for match in re.finditer(r"!?\[[^\]]*\]\(([^)]+)\)", text)]
    targets.extend(match.group(1) for match in re.finditer(r"<img\b[^>]*\bsrc=[\"']([^\"']+)[\"']", text, re.IGNORECASE))
    for target in targets:
        target = target.strip().split()[0].strip("<>")
        if target.startswith(("https://", "http://", "mailto:", "data:")) or target.startswith("#"):
            continue
        relative = urllib.parse.unquote(target.split("#", 1)[0])
        if not relative:
            continue
        resolved = (readme.parent / relative).resolve()
        if not resolved.exists():
            sys.exit(f"unresolved README link in {readme.relative_to(root)}: {target}")

for readme in sorted((root / "docs/upstream/translations").glob("README.*.md")):
    first_line = readme.read_text(encoding="utf-8").splitlines()[0]
    match = re.search(r"\[English\]\(([^)]+)\)", first_line)
    if not match or (readme.parent / match.group(1)).resolve() != (root / "docs/upstream/README.md").resolve():
        sys.exit(f"upstream translation points to the wrong English README: {readme.relative_to(root)}")

print(f"RecompileX and archived upstream README links passed: {len(readmes)} files")
