#!/usr/bin/env python3
"""File-channel test (docs/ROADMAP.md item P1-1).

    python tests/test_file_channel.py

Checks the `console=0` contract from z.ini:
  * no output appears on the target's stdout (no console / no window),
  * everything the executor prints lands in `log`,
  * a command written into `cmd` is picked up and its reply lands in `log`,
  * `console=1` still behaves the old way (output on stdout, commands on
    stdin) - covered by tests/test_manualmap.py.

The existing %LOCALAPPDATA%\\Zaka\\z.ini is backed up and restored.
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
INJECTOR = os.path.join(BUILD, "zaka-injector.exe")
HOST = os.path.join(BUILD, "host.exe")
DLL = os.path.join(BUILD, "executor.dll")

MINGW = r"C:\msys64\ucrt64\bin"

ZAKA = os.path.join(os.environ.get("LOCALAPPDATA", ""), "Zaka")
INI = os.path.join(ZAKA, "z.ini")
LOG = os.path.join(ZAKA, "z_test.log")
CMD = os.path.join(ZAKA, "z_test.cmd")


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
    r = sh(["cmd", "/c", "build.bat"], cwd=ROOT, shell=False)
    if r.returncode:
        sys.exit("build.bat failed:\n" + r.stdout + r.stderr)


def read(path, timeout=0.0):
    t0 = time.time()
    while True:
        try:
            with open(path, "r", encoding="utf-8", errors="replace") as f:
                return f.read()
        except OSError:
            if time.time() - t0 >= timeout:
                return ""
            time.sleep(0.2)


def wait_for(path, needle, seconds=15):
    t0 = time.time()
    text = ""
    while time.time() - t0 < seconds:
        text = read(path)
        if needle in text:
            return text
        time.sleep(0.2)
    return text


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true")
    args = ap.parse_args()

    os.makedirs(TESTDIR, exist_ok=True)
    os.makedirs(ZAKA, exist_ok=True)
    if not args.no_build:
        build()

    backup = read(INI)
    failures = []
    host = subprocess.Popen(
        [HOST], cwd=BUILD, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1)

    host_out = []
    threading.Thread(
        target=lambda: [host_out.append(l) for l in host.stdout], daemon=True).start()

    try:
        with open(INI, "w", encoding="utf-8") as f:
            f.write("; test config\nconsole=0\nlog=z_test.log\ncmd=z_test.cmd\n")
        for p in (LOG, CMD, BEAT):
            if os.path.exists(p):
                os.remove(p)

        t0 = time.time()
        while not os.path.exists(BEAT) and time.time() - t0 < 10:
            time.sleep(0.1)

        r = sh([INJECTOR, DLL, "--pid", str(host.pid), "--method", "manualmap"],
               cwd=ROOT, timeout=60)
        print(r.stdout, end="")
        if r.returncode != 0:
            failures.append(f"injector exit code {r.returncode}")

        # 1. the banner must arrive in the log file, not on stdout
        text = wait_for(LOG, "Zaka Executor")
        if "Zaka Executor" not in text:
            failures.append("executor never wrote to the configured log file")
        if "Zaka Executor" in "".join(host_out):
            failures.append("executor output leaked to the target's stdout (console mode)")

        # ... and the command loop has to announce itself before we feed it
        # (the module search before that takes up to 10s)
        text = wait_for(LOG, "channel : file mode", 30)
        if "channel : file mode" not in text:
            failures.append("executor never reached the file command loop")
            print("--- log tail " + "-" * 46)
            print(read(LOG)[-1500:])

        # 2. commands travel through the cmd file
        def command(line):
            with open(CMD, "a", encoding="utf-8") as f:
                f.write(line + "\n")

        cases = [
            ("state", "luau_load"),
            ("help", "commands"),
            ("sigs path", "sigs"),
            ("queue", "pending"),
        ]
        for cmd, expect in cases:
            command(cmd)
            text = wait_for(LOG, expect, 8)
            if expect not in text:
                failures.append(f"command `{cmd}` produced no `{expect}` in the log")

        # 3. cmd file must be consumed
        t0 = time.time()
        while os.path.exists(CMD) and read(CMD).strip() and time.time() - t0 < 5:
            time.sleep(0.2)
        if read(CMD).strip():
            failures.append("command file was not drained")

        # 4. the target is still alive and the executor still answers
        a = os.path.getmtime(BEAT) if os.path.exists(BEAT) else 0
        time.sleep(1.0)
        b = os.path.getmtime(BEAT) if os.path.exists(BEAT) else 0
        if host.poll() is not None:
            failures.append(f"host died (exit={host.poll()})")
        elif b <= a:
            failures.append("host heartbeat stopped")
        command("state")
        if "luau_load" not in wait_for(LOG, "luau_load", 8):
            failures.append("executor stopped answering after the first round")

        print("--- log tail " + "-" * 46)
        print(read(LOG)[-2500:])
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
        # restore the previous config
        try:
            if backup:
                with open(INI, "w", encoding="utf-8") as f:
                    f.write(backup)
            else:
                os.remove(INI)
        except OSError:
            pass
        for p in (LOG, CMD, BEAT):
            try:
                os.remove(p)
            except OSError:
                pass

    print()
    if failures:
        print("FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("PASS - console=0 uses the file channel, console untouched")
    return 0


if __name__ == "__main__":
    sys.exit(main())
