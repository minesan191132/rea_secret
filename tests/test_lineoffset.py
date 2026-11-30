"""test_lineoffset.py - error lines in fallback mode match the source.

The fallback spawn wrapper (executor/env.cpp::WrapForSpawn) prepends one line
to the source, which used to shift every reported line number by +1. The
correction lives in executor/errline.h; this builds tests/lineoffset.cpp
against that header and runs its assertions.

    python tests/test_lineoffset.py [--no-build]
"""

import argparse
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
EXE = os.path.join(BUILD, "lineoffset.exe")

GXX = r"C:\msys64\ucrt64\bin\g++.exe"
if not os.path.exists(GXX):
    GXX = "g++"


def build():
    os.makedirs(BUILD, exist_ok=True)
    r = subprocess.run(
        [GXX, "-O2", "-static", "-static-libgcc", "-static-libstdc++",
         "-I" + os.path.join(ROOT, "executor"),
         os.path.join("tests", "lineoffset.cpp"), "-o", os.path.join("build", "lineoffset.exe")],
        cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit("lineoffset.exe build failed:\n" + r.stdout + r.stderr)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true")
    args = ap.parse_args()

    if not args.no_build:
        build()

    r = subprocess.run([EXE], cwd=ROOT, capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    print(out)
    if r.returncode != 0 or "PASS" not in out:
        sys.exit("\nFAIL - error line numbers are not corrected")
    print("\nPASS - fallback-mode error lines match the unwrapped source")


if __name__ == "__main__":
    main()
