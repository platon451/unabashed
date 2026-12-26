#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
bash_bench.py - compares bash.exe variants on Windows in two invocation patterns:

  cc_*   Claude Code: bash -c -l 'source SNAP && eval CMD < /dev/null && pwd -P'
  p_*    OpenCode (and bench/run): bash -c CMD, without login and without snapshot
  bare, login, snapshot_create: startup measurements without command execution

Each invocation launches the shell directly via CreateProcess from Python (no outer
shell is measured). Expected output is checked during preflight so a silently failing
command is never measured as "fast".

Variants:
  git-lean   Git for Windows bash.exe (usr/bin), snapshot without "_" functions
  w64dk      default <repo>/bash.exe (this project; historical name)
  orig       default <repo>/bash_orig.exe (Release 0.10.1, comparison baseline)
  more:      --shell NAME=PATH (repeatable, names must be unique)

Tests:
  bare, login, snapshot_create    startup, login profile, snapshot
  cc_*                            Claude Code form, including heavy cases
  p_*                             OpenCode form; includes items from notes/perf.md:
                                  p_read (N), p_glob (b11), p_substr (S), p_case (B),
                                  p_array (b3), p_eval (U4), p_arith (T), p_heredoc (J),
                                  p_pipe (pipeline startup) and p_subst300 [heavy]
  ("heavy" tests are omitted with --skip-heavy.)

Usage (best run from cmd, NOT from inside Claude Code or Git Bash):
  py bash_bench.py --repo D:\\path\\to\\a\\git-repo
  py bash_bench.py --repo . --runs 5 --skip-heavy             # quick pass
  py bash_bench.py --skip-cc --runs 20 --seed 7               # OpenCode form only
  py bash_bench.py --shell before=C:\\a\\bash.exe --shell after=C:\\b\\bash.exe \\
                   --only before,after --baseline before      # A/B comparison
  py bash_bench.py --floor build/argv.exe                     # subtract process startup
  py bash_bench.py --console none                             # as Claude Code starts it
  py bash_bench.py --bash-env clear                           # without .bashrc (BASH_ENV)
  py bash_bench.py --only w64dk,orig --baseline orig          # against release build

Output: Markdown table (median [P10-P90], factor vs. baseline) and in the output dir
  bench_raw.csv (every run incl. rc), bench_summary.csv, bench_info.json,
  bench_system.csv
