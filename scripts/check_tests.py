"""Run all tests and fail if a function was never executed by them.

Covers the C++ in src/ and the JavaScript in assets/gui.html.

Usage: python scripts/check_tests.py <Debug build folder> [--update]

Functions that had no test when this check was created are listed in
tests/untested.txt. The check also fails when a listed function is now tested
or gone, so the list only gets shorter. --update rewrites the list.

Being executed does not prove a function is right: the test must still check
the result.
"""

import os
import re
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LIST = ROOT / "tests" / "untested.txt"
HEADER = """\
# Functions no test runs yet. Do not add to this list: write a test.
# Checked by scripts/check_tests.py
"""


def visual_studio_file(pattern):
    vswhere = Path(os.environ["ProgramFiles(x86)"], "Microsoft Visual Studio", "Installer", "vswhere.exe")
    found = subprocess.run([vswhere, "-products", "*", "-latest", "-find", pattern],
                           capture_output=True, text=True, check=True).stdout.splitlines()
    if not found:
        sys.exit(f"Not found in Visual Studio: {pattern}")
    return found[0]


def measure(build):
    """Run ctest and return {"src/file.cpp function": was it executed}."""
    ctest = visual_studio_file(r"**\\CMake\\bin\\ctest.exe")
    coverage = visual_studio_file(r"**\\Microsoft.CodeCoverage.Console.exe")
    report = build / "coverage.xml"
    report.unlink(missing_ok=True)
    page_report = build / "coverage_js.txt"  # written by tests/test_gui.cpp
    page_report.unlink(missing_ok=True)
    subprocess.run([coverage, "collect", "--nologo", "--output", report, "--output-format", "cobertura",
                    ctest, "--test-dir", build / "tests", "--output-on-failure", "-j", "4"],
                   check=True, env={**os.environ, "EXT4W_JS_COVERAGE": str(page_report)})

    functions = {}
    for item in ET.parse(report).iter("class"):
        path = Path(item.get("filename"))
        if ROOT / "src" not in path.parents:
            continue
        for method in item.iter("method"):
            owner = item.get("name").replace("`anonymous namespace'", "").strip(".:")
            name = method.get("name").split(" ")[-1]  # drop the return type
            if "lambda" in owner + name:
                continue  # part of the function around it
            key = f"{path.relative_to(ROOT).as_posix()} {name}"
            run = any(line.get("hits") != "0" for line in method.iter("line"))
            functions[key] = functions.get(key, False) or run

    page = (ROOT / "assets" / "gui.html").read_text(encoding="utf-8")
    ran = set(page_report.read_text(encoding="utf-8").split()) if page_report.exists() else set()
    for name in re.findall(r"function ([\w$]+)\(", page):
        functions[f"assets/gui.html {name}"] = name in ran
    return functions


def main():
    args = [a for a in sys.argv[1:] if a != "--update"]
    if len(args) != 1:
        sys.exit(__doc__)
    functions = measure(Path(args[0]).resolve())

    # A source file that no test program contains would go unnoticed
    seen = {key.split(" ")[0] for key in functions}
    for path in (ROOT / "src").rglob("*.cpp"):
        name = path.relative_to(ROOT).as_posix()
        if name not in seen:
            functions[name + " *"] = False

    untested = {key for key, run in functions.items() if not run}
    if "--update" in sys.argv:
        LIST.write_text(HEADER + "".join(key + "\n" for key in sorted(untested)), encoding="utf-8")
    known = {line for line in LIST.read_text(encoding="utf-8").splitlines() if line and line[0] != "#"}

    for key in sorted(untested - known):
        print(f"NO TEST      {key}")
    for key in sorted(known - untested):
        print(f"REMOVE LINE  {key} (tested now, or gone)")
    print(f"{len(functions) - len(untested)} of {len(functions)} functions are run by tests, "
          f"{len(untested)} are not.")
    sys.exit(1 if untested != known else 0)


if __name__ == "__main__":
    main()
