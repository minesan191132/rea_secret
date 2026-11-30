#!/usr/bin/env python3
"""Inline-hook hiding test (docs/ROADMAP.md: "Giấu vùng hook inline").

    python tests/test_hook_stealth.py [--no-build] [--keep-alive]

Steps:
  1. build hookprobe.dll (executor/drhook.cpp + tests/hookprobe.cpp) and host.exe
  2. start the host, map the probe into it with --method manualmap
  3. the probe hooks two of its own functions with the debug-register engine
     and writes %TEMP%\\zaka_test\\hookprobe.log
  4. check what that engine promises:
       * memory bytes of both hooked functions == the bytes in hookprobe.dll
         on disk, while the hooks are live (nothing was patched),
       * every call went through the detour and returned to the original once,
       * threads created after installation are hooked too (they inherit no
         debug registers, so the sweeper has to arm them),
       * no armed-thread timeouts, no hang, host still alive.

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
LOG = os.path.join(TESTDIR, "hookprobe.log")
INJECTOR = os.path.join(BUILD, "zaka-injector.exe")
HOST = os.path.join(BUILD, "host.exe")
PROBE = os.path.join(BUILD, "hookprobe.dll")

MINGW = r"C:\msys64\ucrt64\bin"


def sh(args, **kw):
    return subprocess.run(args, capture_output=True, text=True, **kw)


def build():
    if os.path.isdir(MINGW):
        os.environ["PATH"] = MINGW + os.pathsep + os.environ.get("PATH", "")
    if shutil.which("g++") is None:
        sys.exit("g++ not found on PATH (install MinGW-w64)")
    r = sh(["g++", "-O2", "-shared", "-static", "-static-libgcc", "-static-libstdc++",
            "-I" + os.path.join(ROOT, "executor"),
            os.path.join("tests", "hookprobe.cpp"),
            os.path.join("executor", "drhook.cpp"),
            "-o", os.path.join(BUILD, "hookprobe.dll")], cwd=ROOT)
    if r.returncode:
        sys.exit("hookprobe.dll build failed:\n" + r.stdout + r.stderr)
    if not os.path.exists(HOST):
        r = sh(["g++", "-O2", "-static", "-static-libgcc", "-static-libstdc++",
                os.path.join("tests", "host.cpp"), "-o", os.path.join(BUILD, "host.exe"),
                "-lpsapi"], cwd=ROOT)
        if r.returncode:
            sys.exit("host.exe build failed:\n" + r.stdout + r.stderr)


def read(path):
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            return f.read()
    except OSError:
        return ""


def parse(text):
    out = {}
    for line in text.splitlines():
        if "=" not in line:
            continue
        k, v = line.split("=", 1)
        out[k.strip()] = v.strip()
    return out


def beat_mtime():
    try:
        return os.path.getmtime(BEAT)
    except OSError:
        return 0.0


def rva_to_off(data, rva):
    """File offset of a RVA inside a PE image, or None."""
    if data[:2] != b"MZ":
        return None
    (e_lfanew,) = struct.unpack_from("<I", data, 0x3C)
    if data[e_lfanew:e_lfanew + 4] != b"PE\0\0":
        return None
    (nsec,) = struct.unpack_from("<H", data, e_lfanew + 6)
    (optsz,) = struct.unpack_from("<H", data, e_lfanew + 20)
    sec = e_lfanew + 24 + optsz
    for i in range(nsec):
        off = sec + i * 40
        # Section header from +8: VirtualSize, VirtualAddress, SizeOfRawData,
        # PointerToRawData - in that order.
        vsz, va, rawsz, rawptr = struct.unpack_from("<IIII", data, off + 8)
        span = max(vsz, rawsz)
        if va <= rva < va + span:
            delta = rva - va
            if delta >= rawsz:
                return None
            return rawptr + delta
    return None


def check_bytes(tag, probe, data, failures):
    """Live memory dumped by the probe vs. the same RVA in the file."""
    rva = probe.get(f"rva_{tag}")
    hexs = probe.get(f"hex_{tag}", "")
    size = int(probe.get(f"size_{tag}", "0") or "0")
    if not hexs or rva is None:
        failures.append(f"{tag}: the probe dumped no memory region")
        return
    live = bytes.fromhex(hexs)
    if len(live) != size or size < 8:
        failures.append(f"{tag}: dump too short (size={size}, hex={len(hexs) // 2})")
        return
    off = rva_to_off(data, int(rva, 16))
    if off is None:
        failures.append(f"{tag}: RVA 0x{rva} is not inside any section of the file")
        return
    ondisk = data[off:off + len(live)]
    if len(ondisk) != len(live):
        failures.append(f"{tag}: file ends before the dumped region")
        return
    if ondisk != live:
        first = next(i for i, (a, b) in enumerate(zip(ondisk, live)) if a != b)
        failures.append(
            f"{tag}: memory differs from the file at +{first} "
            f"(file {ondisk[first]:02x} vs memory {live[first]:02x}) - "
            "the hooked function's bytes were patched")
        print(f"  {tag}  file : {ondisk[:16].hex()}")
        print(f"  {tag}  live : {live[:16].hex()}")
    else:
        print(f"  {tag}  {len(live)} live bytes == file bytes (rva 0x{rva})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-build", action="store_true")
    ap.add_argument("--keep-alive", action="store_true",
                    help="leave the host running (for poking at it by hand)")
    args = ap.parse_args()

    if not os.path.isdir(BUILD):
        os.makedirs(BUILD)
    if not args.no_build:
        build()
    if os.path.exists(LOG):
        os.remove(LOG)
    if os.path.exists(BEAT):
        os.remove(BEAT)

    failures = []
    host = subprocess.Popen(
        [HOST], cwd=BUILD, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT, text=True, bufsize=1)
    out = []
    threading.Thread(target=lambda: [out.append(l) for l in host.stdout],
                     daemon=True).start()

    try:
        t0 = time.time()
        while beat_mtime() == 0 and time.time() - t0 < 10:
            time.sleep(0.1)
        if beat_mtime() == 0:
            failures.append("host never started (no heartbeat)")
            return finish(host, args, failures, out)

        r = sh([INJECTOR, PROBE, "--pid", str(host.pid), "--method", "manualmap"],
               cwd=ROOT, timeout=60)
        print(r.stdout, end="")
        if r.returncode != 0:
            failures.append(f"injector exit code {r.returncode}")
            return finish(host, args, failures, out)

        text = ""
        t0 = time.time()
        while time.time() - t0 < 45:
            text = read(LOG)
            if "done=1" in text:
                break
            if host.poll() is not None:
                failures.append(f"host died during the probe (exit={host.poll()})")
                break
            time.sleep(0.3)
        print("--- hookprobe.log " + "-" * 44)
        print(text if text else "(missing)")

        if "done=1" not in text:
            failures.append("the probe never finished (hang, crash or re-fire loop?)")
            return finish(host, args, failures, out)

        probe = parse(text)
        need = ("install", "add_a", "add_b", "slots", "base_ok", "arm_timeouts",
                "baseline_a", "baseline_b", "self_calls", "worker_threads",
                "worker_calls", "native_a", "detour_a", "forward_a",
                "native_b", "detour_b", "forward_b")
        for k in need:
            if k not in probe:
                failures.append(f"missing field {k}")
        if failures:
            return finish(host, args, failures, out)

        if probe["install"] != "1":
            failures.append("drhook::Install() failed")
        if probe["add_a"] != "1" or probe["add_b"] != "1":
            failures.append("drhook::Add() refused a free slot (both should fit)")
        if probe["slots"] != "2":
            failures.append(f"slots={probe['slots']} (expected 2)")
        if probe["base_ok"] != "1":
            failures.append("the probe could not locate its own image base")
        if probe["arm_timeouts"] != "0":
            failures.append(f"{probe['arm_timeouts']} thread(s) never got armed "
                            "(the sweeper did not pick up new threads)")
        if int(probe["worker_threads"]) < 1:
            failures.append("no worker thread ran")
        if int(probe.get("armed_wait_ms", "0")) > 5000:
            failures.append("arming this thread took over 5s")

        expected = int(probe["self_calls"]) + int(probe["worker_calls"])
        for tag in ("a", "b"):
            detour = int(probe[f"detour_{tag}"])
            native = int(probe[f"native_{tag}"])
            forward = int(probe[f"forward_{tag}"])
            base = int(probe[f"baseline_{tag}"])
            if detour != expected:
                failures.append(
                    f"{tag}: detour ran {detour}x, expected {expected} "
                    "(every post-install call has to be intercepted)")
            if forward != detour:
                failures.append(f"{tag}: detour forwarded {forward}x of {detour} "
                                "(the original did not run once per call)")
            if native != base + detour:
                failures.append(
                    f"{tag}: original ran {native}x, expected {base} baseline + "
                    f"{detour} forwarded - a detour bypassed the original or "
                    "the hook re-entered")

        with open(PROBE, "rb") as f:
            data = f.read()
        print("--- live bytes vs. file " + "-" * 36)
        check_bytes("a", probe, data, failures)
        check_bytes("b", probe, data, failures)

        if host.poll() is not None:
            failures.append(f"host died at the end (exit={host.poll()})")
        else:
            a = beat_mtime()
            time.sleep(0.8)
            if beat_mtime() <= a:
                failures.append("host heartbeat stopped (deadlocked in the handler?)")
    finally:
        pass

    return finish(host, args, failures, out)


def finish(host, args, failures, out):
    if not args.keep_alive:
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

    print()
    if failures:
        print("FAIL")
        for f in failures:
            print("  -", f)
        return 1
    print("PASS - hooks live in debug registers, target bytes untouched")
    return 0


if __name__ == "__main__":
    sys.exit(main())
