#!/usr/bin/env python3
"""String-obfuscation test (docs/ROADMAP.md item on static identifiers).

    python tests/test_strings.py [--no-build]

Static part - what a byte scan of build\\executor.dll must NOT find:
  * zaka / Zaka / __zaka_genv / @zaka_loadstring / Zaka Executor / zaka>
  * executor.dll (image name lives in the export directory, so a non-empty
    export table is checked as well)
  * docs/FINDING_SIGS.md, the config folder name, the log/banner phrases

Dynamic part - what still has to work after encryption:
  * the DLL maps into the host, comes up and *decrypts* its banner and help
    text at run time (the plaintext is only in the running process)

Exit code 0 = every check passed.
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
TESTDIR = os.path.join(tempfile.gettempdir(), "zaka_test")
BEAT = os.path.join(TESTDIR, "host.beat")
INJECTOR = os.path.join(BUILD, "zaka-injector.exe")
HOST = os.path.join(BUILD, "host.exe")
DLL = os.path.join(BUILD, "executor.dll")

MINGW = r"C:\msys64\ucrt64\bin"

# Must not appear anywhere in the image.
FORBIDDEN = (
    b"zaka",
    b"Zaka",
    b"__zaka_genv",
    b"@zaka_loadstring",
    b"Zaka Executor",
    b"FINDING_SIGS",
    b"docs/ROADMAP",
)

# Plaintext the running DLL has to rebuild at run time (banner + help text;
# neither can be produced by the host itself).
RUNTIME_MARKERS = ("Zaka Executor 1.2", "exec <file.lua>")


def sh(args, **kw):
    return subprocess.run(args, capture_output=True, text=True, **kw)


def build():
    if os.path.isdir(MINGW):
        os.environ["PATH"] = MINGW + os.pathsep + os.environ.get("PATH", "")
    if shutil.which("g++") is None:
        sys.exit("g++ not found on PATH (install MinGW-w64)")
    for src, out, extra in (
        (os.path.join("tests", "minimal.cpp"), "build/minimal.dll", ["-shared"]),
        (os.path.join("tests", "host.cpp"), "build/host.exe", ["-lpsapi"]),
    ):
        r = sh(["g++", "-O2", "-static", "-static-libgcc", "-static-libstdc++", *extra,
                src, "-o", out], cwd=ROOT)
        if r.returncode:
            sys.exit(f"{out} build failed:\n{r.stdout}{r.stderr}")
    r = sh(["cmd", "/c", "build.bat"], cwd=ROOT)
    if r.returncode:
        sys.exit("build.bat failed:\n" + r.stdout + r.stderr)


def scan(data, failures):
    for token in FORBIDDEN:
        if token in data:
            # show the first readable window around the hit
            i = data.index(token)
            window = data[max(0, i - 24):i + 48]
            preview = "".join(chr(c) if 32 <= c < 127 else "." for c in window)
            failures.append(f"static string {token!r} present: ...{preview}...")


def export_directory_rva(data):
    """RVA of the PE export directory, 0 when the image exports nothing."""
    if data[:2] != b"MZ":
        return 0
    (e_lfanew,) = struct.unpack_from("<I", data, 0x3C)
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        return 0
    opt = e_lfanew + 4 + 20  # file header is 20 bytes
    (export_rva, _) = struct.unpack_from("<II", data, opt + 112)  # data dir[0]
    return export_rva


def run_dynamic(failures):
    zaka = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Zaka")
    os.makedirs(zaka, exist_ok=True)
    ini = os.path.join(zaka, "z.ini")
    try:
        with open(ini, "r", encoding="utf-8") as f:
            backup = f.read()
    except OSError:
        backup = ""
    with open(ini, "w", encoding="utf-8") as f:
        f.write("console=1\nlog=z_obf.log\ncmd=z_obf.cmd\n")

    host = subprocess.Popen(
        [HOST], cwd=BUILD, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1)
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in host.stdout],
                     daemon=True).start()
    try:
        t0 = time.time()
        while not os.path.exists(BEAT) and time.time() - t0 < 10:
            time.sleep(0.1)

        r = sh([INJECTOR, DLL, "--pid", str(host.pid), "--method", "manualmap"],
               cwd=ROOT, timeout=60)
        if r.returncode != 0:
            failures.append(f"injector exit code {r.returncode}")
            print(r.stdout, end="")
            return

        text = ""
        t0 = time.time()
        while time.time() - t0 < 25:
            try:
                host.stdin.write("help\n")
                host.stdin.flush()
            except OSError:
                failures.append("host stdin closed (crashed?)")
                break
            time.sleep(0.4)
            text = "".join(out)
            if all(m in text for m in RUNTIME_MARKERS):
                break

        print("--- decrypted output seen by the target " + "-" * 24)
        print(text[-1500:])
        for marker in RUNTIME_MARKERS:
            if marker not in text:
                failures.append(f"run-time output missing {marker!r} "
                                 "(decryption broken or DLL never started)")
        if host.poll() is not None:
            failures.append(f"host died (exit={host.poll()})")
    finally:
        try:
            host.stdin.write("quit\n")
            host.stdin.flush()
        except Exception:
            pass
        try:
            host.wait(timeout=5)
        except Exception:
            host.kill()
        try:
            if backup:
                with open(ini, "w", encoding="utf-8") as f:
                    f.write(backup)
            else:
                os.remove(ini)
        except OSError:
            pass
        for p in (BEAT,):
            try:
                os.remove(p)
            except OSError:
                pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--static-only", action="store_true",
                    help="skip the inject-and-run part")
    args = ap.parse_args()

    if not args.no_build:
        build()

    failures = []
    try:
        with open(DLL, "rb") as f:
            data = f.read()
    except OSError as e:
        sys.exit(f"cannot read {DLL}: {e}")

    print(f"--- static scan of {os.path.relpath(DLL, ROOT)} "
          f"({len(data)} bytes) " + "-" * 20)
    scan(data, failures)

    rva = export_directory_rva(data)
    if rva:
        failures.append(f"export directory present (RVA 0x{rva:x}): image name "
                        "and symbol names are readable")
        print("  export directory: present")
    else:
        print("  export directory: none")

    for token in FORBIDDEN:
        if token in data:
            print(f"  FOUND   {token!r}")
        else:
            print(f"  clean   {token!r}")

    if not args.static_only:
        print("--- run-time check " + "-" * 40)
        run_dynamic(failures)

    print()
    if failures:
        print("FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("PASS - no identifying strings in the image, banner rebuilt at run time")
    return 0


if __name__ == "__main__":
    sys.exit(main())
