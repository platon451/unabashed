#!/usr/bin/env python3
"""Does switching off power throttling (main_win32.cpp unthrottle) help?

Run on a real Windows x64 PC from the repository root, with gcc
(w64devkit) on PATH:

    py bench/throttle.py [--runs 7] [--keep DIR]

It builds bash.exe with and without the call and times both, alternating,
in two ways:

  detached  no console, as agents start a shell. Windows decides whether
            to throttle. This is the number that matters.
  forced    throttling is switched on for the process before it runs, so
            only the shell's own call can switch it off. This shows
            whether the call works on this machine at all.

For detached, try it on battery too, and switch away from the terminal
or minimize it while it runs.
"""
import argparse
import ctypes
import os
import platform
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

DETACHED_PROCESS = 0x00000008
CREATE_SUSPENDED = 0x00000004
ProcessPowerThrottling = 4

LOOP = ("s=0; for ((i=0; i<3000000; i++)); do ((s+=i%7)); done; echo $s")
TESTS = [("loop", ["-c", LOOP]), ("b1", ["b1.sh"]), ("b9", ["b9.sh"]),
         ("p2", ["p2.sh"])]


class Throttling(ctypes.Structure):
    _fields_ = [("Version", ctypes.c_uint32), ("ControlMask", ctypes.c_uint32),
                ("StateMask", ctypes.c_uint32)]


class PowerStatus(ctypes.Structure):
    _fields_ = [("ACLineStatus", ctypes.c_uint8), ("BatteryFlag", ctypes.c_uint8),
                ("BatteryLifePercent", ctypes.c_uint8), ("Reserved", ctypes.c_uint8),
                ("LifeTime", ctypes.c_uint32), ("FullLifeTime", ctypes.c_uint32)]


def force_throttling(handle):
    set_info = ctypes.windll.kernel32.SetProcessInformation
    set_info.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_void_p,
                         ctypes.c_uint32]
    state = Throttling(1, 1, 1)
    if not set_info(handle, ProcessPowerThrottling, ctypes.byref(state),
                    ctypes.sizeof(state)):
        raise ctypes.WinError()


def run(exe, args, cwd, forced):
    flags = DETACHED_PROCESS | (CREATE_SUSPENDED if forced else 0)
    start = time.perf_counter()
    p = subprocess.Popen([str(exe)] + args, cwd=cwd, creationflags=flags,
                         stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT)
    if forced:
        handle = ctypes.c_void_p(int(p._handle))
        try:
            force_throttling(handle)
        except OSError:
            p.kill()
            raise
        ctypes.windll.ntdll.NtResumeProcess(handle)
    out = p.communicate(timeout=900)[0]
    return time.perf_counter() - start, (p.returncode, out)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--runs", type=int, default=7)
    ap.add_argument("--keep", help="build into this directory and keep it")
    args = ap.parse_args()
    if os.name != "nt":
        sys.exit("throttle.py: needs Windows")
    root = Path(__file__).resolve().parent.parent

    with tempfile.TemporaryDirectory() as tmp:
        base = Path(args.keep or tmp).resolve()
        shells = {}
        for name, extra in (("without", ["-DNO_UNTHROTTLE"]), ("with", [])):
            (base / name).mkdir(parents=True, exist_ok=True)
            shells[name] = base / name / "bash.exe"
            subprocess.run(["gcc", "-nostartfiles", "-fno-exceptions", "-O2"]
                           + extra + ["-o", str(shells[name]), "main_win32.cpp"],
                           cwd=root, check=True)

        power = PowerStatus()
        ctypes.windll.kernel32.GetSystemPowerStatus(ctypes.byref(power))
        print("cpu:  ", platform.processor(), "x", os.cpu_count())
        print("os:   ", platform.platform())
        print("power:", {0: "battery", 1: "AC"}.get(power.ACLineStatus, "unknown"))
        subprocess.run(["powercfg", "/getactivescheme"])
        print(f"\nmedian seconds of {args.runs} runs\n")
        print(f"{'mode':9} {'test':5} {'without':>8} {'with':>8} {'change':>7}")
        bad = False
        for mode in ("detached", "forced"):
            for test, cmd in TESTS:
                times = {n: [] for n in shells}
                seen = set()
                for i in range(args.runs):
                    for name in sorted(shells, reverse=i % 2 == 1):
                        t, result = run(shells[name], cmd, root / "bench",
                                        mode == "forced")
                        times[name].append(t)
                        seen.add(result)
                a, b = (statistics.median(times[n]) for n in ("without", "with"))
                note = ""
                if len(seen) != 1 or next(iter(seen))[0] != 0:
                    note = "  FAILED: status or output differs"
                    bad = True
                print(f"{mode:9} {test:5} {a:8.2f} {b:8.2f} "
                      f"{(b - a) / a * 100:+6.0f}%{note}", flush=True)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
