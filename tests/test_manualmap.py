#!/usr/bin/env python3
"""Manual-map acceptance test (docs/ROADMAP.md item P0-1).

    python tests/test_manualmap.py [--method manualmap] [--dll build\\minimal.dll]

Steps:
  1. build host.exe + minimal.dll (unless --no-build)
  2. start the host, wait for its heartbeat file
  3. inject with the requested method
  4. check:
       * injector exit code 0
       * minimal.log written: attached/ctor/module_name/tls/mz
       * the host is still alive (heartbeat keeps advancing)
       * the injected module is NOT in the host's loader list (`mods`)
  5. shut the host down

Exit code 0 = every check passed.
"""

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
TESTDIR = os.path.join(tempfile.gettempdir(), "zaka_test")
BEAT = os.path.join(TESTDIR, "host.beat")
MINLOG = os.path.join(TESTDIR, "minimal.log")
AFTER = os.path.join(TESTDIR, "minimal.after.log")
INJECTOR = os.path.join(BUILD, "zaka-injector.exe")
HOST = os.path.join(BUILD, "host.exe")

MINGW = r"C:\msys64\ucrt64\bin"


def sh(args, **kw):
    return subprocess.run(args, capture_output=True, text=True, **kw)


def build():
    path = os.environ.get("PATH", "")
    if os.path.isdir(MINGW):
        os.environ["PATH"] = MINGW + os.pathsep + path
    if shutil.which("g++") is None:
        sys.exit("g++ not found on PATH (install MinGW-w64)")
    r = sh(["g++", "-O2", "-shared", "-static", "-static-libgcc", "-static-libstdc++",
            os.path.join("tests", "minimal.cpp"), "-o", os.path.join(BUILD, "minimal.dll")],
           cwd=ROOT)
    if r.returncode:
        sys.exit("minimal.dll build failed:\n" + r.stdout + r.stderr)
    r = sh(["g++", "-O2", "-static", "-static-libgcc", "-static-libstdc++",
            os.path.join("tests", "host.cpp"), "-o", os.path.join(BUILD, "host.exe"),
            "-lpsapi"], cwd=ROOT)
    if r.returncode:
        sys.exit("host.exe build failed:\n" + r.stdout + r.stderr)


def beat_mtime():
    try:
        return os.path.getmtime(BEAT)
    except OSError:
        return 0.0


