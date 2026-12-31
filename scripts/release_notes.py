"""Prints the part of CHANGELOG.md about the version in CMakeLists.txt.

    python scripts/release_notes.py [tag]

Fails when that version has no entry, or when the tag is of another version.
"""
import re
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
version = re.search(r"project\(Ext4Windows VERSION ([\d.]+)",
                    (root / "CMakeLists.txt").read_text(encoding="utf-8")).group(1)
if len(sys.argv) > 1 and sys.argv[1] != "v" + version:
    sys.exit(f"The tag is {sys.argv[1]} but CMakeLists.txt says {version}")

changelog = (root / "CHANGELOG.md").read_text(encoding="utf-8")
entry = re.search(rf"^## \[{re.escape(version)}\][^\n]*\n(.*?)(?=^## \[|\Z)", changelog, re.M | re.S)
if not entry or not entry.group(1).strip():
    sys.exit(f"CHANGELOG.md has no entry for {version}")
sys.stdout.reconfigure(encoding="utf-8")
print(entry.group(1).strip())