Python standard library only, Python >= 3.10 (Path.write_text(newline=)).
"""

import argparse
import atexit
import csv
import json
import os
import platform
import random
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

# --------------------------------------------------------------------------- Configuration

DEFAULT_GIT = r"C:/Program Files/Git/usr/bin/bash.exe"
# The built shell binary of this project (bench/ lives in the repo root).
DEFAULT_W64 = str(Path(__file__).resolve().parent.parent / "bash.exe")
# The released build (GitHub Release 0.10.1) as comparison baseline.
DEFAULT_ORIG = str(Path(__file__).resolve().parent.parent / "bash_orig.exe")

# Fixtures for the p_* tests (p_read, p_glob).
FIX_LINES = 20000
FIX_GLOB = 2000

# Emulated Claude Code invocation. Command, snapshot, and CWD path are passed via
# environment variables.
CC_CALL = 'source "$BENCH_SNAP" && eval "$BENCH_CMD" < /dev/null && pwd -P >| "$BENCH_CWD"'

# MSYS-like shells (Git Bash, and unabashed in msys mode) do not split \" on the
# Windows command line according to MSVC rules. Therefore only this fixed text
# without " or \ goes on the command line; the actual script comes via BENCH_SCRIPT.
# IFS= prevents word splitting, set -f prevents globbing; both are reset in the script.
WRAP = "set -f; IFS=; eval $BENCH_SCRIPT"
PRE = "set +f; unset IFS; "

CREATE_SNAPSHOT_SH = r'''# creates a snapshot similar to Claude Code
if [ "${BENCH_LOAD_RC:-1}" = 1 ] && [ -r "$HOME/.bashrc" ]; then . "$HOME/.bashrc" </dev/null >/dev/null 2>&1; fi
SNAP="$BENCH_SNAP"
: > "$SNAP" || exit 3
echo '# bench snapshot' >> "$SNAP"
echo 'unalias -a 2>/dev/null || true' >> "$SNAP"
declare -F | while read -r _ _ fn; do
  if [ "$BENCH_LEAN" = 1 ]; then
    case $fn in _*) continue ;; esac
  fi
  b64=$(declare -f "$fn" | base64 | tr -d '\n')
  printf 'eval "$(echo %s | base64 -d)"\n' "$b64" >> "$SNAP"
done
alias -p >> "$SNAP" 2>/dev/null
shopt -p >> "$SNAP" 2>/dev/null
printf 'export PATH=%q\n' "$PATH" >> "$SNAP"
'''

# (name, kind, bash command, heavy?, expected output regex)
# Output is checked during preflight so a silently failing command (wrong find,
# aborted loop, syntax error) is never measured as "fast".
POSNUM = r"^\s*[1-9][0-9]*\s*$"
TESTS = [
    # Startup/profile without payload command
    ("bare",            "raw",    "exit 0", False, None),
    ("login",           "login",  "exit 0", False, None),
    ("snapshot_create", "create", None,     False, None),

    # Claude Code form: bash -c -l 'source SNAP && eval CMD < /dev/null && pwd -P'
    ("cc_true",         "cc",     "true",   False, None),
    ("cc_git_status",   "cc",     "git status --short", False, None),
    ("cc_git_log",      "cc",     "git log --oneline -5", False, r"\S"),
    ("cc_git_x20",      "cc",
        'n=0; i=0; while [ $i -lt 20 ]; do git rev-parse HEAD >/dev/null 2>&1 && n=$((n+1)); i=$((i+1)); done; echo $n',
        False, r"^20\s*$"),
    ("cc_ls",           "cc",     "ls -la", False, r"\S"),
    # without head: head closes the pipe early, causing find to get SIGPIPE (rc 141) and trip pipefail
    ("cc_find_wc",      "cc",     "set -o pipefail; find . -maxdepth 2 -type f | wc -l", False, POSNUM),
    ("cc_subst300",     "cc",
        'i=0; while [ $i -lt 300 ]; do x=$(echo $i); i=$((i+1)); done; echo $x',
        True, r"^299\s*$"),
    ("cc_pipe100",      "cc",
        'n=0; i=0; while [ $i -lt 100 ]; do echo $i | grep -q 9 && n=$((n+1)); i=$((i+1)); done; echo $n',
        True, r"^19\s*$"),
    # several programs in one call, as agents chain them
    ("cc_chain",        "cc",
        'git status --short | head -5 >/dev/null; ls | grep -c . ; git rev-parse --short HEAD >/dev/null; '
        'cat .git/HEAD | wc -l; git branch --show-current >/dev/null',
        False, POSNUM),
    ("cc_tree_count",   "cc",     "set -o pipefail; find . -type f | wc -l", True, POSNUM),
    # no pipefail: xargs returns 123 if grep finds no match in a batch
    ("cc_grep_files",   "cc",
        "find . -type f -name '*.c' -print0 | xargs -0 grep -l main | wc -l",
        True, POSNUM),

    # OpenCode form: bash -c CMD, without login and without snapshot.
    ("p_true",          "plain",  "true",   False, None),
    ("p_git_status",    "plain",  "git status --short", False, None),
    ("p_git_log",       "plain",  "git log --oneline -5", False, r"\S"),
    ("p_git_x20",       "plain",
        'n=0; i=0; while [ $i -lt 20 ]; do git rev-parse HEAD >/dev/null 2>&1 && n=$((n+1)); i=$((i+1)); done; echo $n',
        False, r"^20\s*$"),
    ("p_ls",            "plain",  "ls -la", False, r"\S"),
    ("p_find_wc",       "plain",  "set -o pipefail; find . -maxdepth 2 -type f | wc -l", False, POSNUM),

    # Shell work from notes/perf.md, without external programs where possible
    ("p_read",          "plain",  # N: reading lines from a file
        'n=0; while IFS= read -r l; do n=$((n+1)); done < "$BENCH_FIX/lines.txt"; echo $n',
        False, rf"^{FIX_LINES}$"),
    ("p_glob",          "plain",  # b11: globbing many names
        'n=0; for f in "$BENCH_FIX/glob"/*; do n=$((n+1)); done; echo $n',
        False, rf"^{FIX_GLOB}$"),
    ("p_substr",        "plain",  # S: ${s:i:1} over UTF-8-scale lengths
        "s=$(printf '%*s' 10000 ''); n=${#s}; i=0; while [ $i -lt 3000 ]; do c=${s:i:1}; i=$((i+1)); done; echo $n",
        False, r"^10000$"),
    ("p_case",          "plain",  # B: case + [[ == ]] with glob pattern
        'n=0; i=0; while [ $i -lt 2000 ]; do case $i in *9*) n=$((n+1));; esac; [[ $i == *9* ]] && n=$((n+1)); i=$((i+1)); done; echo $n',
        False, r"^1084$"),
    ("p_array",         "plain",  # b3: indexed arrays
        'a=(); i=0; while [ $i -lt 1000 ]; do a[i]=$i; i=$((i+1)); done; s=0; i=0; while [ $i -lt 1000 ]; do s=$((s+a[i])); i=$((i+1)); done; echo $s',
        False, r"^499500$"),
    ("p_eval",          "plain",  # U4: same text parsed repeatedly
        "s='n=$((n+1))'; n=0; i=0; while [ $i -lt 1000 ]; do eval $s; i=$((i+1)); done; echo $n",
        False, r"^1000$"),
    ("p_arith",         "plain",  # T: arithmetic in a loop
        'i=0; s=0; while [ $i -lt 5000 ]; do s=$((s+i*3%7)); i=$((i+1)); done; echo $s',
        False, r"^14997$"),
    ("p_heredoc",       "plain",  # J: literal here-documents, read 20x
        '''i=0; n=0
while [ $i -lt 20 ]; do
  while IFS= read -r l; do n=$((n+1)); done <<'EOF'
alpha
beta
gamma
delta
EOF
  i=$((i+1))
done
echo $n''',
        False, r"^80$"),
    ("p_pipe",          "plain",  # pipeline startup without external program
        "n=0; i=0; while [ $i -lt 100 ]; do printf '%s\\n' $i | { IFS= read -r x; }; n=$((n+1)); i=$((i+1)); done; echo $n",
        False, r"^100$"),
    ("p_subst300",      "plain",  # U4/P: $(...) in a loop
        'i=0; while [ $i -lt 300 ]; do x=$(echo $i); i=$((i+1)); done; echo $x',
        True, r"^299\s*$"),
]

# --------------------------------------------------------------------------- Helpers


class Variant:
    def __init__(self, name, exe, lean=False):
        self.name = name
        self.exe = exe
        self.lean = lean
        self.snap = None
        self.cwdfile = None
        self.skip = {}        # testname -> reason
        self.info = {}
        self.disabled = None  # reason if variant failed completely


# What console the measured shells get (--console). It decides much of a
# program's cost: without one, a shell must give its programs their own.
CONSOLES = {
    "inherit": 0,           # this script's, if it has one
    "none":    0x00000008,  # DETACHED_PROCESS: as agents and services start them
    "hidden":  0x08000000,  # CREATE_NO_WINDOW: its own, without a window
}
CREATION_FLAGS = 0


def run(argv, cwd, env, timeout):
    """Run argv, returning (seconds, returncode, stdout, stderr). rc=None on timeout."""
    t0 = time.perf_counter()
    try:
        p = subprocess.run(argv, cwd=cwd, env=env, capture_output=True, timeout=timeout,
                           stdin=subprocess.DEVNULL, creationflags=CREATION_FLAGS)
        dt = time.perf_counter() - t0
        return dt, p.returncode, p.stdout.decode("utf-8", "replace"), p.stderr.decode("utf-8", "replace")
    except subprocess.TimeoutExpired:
        return time.perf_counter() - t0, None, "", "TIMEOUT"


def build_argv(v, kind, cmd=None):
    """Return (argv, script for BENCH_SCRIPT or None)."""
    if kind == "raw":
        return [v.exe, "-c", "exit 0"], None
    if kind == "login":
        return [v.exe, "-l", "-c", "exit 0"], None
    if kind == "create":
        return [v.exe, "-l", "-c", WRAP], PRE + '. "$BENCH_CREATE"'
    if kind == "cc":
        # Claude Code's flag order (options may follow -c). The command is passed
        # via BENCH_SCRIPT so " and \ on the command line do not matter.
        return [v.exe, "-c", "-l", WRAP], PRE + CC_CALL
    if kind == "plain":
        # OpenCode form (and bench/run): plain bash.exe -c CMD, without login,
        # without snapshot, and without an extra eval.
        return [v.exe, "-c", cmd], None
    raise ValueError(kind)


def make_env(base, v, create_script, cmd=None, script=None):
    env = dict(base)
    if script is not None:
        env["BENCH_SCRIPT"] = script
    else:
        env.pop("BENCH_SCRIPT", None)
    env["BENCH_SNAP"] = v.snap
    env["BENCH_CWD"] = v.cwdfile
    env["BENCH_CREATE"] = create_script
    env["BENCH_LEAN"] = "1" if v.lean else "0"
    env["CLAUDECODE"] = "1"   # Claude Code sets this too; some profiles react to it
    if cmd is not None:
        env["BENCH_CMD"] = cmd
    else:
        env.pop("BENCH_CMD", None)
    return env


def prepare(v, test, base_env, create_script):
    """Return (argv, env) for this test and variant."""
    _name, kind, cmd, _heavy, _exp = test
    argv, scr = build_argv(v, kind, cmd)
    return argv, make_env(base_env, v, create_script, cmd, scr)


def run_trials(v, tests, repo, base_env, create_script, timeout):
    """Run each test once and check output; failures are recorded in v.skip."""
    for test in tests:
        name, kind, _cmd, _heavy, expect = test
        if kind not in ("cc", "plain"):
            continue   # bare/login/create are checked by preflight itself
        prep = prepare(v, test, base_env, create_script)
        argv, env = prep
        dt, rc, out, err = run(argv, repo, env, timeout)
        if rc != 0:
            v.skip[name] = f"rc={rc}: {first_line(err) or first_line(out)}"
            print(f"  {name}: ERROR -> skipping ({v.skip[name]})")
        elif expect and not re.search(expect, out.strip(), re.M):
            v.skip[name] = f"unexpected output {first_line(out)!r} (expected /{expect}/) {first_line(err)}"
            print(f"  {name}: WRONG OUTPUT -> skipping ({v.skip[name]})")
        else:
            print(f"  {name}: ok ({dt:.2f} s, output {first_line(out)!r})")


def first_line(s):
    s = (s or "").strip().splitlines()
    return s[0][:160] if s else ""


def make_fixtures(work):
    """Create fixtures for shell tests (p_read, p_glob); return the directory."""
    fix = work / "fixtures"
    glob = fix / "glob"
    glob.mkdir(parents=True)
    (fix / "lines.txt").write_text(
        "".join(f"line {i}\n" for i in range(FIX_LINES)), encoding="utf-8", newline="\n")
    for i in range(FIX_GLOB):
        (glob / f"f{i:04d}.dat").write_bytes(b"")
    return fix


def pct(values, q):
    if len(values) == 1:
        return values[0]
    qs = statistics.quantiles(values, n=10, method="inclusive")
    return qs[0] if q == 10 else qs[8]


# --------------------------------------------------------------------------- Preflight


def preflight(v, repo, base_env, create_script, timeout, tests):
    print(f"\n[{v.name}] {v.exe}")
    if not Path(v.exe).is_file():
        v.disabled = "bash.exe not found"
        print("  -> skipped: not found")
        return

    env = make_env(base_env, v, create_script)

    # 1) Check argument passing (as used by this script: without " and \)
    probe = ["a b", "x$y"]
    penv = make_env(base_env, v, create_script, script=PRE + 'printf "%s|" "$@"')
    _, rc, out, err = run([v.exe, "-c", WRAP, "x"] + probe, repo, penv, timeout)
    expected = "|".join(probe) + "|"
    if rc != 0 or out != expected:
        v.disabled = f"argument passing failed (expected {expected!r}, got {out!r}, rc={rc}, {first_line(err)})"
        print("  -> disabled:", v.disabled)
        return
    print("  Argument passing: ok")
    # informational only: how does the shell split " \ ' * on the command line? (MSVC rules expected)
    dq = ['c"d', "e\\f", "g'h", "*"]
    _, rc, out, _err = run([v.exe, "-c", WRAP, "x"] + dq, repo, penv, timeout)
    v.info["msvc_quote_ok"] = (out == "|".join(dq) + "|")
    v.info["msvc_quote_result"] = out
    print("  Special chars in extra args (informational; MSYS shells differ from MSVC): "
          + ("MSVC-compliant" if v.info["msvc_quote_ok"] else repr(out)))

    # 1b) Is the login profile loaded depending on flag order?
    #     Claude Code calls "bash -c -l ..."; GNU Bash accepts options after -c too.
    lscript = PRE + 'shopt -q login_shell 2>/dev/null && l=yes || l=no; echo "$l ${PATH%%:*} $(command -v find)"'
    lenv = make_env(base_env, v, create_script, script=lscript)
    for label, argv in (("-l -c", [v.exe, "-l", "-c", WRAP]),
                        ("-c -l", [v.exe, "-c", "-l", WRAP]),
                        ("--login -c", [v.exe, "--login", "-c", WRAP])):
        _, rc, out, err = run(argv, repo, lenv, timeout)
        v.info[f"login[{label}]"] = out.strip() or first_line(err)
        print(f"  Login shell with {label:11s}: login_shell/PATH[0]/find = {out.strip() or first_line(err)}")

    # 2) Version and discovered tools (in a login shell, as with CC)
    tools = "git grep sed find xargs sort ls head wc tr base64 cygpath timeout"
    script = ('echo "BASH_VERSION=$BASH_VERSION"; echo "BASH=$BASH"; '
              f'for t in {tools}; do printf "%s=%s\\n" "$t" "$(command -v $t)"; done; '
              'echo "PWD=$(pwd)"; cd /c 2>/dev/null && echo "CD_SLASH_C=ok" || echo "CD_SLASH_C=missing"')
    ienv = make_env(base_env, v, create_script, script=PRE + script)
    _, rc, out, err = run([v.exe, "-l", "-c", WRAP], repo, ienv, timeout)
    for line in out.splitlines():
        if "=" in line:
            k, _, val = line.partition("=")
            v.info[k] = val
    print(f"  BASH_VERSION={v.info.get('BASH_VERSION', '?')}  PWD={v.info.get('PWD', '?')}  /c: {v.info.get('CD_SLASH_C', '?')}")
    print("  Tools: " + ", ".join(f"{t}={v.info.get(t) or '-'}" for t in tools.split()))
    win = [t for t in tools.split() if "/windows/system32" in (v.info.get(t) or "").lower()]
    if win:
        print("  WARNING: These commands resolve to the Windows version instead of the Unix version: "
              + ", ".join(win) + "  (check PATH order)")

    # 3) Create snapshot (only needed for cc_* and snapshot_create)
    need_snapshot = any(t[1] in ("cc", "create") for t in tests)
    if need_snapshot:
        argv, scr = build_argv(v, "create")
        dt, rc, out, err = run(argv, repo, make_env(base_env, v, create_script, script=scr), timeout)
        snap_path = Path(v.snap)
        if rc != 0 or not snap_path.is_file():
            v.disabled = f"could not create snapshot (rc={rc}, {first_line(err)})"
            print("  -> disabled:", v.disabled)
            return
        text = snap_path.read_text("utf-8", "replace")
        v.info["snapshot_bytes"] = len(text.encode("utf-8"))
        v.info["snapshot_functions"] = text.count('eval "$(echo ')
        print(f"  Snapshot: {v.info['snapshot_functions']} functions, {v.info['snapshot_bytes'] / 1024:.1f} KB, created in {dt:.2f} s")
    else:
        print("  Snapshot: not needed (no cc_* tests)")

    # 4) Run each command test once and check its output
    run_trials(v, tests, repo, base_env, create_script, timeout)
    cwd_written = Path(v.cwdfile)
    if cwd_written.is_file():
        v.info["cc_pwd"] = cwd_written.read_text("utf-8", "replace").strip()


# --------------------------------------------------------------------------- System monitoring
# A background thread samples every --monitor-interval seconds: total CPU load, CPU time
# of watched processes (Defender etc.), the PCA service, and CPU clock. While
# subprocess.run() waits, the main thread releases the GIL, so the sampler adds minimal noise.
# On non-Windows systems (for testing only), it reads /proc instead.

IS_WIN = os.name == "nt"
DEFAULT_WATCH_WIN = ["MsMpEng.exe", "MsSense.exe", "SearchIndexer.exe"]


class WinProbe:
    def __init__(self):
        import ctypes
        from ctypes import wintypes as wt
        self.ctypes = ctypes
        k = ctypes.WinDLL("kernel32", use_last_error=True)
        self.k = k

        class FILETIME(ctypes.Structure):
            _fields_ = [("lo", wt.DWORD), ("hi", wt.DWORD)]

        class PE(ctypes.Structure):
            _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("pid", wt.DWORD),
                        ("heap", ctypes.c_size_t), ("module", wt.DWORD), ("threads", wt.DWORD),
                        ("ppid", wt.DWORD), ("pri", ctypes.c_long), ("flags", wt.DWORD),
                        ("exe", ctypes.c_wchar * 260)]

        self.FILETIME, self.PE = FILETIME, PE
        k.GetSystemTimes.argtypes = [ctypes.POINTER(FILETIME)] * 3
        k.CreateToolhelp32Snapshot.argtypes = [wt.DWORD, wt.DWORD]
        k.CreateToolhelp32Snapshot.restype = wt.HANDLE
        k.Process32FirstW.argtypes = [wt.HANDLE, ctypes.POINTER(PE)]
        k.Process32NextW.argtypes = [wt.HANDLE, ctypes.POINTER(PE)]
        k.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
        k.OpenProcess.restype = wt.HANDLE
        k.GetProcessTimes.argtypes = [wt.HANDLE] + [ctypes.POINTER(FILETIME)] * 4
        k.CloseHandle.argtypes = [wt.HANDLE]
        self.invalid = ctypes.c_void_p(-1).value
        self.ncpu = os.cpu_count() or 1
        self._pp = None
        try:
            self._pp = ctypes.WinDLL("powrprof")

            class PPI(ctypes.Structure):
                _fields_ = [(n, ctypes.c_ulong) for n in
                            ("Number", "MaxMhz", "CurrentMhz", "MhzLimit", "MaxIdleState", "CurrentIdleState")]

            self._PPI = PPI
        except Exception:
            self._pp = None
        self.sys_cpu()   # fail early if the APIs do not work

    @staticmethod
    def _ft(f):
        return (f.hi << 32) | f.lo

    def sys_cpu(self):
        idle, kern, user = self.FILETIME(), self.FILETIME(), self.FILETIME()
        if not self.k.GetSystemTimes(self.ctypes.byref(idle), self.ctypes.byref(kern), self.ctypes.byref(user)):
            raise OSError("GetSystemTimes failed")
        total = self._ft(kern) + self._ft(user)          # kernel time includes idle time
        return (total - self._ft(idle)) / 1e7, total / 1e7

    def procs(self):
        ct = self.ctypes
        snap = self.k.CreateToolhelp32Snapshot(0x2, 0)    # TH32CS_SNAPPROCESS
        if snap is None or snap == self.invalid:
            return []
        out = []
        pe = self.PE()
        pe.dwSize = ct.sizeof(pe)
        ok = self.k.Process32FirstW(snap, ct.byref(pe))
        while ok:
            out.append((pe.pid, pe.exe.lower()))
            ok = self.k.Process32NextW(snap, ct.byref(pe))
        self.k.CloseHandle(snap)
        return out

    def proc_cpu(self, pid):
        h = self.k.OpenProcess(0x1000, False, pid)        # PROCESS_QUERY_LIMITED_INFORMATION
        if not h:
            return None
        ct = self.ctypes
        c, e, kn, u = (self.FILETIME() for _ in range(4))
        ok = self.k.GetProcessTimes(h, ct.byref(c), ct.byref(e), ct.byref(kn), ct.byref(u))
        self.k.CloseHandle(h)
        return (self._ft(kn) + self._ft(u)) / 1e7 if ok else None

    def mhz(self):
        """Mean current clock as a fraction of max clock (approximate), or None."""
        if not self._pp:
            return None
        buf = (self._PPI * self.ncpu)()
        st = self._pp.CallNtPowerInformation(11, None, 0, self.ctypes.byref(buf), self.ctypes.sizeof(buf))
        if st != 0:
            return None
        cur, mx = sum(b.CurrentMhz for b in buf), sum(b.MaxMhz for b in buf)
        return cur / mx if mx else None


class LinuxProbe:
    def __init__(self):
        self.tck = os.sysconf("SC_CLK_TCK")
        self.sys_cpu()

    def sys_cpu(self):
        with open("/proc/stat") as f:
            v = [int(x) for x in f.readline().split()[1:]]
        total = sum(v[:8])
        idle = v[3] + (v[4] if len(v) > 4 else 0)
        return (total - idle) / self.tck, total / self.tck

    def procs(self):
        out = []
        for d in os.listdir("/proc"):
            if d.isdigit():
                try:
                    with open(f"/proc/{d}/comm") as f:
                        out.append((int(d), f.read().strip().lower()))
                except OSError:
                    pass
        return out

    def proc_cpu(self, pid):
        try:
            with open(f"/proc/{pid}/stat") as f:
                s = f.read()
            r = s[s.rindex(")") + 2:].split()
            return (int(r[11]) + int(r[12])) / self.tck   # utime + stime
        except (OSError, ValueError, IndexError):
            return None

    def mhz(self):
        return None


def _agg(samples, keys):
    n = len(samples)
    if not n:
        return None
    mh = [s["mhz"] for s in samples if s["mhz"] is not None]
    return {"n": n,
            "busy": sum(s["busy"] for s in samples) / n,
            "mhz": (sum(mh) / len(mh) * 100.0) if mh else None,
            "cores": {k: sum(s["cores"].get(k, 0.0) for s in samples) / n for k in keys}}


def parse_rate(text):
    """'2', '2hz', '0.5hz', '1khz' -> Hz;  '500ms', '0.5s' -> interval. Returns interval in s."""
    t = str(text).strip().lower().replace(" ", "")
    m = re.fullmatch(r"([0-9]*\.?[0-9]+)(khz|hz|ms|s)?", t)
    if not m:
        raise ValueError(f"invalid sample rate: {text!r} (allowed: 2, 2hz, 1khz, 500ms, 0.5s)")
    x, unit = float(m.group(1)), m.group(2) or "hz"
    if x <= 0:
        raise ValueError("sample rate must be greater than 0")
    return {"khz": 1.0 / (x * 1000), "hz": 1.0 / x, "ms": x / 1000, "s": x}[unit]


class Monitor:
    def __init__(self, interval, watch, pca_pid=None):
        self.probe = WinProbe() if IS_WIN else LinuxProbe()
        self.interval = interval
        self.watch = [w.lower() for w in watch]
        self.pca_pid = pca_pid
        self.keys = self.watch + (["pcasvc"] if pca_pid else [])
        self.samples = []
        self.label = ("", "")
        self.t0 = time.perf_counter()
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._run, daemon=True)
        self.error = None
        self.ok, self.den = {}, {}   # per process: successful / denied reads

    def start(self):
        self._thread.start()

    def stop(self):
        self._stop.set()
        self._thread.join(timeout=5)

    def _run(self):
        pr = self.probe
        try:
            prev_sys, prev_t, prev_proc = pr.sys_cpu(), time.perf_counter(), {}
            while not self._stop.wait(self.interval):
                t = time.perf_counter()
                dt = max(t - prev_t, 1e-6)
                cur_sys = pr.sys_cpu()
                dtot = cur_sys[1] - prev_sys[1]
                busy = 100.0 * (cur_sys[0] - prev_sys[0]) / dtot if dtot > 0 else 0.0
                cores = {k: 0.0 for k in self.keys}
                cur = {}
                for pid, nm in pr.procs():
                    key = "pcasvc" if pid == self.pca_pid else (nm if nm in self.watch else None)
                    if key is None:
                        continue
                    c = pr.proc_cpu(pid)
                    if c is None:
                        self.den[key] = self.den.get(key, 0) + 1
                        continue
                    self.ok[key] = self.ok.get(key, 0) + 1
                    cur[pid] = c
                    if pid in prev_proc:
                        cores[key] += max(c - prev_proc[pid], 0.0) / dt
                self.samples.append({"t": t - self.t0, "label": self.label, "busy": busy,
                                     "mhz": pr.mhz(), "cores": cores})
                prev_sys, prev_t, prev_proc = cur_sys, t, cur
        except Exception as e:   # sampler must never abort the benchmark
            self.error = repr(e)

    def window(self, t_from, t_to):
        a, b = t_from - self.t0, t_to - self.t0
        return _agg([s for s in self.samples if a <= s["t"] <= b], self.keys)

    def active_keys(self):
        """Watched processes that are actually running (were seen)."""
        return [k for k in self.keys if self.ok.get(k) or self.den.get(k)]

    def unreadable(self):
        """Running processes whose CPU time could never be read (access denied)."""
        return {k for k in self.active_keys() if not self.ok.get(k)}

    def by(self, idx):
        groups = {}
        for s in self.samples:
            if s["label"][0] == "quiet":
                continue
            groups.setdefault(s["label"][idx], []).append(s)
        return {k: _agg(v, self.keys) for k, v in groups.items() if k}

    def all_cpu(self):
        d = {}
        for pid, nm in self.probe.procs():
            c = self.probe.proc_cpu(pid)
            if c is not None:
                d[pid] = (nm, c)
        return d


def top_consumers(before, after, wall, own_pid, n=8):
    by_name = {}
    for pid, (nm, c1) in after.items():
        if pid == own_pid or pid not in before or before[pid][0] != nm:
            continue
        by_name[nm] = by_name.get(nm, 0.0) + max(c1 - before[pid][1], 0.0)
    ranked = sorted(by_name.items(), key=lambda kv: kv[1], reverse=True)[:n]
    return [(nm, c / wall) for nm, c in ranked if c / wall >= 0.005]


def _run_text(argv, timeout=15):
    try:
        p = subprocess.run(argv, capture_output=True, timeout=timeout)
        return p.stdout.decode("utf-8", "replace").strip()
    except Exception as e:
        return f"(error: {e})"


def system_info(repo):
    """One-time environment info (Windows only); each item may fail independently."""
    info = {}
    if not IS_WIN:
        return info
    import ctypes
    try:
        m = re.search(r"\((.+)\)", _run_text(["powercfg", "/getactivescheme"]))
        info["Power plan"] = m.group(1) if m else "?"
    except Exception:
        pass
    try:
        class SPS(ctypes.Structure):
            _fields_ = [("ac", ctypes.c_ubyte), ("flag", ctypes.c_ubyte), ("pct", ctypes.c_ubyte),
                        ("sf", ctypes.c_ubyte), ("life", ctypes.c_ulong), ("full", ctypes.c_ulong)]
        s = SPS()
        if ctypes.windll.kernel32.GetSystemPowerStatus(ctypes.byref(s)):
            info["AC power"] = {0: "no (battery)", 1: "yes", 255: "unknown"}.get(s.ac, str(s.ac))
    except Exception:
        pass
    try:
        root = os.path.splitdrive(repo)[0] + "\\"
        buf = ctypes.create_unicode_buffer(64)
        if ctypes.windll.kernel32.GetVolumeInformationW(root, None, 0, None, None, None, buf, 64):
            info["Filesystem " + root] = buf.value + (" (Dev Drive possible)" if buf.value == "ReFS" else "")
    except Exception:
        pass
    out = _run_text(["sc", "queryex", "PcaSvc"])
    m = re.search(r"PID\s*:\s*(\d+)", out)
    info["PcaSvc PID"] = int(m.group(1)) if m and int(m.group(1)) > 0 else 0
    return info


def fmt_window(w, keys, na=()):
    if not w:
        return ""
    parts = [f"CPU {w['busy']:.0f} %"]
    for k in keys:
        val = "n/a" if k in na else f"{w['cores'].get(k, 0.0):.2f}"
        parts.append(f"{k.replace('.exe', '')} {val}")
    if w["mhz"] is not None:
        parts.append(f"Clock {w['mhz']:.0f} %")
    return " | ".join(parts)


def build_system_report(mon, before, after, wall, quiet, round_times, warmup, info):
    keys = mon.active_keys()
    na = mon.unreadable()
    rep = {"interval": mon.interval, "keys": keys, "info": info, "error": mon.error,
           "quiet": quiet, "round_times": round_times, "samples": len(mon.samples),
           "unreadable": sorted(na), "absent": [k for k in mon.keys if k not in keys]}
    rep["per_variant"] = mon.by(1)
    rep["per_test"] = mon.by(0)
    rep["top"] = top_consumers(before, after, wall, os.getpid())
    measured = round_times[warmup:]
    rep["drift"] = (measured[-1] / measured[0] - 1.0) if len(measured) >= 3 and measured[0] > 0 else None
    allw = _agg([s for s in mon.samples if s["label"][0] != "quiet"], keys)
    rep["overall"] = allw
    hints = []
    if quiet and quiet["busy"] > 15:
        hints.append(f"The machine was not idle before starting (CPU {quiet['busy']:.0f} %). "
                     "Close background programs and repeat.")
    if allw:
        for k in keys:
            if k not in na and allw["cores"].get(k, 0) > 0.2:
                hints.append(f"{k} used an average of {allw['cores'][k]:.2f} cores during measurement "
                             "(rule of thumb: above 0.2 is notable).")
        if allw["mhz"] is not None and allw["mhz"] < 70:
            hints.append(f"Average CPU clock was {allw['mhz']:.0f} % of maximum "
                         "(check power plan / AC power).")
    if rep["drift"] is not None and rep["drift"] > 0.10:
        hints.append(f"Round duration increased by {rep['drift'] * 100:.0f} % from the first to the last measured round. "
                     "This suggests a creeping effect (e.g. PCA); restart the console and compare.")
    if na:
        hints.append("CPU time of " + ", ".join(sorted(na)) + " could not be read (access denied); "
                     "values are shown as n/a. Run this script elevated for these metrics.")
    rep["hints"] = hints
    return rep


def write_system_csv(mon, path):
    keys = mon.keys
    with open(path, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["t_s", "test", "variant", "cpu_pct", "clock_pct"] + [f"{k}_cores" for k in keys])
        for s in mon.samples:
            w.writerow([f"{s['t']:.2f}", s["label"][0], s["label"][1], f"{s['busy']:.1f}",
                        "" if s["mhz"] is None else f"{s['mhz'] * 100:.0f}"]
                       + [f"{s['cores'].get(k, 0.0):.3f}" for k in keys])


def print_system_report(rep):
    keys = rep["keys"]
    print(f"\n=== Background load during measurement (sampling {1 / rep['interval']:.3g} Hz = {rep['interval'] * 1000:.0f} ms, coarse; "
          f"{rep['samples']} samples) ===")
    if rep["error"]:
        print("WARNING: The sampler stopped early:", rep["error"])
    for k, v in rep["info"].items():
        print(f"  {k}: {v}")
    na = set(rep["unreadable"])
    if rep["absent"]:
        print("  Not running (not observed): " + ", ".join(rep["absent"]))
    q = rep["quiet"]
    if q:
        print("  Idle before start: " + fmt_window(q, keys, na))
    print("\nCores = CPU seconds per second of wall time (1.00 = one core fully busy)\n")
    cols = ["Variant", "Samples", "Total CPU"] + [k.replace(".exe", "") for k in keys] + ["Clock"]
    print("| " + " | ".join(cols) + " |")
    print("|" + "---|" * len(cols))
    for name, a in rep["per_variant"].items():
        cells = ["n/a" if k in na else f"{a['cores'].get(k, 0.0):.2f}" for k in keys]
        mhz = "-" if a["mhz"] is None else f"{a['mhz']:.0f} %"
        print("| " + " | ".join([name, str(a["n"]), f"{a['busy']:.0f} %"] + cells + [mhz]) + " |")
    readable = [k for k in keys if k not in na]
    if readable:
        k0 = readable[0]
        top = sorted(((n, a["cores"].get(k0, 0.0)) for n, a in rep["per_test"].items() if a["n"] >= 3),
                     key=lambda kv: kv[1], reverse=True)[:3]
        if top:
            print(f"\n{k0.replace('.exe', '')} per test (top three): "
                  + ", ".join(f"{n} {c:.2f}" for n, c in top))
    if rep["top"]:
        print("\nTop CPU consumers during measurement (excluding this script, cores): "
              + ", ".join(f"{n} {c:.2f}" for n, c in rep["top"]))
    rt = rep["round_times"]
    if rt:
        print("\nRound durations in s (warmup first): " + ", ".join(f"{x:.1f}" for x in rt)
              + ("" if rep["drift"] is None else f"   Trend: {rep['drift'] * 100:+.0f} %"))
    for h in rep["hints"]:
        print("NOTE:", h)
    if not rep["hints"]:
        print("No notable background load detected (by this script's heuristics).")


# --------------------------------------------------------------------------- Main


def main():
    ap = argparse.ArgumentParser(description="bash.exe benchmark: Claude Code form (cc_*) and OpenCode form (p_*)")
    ap.add_argument("--repo", default=".", help="working directory, preferably a git repo (default: .)")
    ap.add_argument("--git", default=DEFAULT_GIT, help="Git for Windows bash.exe for git-lean")
    ap.add_argument("--w64", default=DEFAULT_W64, help="project bash.exe (default: <repo>/bash.exe)")
    ap.add_argument("--orig", default=DEFAULT_ORIG,
                    help="release build for comparison (default: <repo>/bash_orig.exe)")
    ap.add_argument("--shell", action="append", default=[], metavar="NAME=PATH", help="additional bash variant")
    ap.add_argument("--only", default=None, help="run only these variants, comma-separated (e.g. w64dk,git-lean)")
    ap.add_argument("--baseline", default=None, help="variant for the factor column (default: w64dk, else first)")
    ap.add_argument("--skip-cc", action="store_true",
                    help="omit Claude Code form (cc_*, snapshot_create)")
    ap.add_argument("--skip-plain", action="store_true", help="omit OpenCode form (p_*)")
    ap.add_argument("--bash-env", choices=("inherit", "clear"), default="inherit",
                    help="inherit BASH_ENV/ENV or clear them for all runs (default: inherit)")
    ap.add_argument("--console", choices=sorted(CONSOLES), default="inherit",
                    help="console of the measured shells: this script's, none (as Claude Code "
                         "starts them) or a hidden one of their own (default: inherit)")
    ap.add_argument("--floor", default=None, metavar="EXE",
                    help="no-op executable (e.g. tools/argv.cpp); measured each round and subtracted from bare")
    ap.add_argument("--strict", action="store_true",
                    help="exit with status 1 if any test was skipped, timed out, or a variant failed")
    ap.add_argument("--keep", action="store_true",
                    help="keep temp directory with snapshots and fixtures")
    ap.add_argument("--no-monitor", action="store_true", help="disable system monitoring during measurement")
    ap.add_argument("--sample-rate", default=None, metavar="RATE",
                    help="system monitor sample rate, e.g. 2hz, 10hz, 0.5hz, 500ms, 2s "
                         "(number without unit = Hz; default 2hz). Higher rates add sampler overhead")
    ap.add_argument("--monitor-interval", type=float, default=None,
                    help="sampling interval in s (legacy option, alternative to --sample-rate)")
    ap.add_argument("--watch", action="append", default=[], metavar="PROCESS",
                    help="additional process name to watch (e.g. CSFalconService.exe); repeatable")
    ap.add_argument("--quiet-seconds", type=float, default=3.0, help="idle check duration before start (default 3)")
    ap.add_argument("--runs", type=int, default=10,
                    help="measured runs per test (default 10; use 20-30 for 10 ms tests)")
    ap.add_argument("--warmup", type=int, default=1, help="warmup runs, not counted (default 1)")
    ap.add_argument("--skip-heavy", action="store_true", help="omit tests marked [heavy]")
    ap.add_argument("--timeout", type=float, default=180.0, help="timeout per invocation in s")
    ap.add_argument("--out", default="bash_bench_results", help="output directory")
    ap.add_argument("--seed", type=int, default=None, help="make random test order reproducible")
    args = ap.parse_args()

    if args.seed is not None:
        random.seed(args.seed)
    if args.console != "inherit" and os.name != "nt":
        ap.error("--console needs Windows")
    global CREATION_FLAGS
    CREATION_FLAGS = CONSOLES[args.console]

    repo = str(Path(args.repo).resolve())
    out_dir = Path(args.out).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    tests = [t for t in TESTS if not (args.skip_heavy and t[3])]
    if args.skip_cc:
        tests = [t for t in tests if t[1] not in ("cc", "create")]
    if args.skip_plain:
        tests = [t for t in tests if t[1] != "plain"]
    if not tests:
        ap.error("no tests remaining (check --skip-heavy/--skip-cc/--skip-plain)")

    work = Path(tempfile.mkdtemp(prefix="bash_bench_"))
    if not args.keep:
        atexit.register(shutil.rmtree, work, ignore_errors=True)
    create_script = work / "create_snapshot.sh"
    create_script.write_text(CREATE_SNAPSHOT_SH, encoding="utf-8", newline="\n")
    create_script_posix = create_script.as_posix()   # C:/Users/... - understood by MSYS and native shells
    fixtures = make_fixtures(work) if any(t[1] == "plain" for t in tests) else None

    variants = [Variant("git-lean", args.git, lean=True), Variant("w64dk", args.w64),
                Variant("orig", args.orig)]
    for spec in args.shell:
        name, _, path = spec.partition("=")
        if not path:
            ap.error(f"--shell expects NAME=PATH, got: {spec}")
        variants.append(Variant(name.strip(), path.strip()))
    seen = set()
    for v in variants:
        if v.name in seen:
            ap.error(f"duplicate variant name: {v.name}")
        seen.add(v.name)
    if args.only:
        wanted = [x.strip() for x in args.only.split(",") if x.strip()]
        unknown = [x for x in wanted if x not in [v.name for v in variants]]
        if unknown:
            ap.error(f"--only: unknown variant(s) {unknown}; available: {[v.name for v in variants]}")
        variants = [v for v in variants if v.name in wanted]

    for v in variants:
        v.snap = (work / f"snap_{v.name}.sh").as_posix()
        v.cwdfile = (work / f"cwd_{v.name}.txt").as_posix()

    base_env = os.environ.copy()
    bash_env_value = base_env.get("BASH_ENV") or base_env.get("ENV") or ""
    if args.bash_env == "clear":
        base_env.pop("BASH_ENV", None)
        base_env.pop("ENV", None)
    base_env["BENCH_LOAD_RC"] = "0" if args.bash_env == "clear" else "1"
    base_env["BENCH_FIX"] = fixtures.as_posix() if fixtures else ""
    envinfo = {"console": args.console, "bash_env": args.bash_env, "bash_env_value": bash_env_value,
               "msystem": os.environ.get("MSYSTEM", ""),
               "path_head": os.environ.get("PATH", "").split(os.pathsep)[:5]}

    floor_exe = None
    if args.floor:
        floor_exe = str(Path(args.floor).resolve())
        if not Path(floor_exe).is_file():
            sys.exit(f"--floor: {floor_exe} not found")
        _, rc, _o, _e = run([floor_exe], repo, base_env, args.timeout)
        if rc != 0:
            sys.exit(f"--floor: {floor_exe} exited with rc={rc}")

    print(f"Python {platform.python_version()} on {platform.platform()}")
    print(f"Repo/working dir: {repo}")
    print(f"Console: {args.console}")
    print(f"Temp: {work}" + ("" if not args.keep else " (kept)"))
    print(f"Tests: {len(tests)}  (cc={sum(1 for t in tests if t[1] == 'cc')}, "
          f"plain={sum(1 for t in tests if t[1] == 'plain')})")
    if bash_env_value:
        state = "ignored (--bash-env clear)" if args.bash_env == "clear" else "active; --bash-env clear measures without profile"
        print(f"BASH_ENV={bash_env_value} ({state})")
    if os.environ.get("CLAUDECODE") or os.environ.get("MSYSTEM"):
        print("NOTE: This script appears to be running inside Claude Code or Git Bash. "
              "For cleaner results, run it directly from cmd.")

    print("\n=== Preflight ===")
    for v in variants:
        preflight(v, repo, base_env, create_script_posix, args.timeout, tests)
    active = [v for v in variants if not v.disabled]
    if not active:
        print("\nNo runnable variant - aborting.")
        return 2

    # ---------------------------------------------------------------- Start monitoring
    mon, sysinfo, quiet, before = None, {}, None, {}
    if args.sample_rate is not None and args.monitor_interval is not None:
        sys.exit("do not specify both --sample-rate and --monitor-interval")
    try:
        interval = (parse_rate(args.sample_rate) if args.sample_rate is not None
                    else args.monitor_interval if args.monitor_interval is not None else 0.5)
    except ValueError as e:
        sys.exit(str(e))
    if interval <= 0:
        sys.exit("sampling interval must be greater than 0")
    if not args.no_monitor:
        if interval < 0.05:
            print(f"NOTE: {1 / interval:.0f} Hz is very high; each sample enumerates all processes on Windows "
                  "(Toolhelp32) and affects the benchmark itself. Recommended: at most 20 Hz.")
        elif interval > 5:
            print(f"NOTE: {interval:.1f} s interval is coarse; short load spikes may be missed.")
        try:
            sysinfo = system_info(repo)
            pca = sysinfo.get("PcaSvc PID") or None
            watch = (DEFAULT_WATCH_WIN if IS_WIN else []) + args.watch
            mon = Monitor(interval, watch, pca)
            mon.label = ("quiet", "")
            mon.start()
            if args.quiet_seconds > 0:
                print(f"\nIdle check: observing {args.quiet_seconds:.1f} s without load ...", flush=True)
                t_q = time.perf_counter()
                time.sleep(args.quiet_seconds)
                quiet = mon.window(t_q, time.perf_counter())
                print("  " + (fmt_window(quiet, mon.active_keys(), mon.unreadable()) or "no samples"))
            before = mon.all_cpu()
        except Exception as e:
            print(f"\nSystem monitoring unavailable ({e!r}); continuing without it.")
            mon = None

    # ---------------------------------------------------------------- Measurement
    samples = {(t[0], v.name): [] for t in tests for v in active}
    timeouts = {(t[0], v.name): 0 for t in tests for v in active}
    raw_rows = []     # (test, variant, run, seconds, rc); rc=None on timeout
    raw_count = {}
    floor_samples = []
    rounds = args.warmup + args.runs
    print(f"\n=== Measurement: {args.warmup} warmup + {args.runs} measured runs, randomized order per test ===")
    t_start = time.perf_counter()
    round_times = []
    for r in range(rounds):
        t_round = time.perf_counter()
        tag = "warmup" if r < args.warmup else f"{r - args.warmup + 1}/{args.runs}"
        for test in tests:
            name = test[0]
            order = active[:]
            random.shuffle(order)   # shuffle order against drift (cache, Defender, clock)
            for v in order:
                if name in v.skip:
                    continue
                argv, env = prepare(v, test, base_env, create_script_posix)
                if mon:
                    mon.label = (name, v.name)
                dt, rc, _o, _err = run(argv, repo, env, args.timeout)
                if r < args.warmup:
                    continue
                key = (name, v.name)
                raw_count[key] = raw_count.get(key, 0) + 1
                raw_rows.append((name, v.name, raw_count[key], dt, rc))
                if rc is None:
                    timeouts[key] += 1
                elif rc == 0:
                    samples[key].append(dt)
        if floor_exe:
            dt, rc, _o, _err = run([floor_exe], repo, base_env, args.timeout)
            if r >= args.warmup and rc == 0:
                floor_samples.append(dt)
                raw_rows.append(("floor", "floor", len(floor_samples), dt, rc))
        now = time.perf_counter()
        round_times.append(now - t_round)
        elapsed = now - t_start
        eta = elapsed / (r + 1) * (rounds - r - 1)
        extra = (" | " + fmt_window(mon.window(t_round, now), mon.active_keys(), mon.unreadable())) if mon else ""
        print(f"  Run {tag} done  ({elapsed:6.0f} s elapsed, ~{eta:5.0f} s left){extra}", flush=True)

    # The same program all along: if its time moves, so did the machine
    if len(floor_samples) >= 6:
        third = len(floor_samples) // 3
        first = statistics.median(floor_samples[:third])
        last = statistics.median(floor_samples[-third:])
        if max(first, last) > 1.15 * min(first, last):
            print(f"WARNING: the floor moved from {first * 1000:.1f} to {last * 1000:.1f} ms during the "
                  "run: something else is using the machine. Discard these results and repeat.")

    sysrep = None
    if mon:
        mon.stop()
        after = mon.all_cpu()
        sysrep = build_system_report(mon, before, after, time.perf_counter() - t_start, quiet,
                                     round_times, args.warmup, sysinfo)
        write_system_csv(mon, out_dir / "bench_system.csv")

    # ---------------------------------------------------------------- Summary
    with open(out_dir / "bench_raw.csv", "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["test", "variant", "run", "seconds", "rc"])
        for tname, vname, i, dt, rc in raw_rows:
            w.writerow([tname, vname, i, f"{dt:.6f}", "" if rc is None else rc])

    names = [v.name for v in active]
    baseline = args.baseline if args.baseline in names else ("w64dk" if "w64dk" in names else names[0])
    summary = []
    for name, *_ in tests:
        for v in active:
            vals = sorted(samples[(name, v.name)])
            row = {"test": name, "variant": v.name, "n": len(vals),
                   "timeouts": timeouts[(name, v.name)], "skipped": v.skip.get(name, "")}
            if vals:
                row.update(median=statistics.median(vals), p10=pct(vals, 10), p90=pct(vals, 90),
                           min=vals[0], max=vals[-1])
            summary.append(row)

    floor_med = statistics.median(floor_samples) if floor_samples else None
    if floor_med is not None:
        summary.append({"test": "floor", "variant": "floor", "n": len(floor_samples),
                        "timeouts": 0, "skipped": "",
                        "median": floor_med, "p10": pct(floor_samples, 10), "p90": pct(floor_samples, 90),
                        "min": min(floor_samples), "max": max(floor_samples)})

    with open(out_dir / "bench_summary.csv", "w", newline="", encoding="utf-8") as f:
        cols = ["test", "variant", "n", "median", "p10", "p90", "min", "max", "timeouts", "skipped"]
        w = csv.DictWriter(f, fieldnames=cols)
        w.writeheader()
        for row in summary:
            w.writerow({k: (f"{row[k]:.4f}" if isinstance(row.get(k), float) else row.get(k, "")) for k in cols})

    info = {
        "python": platform.python_version(),
        "platform": platform.platform(),
        "repo": repo,
        "runs": args.runs,
        "warmup": args.warmup,
        "env": envinfo,
        "fixtures": {"lines": FIX_LINES, "glob": FIX_GLOB},
        "tests": [{"name": t[0], "kind": t[1], "heavy": t[3]} for t in tests],
        "floor": None if floor_med is None else {"exe": floor_exe, "n": len(floor_samples),
                                                 "median": floor_med},
        "system": None if not sysrep else {k: sysrep[k] for k in
                  ("interval", "keys", "info", "error", "quiet", "round_times", "top", "drift", "hints", "overall")},
        "variants": {v.name: {"exe": v.exe, "lean": v.lean, "disabled": v.disabled,
                              "skipped": v.skip, "info": v.info} for v in variants},
    }
    (out_dir / "bench_info.json").write_text(json.dumps(info, indent=2, ensure_ascii=False), encoding="utf-8")

    # Markdown table: median [P10-P90] in seconds, factor vs. baseline
    med = {(r["test"], r["variant"]): r.get("median") for r in summary}
    spread = {(r["test"], r["variant"]): (r.get("p10"), r.get("p90")) for r in summary}
    header = "| Test | " + " | ".join(v.name for v in active) + " |"
    print("\n=== Result: median in s [P10-P90], (factor vs. %s) ===\n" % baseline)
    print(header)
    print("|" + "---|" * (len(active) + 1))
    for name, *_ in tests:
        cells = []
        b = med.get((name, baseline))
        for v in active:
            m = med.get((name, v.name))
            if m is None:
                reason = "skipped" if name in v.skip else ("Timeout" if timeouts[(name, v.name)] else "-")
                cells.append(reason)
                continue
            lo, hi = spread[(name, v.name)]
            cell = f"{m:.3f} [{lo:.3f}-{hi:.3f}]"
            if b and v.name != baseline:
                cell += f" ({m / b:.2f}x)"
            cells.append(cell)
        print(f"| {name} | " + " | ".join(cells) + " |")

    print("\ncc_* = Claude Code form (login + snapshot), p_* = OpenCode form (bash -c CMD)")

    if floor_med is not None:
        print(f"\nProcess floor ({Path(floor_exe).name}): {floor_med:.3f} s")
        for v in active:
            b = med.get(("bare", v.name))
            if b is not None:
                print(f"  bare - floor, {v.name}: {b - floor_med:.3f} s")

    snaps = [v for v in active if "snapshot_bytes" in v.info]
    if snaps:
        print("\nSnapshot size: " + ", ".join(
            f"{v.name}={v.info.get('snapshot_functions', '?')} fn/{v.info['snapshot_bytes'] / 1024:.1f} KB"
            for v in snaps))
    for v in variants:
        if v.disabled:
            print(f"Variant {v.name} disabled: {v.disabled}")
        for t, why in v.skip.items():
            print(f"{v.name}: {t} skipped ({why})")

    problems = []
    for v in variants:
        if v.disabled:
            problems.append(f"Variant {v.name} disabled: {v.disabled}")
        for t, why in v.skip.items():
            problems.append(f"{v.name}: {t} skipped ({why})")
    for row in summary:
        if row["test"] != "floor" and row["timeouts"]:
            problems.append(f"{row['variant']}/{row['test']}: {row['timeouts']} timeout(s)")
    if args.floor and floor_med is None:
        problems.append("--floor produced no valid measurement")
    if args.strict and problems:
        print("\nERROR (--strict):")
        for p in problems:
            print("  " + p)
        return 1

    if sysrep:
        print_system_report(sysrep)
    print(f"\nFiles: {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
