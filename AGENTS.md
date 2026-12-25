# Unabashed

- Target GNU Bash 5.3 behavior. Write original code, tests and help text; use Bash only as a reference. Check `notes/issues.md` for accepted differences and record newly discovered unresolved gaps there.
- Unity build: compile `main_win32.cpp` or `libunabashed_win32.cpp` for the shell or library. `src/unabashed.cpp` owns the core include order and `sh_main`. Keep the core free of the C++ standard library, exceptions and RTTI, and the executable CRT-free.
- For `os_*` changes, keep `src/api.cpp`, `src/dispatch.cpp` and the tables in `src/win32.cpp` and `src/vos.cpp` in sync. If implementations must adapt, bump `OSVTABLE_VERSION` and add a version note in `src/api.cpp`. Keep `version` and `write` in place for mismatch reporting.
- Windows selects native paths only for `sh`, `ash` or `lash` without an install `etc/fstab`. All other cases, including `unabashed.exe`, default to MSYS paths.

## Implementation rules

- Every session should follow `notes/plan.md`, including its performance goals and reference to `notes/perf.md`.
- Use `notes/research/` for Bash and Readline behavior and the milestone notes (`notes/m*.md`) for implementation decisions. `notes/design/` and `notes/plan.md` include superseded proposals and platform targets. Check the current source and runners before following old instructions.
- Parse and execute one complete input unit at a time: aliases and `shopt` changes can affect the next parse. Preserve expansion-time errors, quoting, field splitting and globbing. Check diagnostics, line numbers, status and side effects as well as stdout. Give fast paths a fallback to the general case.
- Keep temporary allocations in scratch arenas. Copy anything that outlives scratch into its owner's storage. Synchronous subshells roll back a journal: record writes below the store watermark and preserve the old data until rollback (`src/shell.cpp`).
- Shell tasks run cooperatively. Keep escapes within their fiber, close unused pipe ends promptly and join tasks before reclaiming memory they reference. Count pipe ends per `File`, not per descriptor. Preserve unread bytes across `read`, timeouts and handoff to children (`notes/m3a.md`, `notes/m3b.md`).
- When adding shell state, review `vproccopy` in `src/proc.cpp`. Concurrent virtual processes have private stores. Background process images must be self-contained, including strings, code and caches. Even stale pointers in allocation padding can fail the VOS audit (`notes/m5b.md`).
- Keep path rules, target classification, argument/environment conversion and command-line quoting in the core. The Win32 layer receives native paths and passes `Spawn.cmdline` verbatim. Test both native and MSYS children (`notes/m5a.md`). Preserve XP I/O fallbacks for newer Windows APIs.
- For library changes, check `notes/library.md` and `src/libwin32.cpp` for host isolation and resource cleanup. Gate library-only core paths with `if constexpr (LIBMODE)` and review `libvtable` overrides when adding OS operations.

## `bash.exe` performance

Prioritize startup, `bash.exe -c` latency and script throughput while preserving Bash 5.3 behavior and MSYS path handling. Measure on Windows x64 in w64devkit from the repo root. Use the same compiler, flags and environment for both builds. Do not test `-O3` for `bash.exe` on either GCC or clang: it gave no consistent gain and slowed b8 under clang (+46%), so comparing it is not worth the runs. `notes/perf.md` collects unmeasured ideas; `notes/m8.md` and `notes/shellbench.md` cover past measurements and rejected optimizations.

### Script throughput

Build the baseline before editing, then rebuild after the change:

```sh
gcc -nostartfiles -fno-exceptions -O2 -o bash-before.exe main_win32.cpp
# After editing:
gcc -nostartfiles -fno-exceptions -O2 -o bash.exe main_win32.cpp
sh bench/run "$PWD/bash-before.exe" "$PWD/bash.exe"
```