def read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--method", default="manualmap")
    ap.add_argument("--dll", default=os.path.join(BUILD, "minimal.dll"))
    ap.add_argument("--no-build", action="store_true")
    args = ap.parse_args()

    if not os.path.isdir(BUILD):
        os.makedirs(BUILD)
    if not args.no_build:
        build()
    for p in (BEAT, MINLOG, AFTER):
        if os.path.exists(p):
            os.remove(p)

    # console=1 so the mapped DLL keeps its old behaviour (commands on stdin,
    # output on stdout) and this test can talk to it through the host's pipes.
    zaka = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Zaka")
    os.makedirs(zaka, exist_ok=True)
    ini = os.path.join(zaka, "z.ini")
    try:
        with open(ini, "r", encoding="utf-8") as f:
            backup = f.read()
    except OSError:
        backup = ""
    with open(ini, "w", encoding="utf-8") as f:
        f.write("console=1\nlog=z_manualmap.log\ncmd=z_manualmap.cmd\n")

    failures = []
    host = subprocess.Popen(
        [HOST], cwd=BUILD, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1)

    # The host's stdout doubles as the executor's console once the DLL is
    # mapped in, so it is drained continuously into host_out.
    host_out = []
    drained = threading.Event()

    def pump():
        for line in host.stdout:
            host_out.append(line)
        drained.set()

    threading.Thread(target=pump, daemon=True).start()

    try:
        t0 = time.time()
        while beat_mtime() == 0 and time.time() - t0 < 10:
            time.sleep(0.1)
        if beat_mtime() == 0:
            sys.exit("host never started (no heartbeat)")

        r = sh([INJECTOR, args.dll, "--pid", str(host.pid), "--method", args.method],
                cwd=ROOT, timeout=60)
        print(r.stdout, end="")
        if r.stderr:
            print(r.stderr, end="")
        if r.returncode != 0:
            failures.append(f"injector exit code {r.returncode}")
        for marker, why in (
            ("mapped at", "mapper did not report a base"),
            ("not in the loader list", "injector did not confirm the LDR unlink"),
            ("signatures cleared", "MZ/PE signature erase was not confirmed"),
        ):
            if marker not in r.stdout:
                failures.append(f"missing output: {why}")

        time.sleep(0.7)
        check_logs = "minimal" in os.path.basename(args.dll).lower()
        log = read(MINLOG)
        print("--- minimal.log " + "-" * 40)
        print(log if log else "(missing)")
        if not check_logs:
            print("(log checks skipped: target is not minimal.dll)")
        if not log:
            if check_logs:
                failures.append("minimal.log was never written (DllMain did not run)")
        else:
            for key, val in {"attached": "1", "ctor": "1"}.items():
                m = re.search(rf"^{key}=(\S+)", log, re.M)
                if not m:
                    failures.append(f"missing field {key}")
                elif m.group(1) != val:
                    failures.append(f"{key}={m.group(1)} (expected {val})")

        # second snapshot: taken inside the target after the mapper returned
        after = ""
        t0 = time.time()
        while time.time() - t0 < 5 and not after:
            time.sleep(0.2)
            after = read(AFTER)
        print("--- minimal.after.log " + "-" * 36)
        print(after if after else "(missing)")
        if not after:
            if check_logs:
                failures.append("minimal.after.log missing (target died after init?)")
        else:
            for key, val in {"attached": "1", "ctor": "1", "module_name": "0", "mz": "--"}.items():
                m = re.search(rf"^{key}=(\S+)", after, re.M)
                if not m:
                    failures.append(f"after: missing field {key}")
                elif m.group(1) != val:
                    failures.append(f"after: {key}={m.group(1)} (expected {val})")

        # heartbeat must keep moving after the injection
        a = beat_mtime()
        time.sleep(1.0)
        b = beat_mtime()
        if host.poll() is not None:
            failures.append(f"host died after injection (exit={host.poll()})")
        elif b <= a:
            failures.append("host heartbeat stopped advancing")

        # module must not show up in the loader list
        if check_logs:
            try:
                host.stdin.write("mods\n")
                host.stdin.flush()
            except OSError:
                failures.append("host stdin closed (crashed?)")
            else:
                text = ""
                t0 = time.time()
                while time.time() - t0 < 3:
                    text = "".join(host_out)
                    if re.search(r"^\s+end\s*$", text, re.M):
                        break
                    time.sleep(0.2)
                if "minimal.dll" in text.lower():
                    failures.append("injected module is visible in the host module list")
        else:
            # The mapped DLL must actually run: its console thread has to read
            # a command from stdin and answer on the host's stdout.
            t0 = time.time()
            text = ""
            while time.time() - t0 < 8:
                try:
                    host.stdin.write("state\n")
                    host.stdin.flush()
                except OSError:
                    failures.append("host stdin closed (crashed?)")
                    break
                time.sleep(0.4)
                text = "".join(host_out)
                if "luau_load" in text:
                    break
            if "luau_load" not in text:
                failures.append("mapped DLL never answered `state` (not running inside?)")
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
            host.stdout.close()
        except Exception:
            pass
        try:
            if backup:
                with open(ini, "w", encoding="utf-8") as f:
                    f.write(backup)
            else:
                os.remove(ini)
        except OSError:
            pass

    print()
    print("--- host / console output " + "-" * 36)
    print("".join(host_out).strip()[-2000:])
    print()
    if failures:
        print("FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("PASS - manual map meets the P0-1 acceptance criteria")
    return 0


if __name__ == "__main__":
    sys.exit(main())