- Use absolute paths: the runner changes directories. It checks combined stdout/stderr checksums, then times each shell once in seconds. It only warns on mismatches. Resolve differences and check for failures before trusting times. Repeat close results and report before/after medians.
- Default `b1`–`b13` require Bash. Prefix the command with e.g. `BENCH='b5 b6 b11'` for patterns, reads and globbing. Windows `b12` is dominated by `cat` launches; use `p6` to isolate builtin work. Use `BENCH='p1 p2 p3 p4 p5 p6'` for comparisons with POSIX shells such as BusyBox `sh`.
- `b16` (missing commands), `b17` (configure's small programs) and `b18` (array ends) also run on request. A shell without a console, as agents start it, is a case of its own: measure it with `bench/bash_bench.py --console none`.
- For completion startup, set `BENCH=b14` and `BASH_COMPLETION` to the absolute path of an external bash-completion checkout's `bash_completion` file.

### Startup and short commands

Set `GITBASH` to Git for Windows' actual `usr/bin/bash.exe`. Use the same baseline as the native driver for both runs (`-d` copies it as `sh.exe`); the default BusyBox driver's polling inflates external program timings. Use a dedicated work directory outside the repo and `%TEMP%`. The runner recreates its scratch repository and is not write-confined.

```sh
export GITBASH='C:/Program Files/Git/usr/bin/bash.exe'  # adjust to your install
for shell in "$PWD/bash-before.exe" "$PWD/bash.exe"; do
    sh bench/agent/run -n 5 -d "$PWD/bash-before.exe" C:/scratch/ub-bench "$shell"
done
```

Compare median **ms per command**: `exit` is bare startup, `noop` adds the snapshot and wrapper, and `full` is end-to-end latency. `floor` measures a trivial process and `ext` the external programs alone. Treat `own = full - ext - floor` as an estimate. Omit the final shell argument to measure Git Bash.

## Build and verify

**Windows x64 (x86_64) only** for `bash.exe`, the library, tools and tests. `win32` names the Windows API. Run these commands from the repo root in x64 w64devkit:

```sh
cmake -B build -G Ninja
cmake --build build --target unabashed check
build/tests.exe t/exec/100-param-default.sh
```

- For quick iteration, `cmake --build build --target fast` builds only `build/fast.exe` (`-O0`). `sh tools/fast-check t/exec/1206-scalar-append.sh` builds only `fast-tests.exe` (`-Og`) and runs the built-ins plus named fixtures. Use the regular `check` for UBSan and `-O2` for timing.
- `check` and `fast-check` CMake targets run only built-in virtual OS (VOS) tests. Pass `.sh` or `.ed` paths explicitly to compare sibling `.spec` or `.screens` files. Watch for `SKIP`: missing or malformed specs can still exit successfully.
- `build/tests.exe --run --personality native SCRIPT.sh` prints output and status without comparing. Set `# personality: native` or `# personality: msys` explicitly in Windows VOS fixtures.
- `t/unit/*_test.cpp` are separate programs outside CMake. Their headers give build and replay commands.
- `cmake --build build --target check-lib` checks both library objects and builds the x64 hosts.
- Run the host checks from the Windows system drive (`/Windows` must resolve). From a build directory there, use `HOME="$PWD" BASH_ENV= ./ubhost.exe --check --quick` to keep startup commands out of access and trace logs.

## Fixtures and real Windows tests

- Keep randomized tests on pure functions or the VOS. For scheduling changes run `build/tests.exe --chaos 20 SCRIPT.sh`. For background jobs test both the default image path and `build/tests.exe --fibers SCRIPT.sh` (`--fibers` must come first). The test build already enables store poisoning and checks image closure.
- Add a focused regression fixture for behavior changes. For editing and completion, compare rendered text and cursor position after each key using `t/edit/*.ed` and `.screens`, rather than matching terminal escape bytes.
- Record Bash goldens with `sh tools/record t/exec/NAME.sh`. Build the oracle with `docker build -f tools/Dockerfile.bash53 -t unabashed/bash53 .` using the ignored root `bash-5.3.tar.gz`; rebuild after changing `src/fakes.cpp`. Preserve byte counts and line endings in specs.
- Run curated scripts only with `sh t/win32/run -s build/unabashed.exe -x C:/scratch/ub-win [TEST.sh...]`. Use a dedicated directory outside the repo and `%TEMP%`, never `/c/...`. `-x` repeats tests with XP I/O.
- `t/win32` cases 014 and 015 need `busybox sh`. If the kit omits that applet, put a full BusyBox executable first on `PATH` when running the suite.
- `t/msys/run` takes the same arguments. Set `GITBASH` to Git's `usr/bin/bash.exe` (the `bin/` launcher is unsuitable). These runs are not write-confined. VOS runs only `# vos` cases; use forward slashes in `t/msys/` paths so the runner detects them.

## Tools

- Pipe output through `head`, `tail`, or `grep` to reduce result size. Avoid `cat` on large files — use Read with offset/limit instead.

## Sub-agents

- Parallelize, and delegate as many tasks as possible to sub-agents. Start independent ones together in one message.
- Sub-agents run on a smaller model and see none of the conversation, so give each a very precise prompt: the goal, exact file paths and line ranges, the commands to run, what to leave alone, what counts as done, and the exact format and length of the answer.
- Give each sub-agent one narrow task. Never let two edit the same files at once, and do not run timings while others are busy.
- Check their results before relying on them.

## Commits

- Write short commit messages: a one-line subject, plus at most a few lines of body when the reason is not obvious.
- Do not add `Co-Authored-By` or other attribution lines, including ones for Claude or any model.
