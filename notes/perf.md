# Performance ideas

Status: partly implemented. The original review below is a list of
hypotheses, with line numbers from 2026-12-15. See the measurements
for the first batch below.

Related: m8.md (the last performance milestone, its benchmarks and the
ideas it rejected), shellbench.md (measured builtin shortcuts and
dropped ideas), `bench/bash_bench.py` (Windows end-to-end comparison of
unabashed `bash.exe` with Git for Windows Bash, using direct CreateProcess
launches and a Claude Code-style snapshot/eval wrapper), and
research/perf.md (where GNU bash is slow; a review of bash, not of this
code). Run `bash_bench.py` with `--w64` naming the build under test and
`--git` naming Git for Windows' `usr/bin/bash.exe`; use `--skip-heavy` for a
short pass. It complements `bench/run` with cold `-c`/login startup,
snapshot creation and realistic external-command workloads.


## First Windows x64 measurements (2026-12-15)

Changes measured together: load before exchanging signal words (2),
guard console detection (M), buffer PE reads (R), avoid redundant
shell and lexer zeroing (P), skip redundant peeks and take complete
plain lines directly from the read buffer (N, steps 1–2), and improve
sorting and glob allocation (4/I/O). The sort recognizes whole sorted
and strictly reversed inputs, then uses insertion runs and alternating
merge buffers for other inputs. No cross-command file read-ahead.

Both binaries built with the README `-O2` command. `bench/run` medians
in seconds, three timings each in order after/before, before/after,
after/before. All checksums matched with the 50,000-entry b11 fixture
in place. The first attempt, which included a failed directory rename
during fixture setup, is excluded.

| Workload | Before | After |
|---|---:|---:|
| b1 arithmetic | 1.36 | 1.37 |
| b2 append | 0.96 | 0.95 |
| b3 indexed arrays | 1.04 | 1.04 |
| b4 associative arrays | 0.72 | 0.74 |
| b5 patterns | 0.20 | 0.19 |
| b6 read loops and mapfile | 2.13 | 1.77 |
| b7 command substitution | 1.31 | 1.11 |
| b8 builtin pipelines | 0.24 | 0.25 |
| b9 functions | 1.01 | 1.01 |
| b10 dynamic scope | 0.10 | 0.10 |
| b11 globbing | 0.67 | 0.60 |
| b13 printf | 0.46 | 0.46 |
| p3 file reads and splitting | 0.71 | 0.61 |
| p4 command substitution | 0.13 | 0.13 |
| p6 here-docs, pipelines and printf | 0.12 | 0.11 |
| Sum of medians | 11.16 | 10.44 |

`bench/agent/run -n 5 -d "$PWD/bash-before.exe"` with the same driver
and Git install for both shells, 52 commands, medians in ms/command.
The full run gave exit 10.6 → 9.2, noop 11.5 → 10.5, full 46.3 → 46.0.
A separate run of those three modes in the opposite build order gave
11.3 → 10.2, 12.1 → 11.8, 49.9 → 48.9. External-only times varied more
than the full-run difference, so the end-to-end gain is inconclusive.

## Second Windows x64 measurements (2026-12-15)

Baseline: the first batch above (`bash-round2-before.exe`). Both builds
use the README `-O2` flags. This round adds:

- N: one 16 KiB window for a private, read-only disk handle, with
  relative seeks inside the window handled in memory. Synchronize the
  kernel offset before handing the handle off. Skip inherited handles.
- Q: use the selected command path for `_=` (including `hash -p`),
  and keep the winning PATH candidate's native path, extension and
  stat for the immediate spawn. Library hosts retain independent probes.
- C: cache the last MSYS child environment conversion outside the store,
  keyed by actual export strings, child kind, cwd and BASHPID. This
  covers temporary assignments, functions and `_=` even across rollback.
  The export collection and the filesystem-dependent `.exe` probes
  still run. The snapshot is bounded at 64 KiB; larger inputs bypass it.

Run with `BENCH='b6 p3 b15' BENCH_ARGV=/c/scratch/ub-bench/bin sh bench/run
"$PWD/bash-round2-before.exe" "$PWD/bash.exe"` after `bench/agent/run`
has built `argv.exe` in that work directory. Medians of three runs in
seconds, alternating order, checksums equal:

| Workload | Before | After | Time saved |
|---|---:|---:|---:|
| b6 file, pipe, process substitution and mapfile | 1.75 | 1.24 | 29% |
| p3 file reads and splitting | 0.59 | 0.33 | 44% |
| b15 100 native launches, argv at end of PATH | 1.36 | 1.06 | 22% |

The b15 result depends on PATH length (about 27 entries here). A
separate five-run comparison of 100 launches by absolute path with
200 additional exported path values took 1.066 → 1.048 s (1.7%).
For a fresh shell per command, `bench/agent/run` with `BENCH_MODES='full
exit'`, five rounds and the same baseline driver gave 46.3 → 46.8 ms
full and 10.0 → 9.4 ms exit. Reversing the order gave 46.9 → 46.0 ms
full and 10.4 → 9.4 ms exit. No clear end-to-end change for that batch.

## Third Windows x64 measurements (2026-12-15)

Round 3: attribute-only file queries (A, `ST_NOEXEC`, OS table v12),
disk handle type cache (G), literal here-documents and batched literal
expansion (5, 6), default IFS table (8), ASCII conversion and uninitialized
UTF-16 buffers (12/H). Reparse points still use the handle path; `-ef`
and `-x` still request full metadata.

`bash-round3-before.exe` vs `bash.exe`, both `-O2`. Three timings each
in alternating order, median seconds. Targeted `-c` loops include shell
startup. The last two rows use `BENCH='b11 b13' sh bench/run`.

| Workload | Before | After |
|---|---:|---:|
| 20k `[[ -f README.md ]]` | 0.5507 | 0.3022 |
| 20k `[[ ! -e no-such-ub-file ]]` | 0.3466 | 0.3363 |
| 10k `read -r` from 4096 literal bytes, unquoted here-doc delimiter | 0.3724 | 0.1149 |
| 100k quoted assignments, `${s}` between two 120-byte literal runs | 0.2842 | 0.1499 |
| 300k `: $s`, `s=hello.c`, default IFS | 0.2324 | 0.2354 |
| b11 globbing | 0.61 | 0.60 |
| b13 printf | 0.46 | 0.45 |

The last three differences are small relative to the spread of the runs.

## Fourth Windows x64 measurements (2026-12-15)

Round 4: compiled `[[ =~ ]]` regex cache (10) and a four-entry compiled
glob cache for `case` and `[[ == ]]` (B), both in fixed bounded blocks
from the scheduler arena, outside rollback and child images, falling back
to scratch compilation when a program outgrows its block (`Mem.overflow`);
literal, `*lit` and `lit*` pattern shortcuts; a one-entry UTF-8 position
cursor for `${s:i:n}` on owned scalars of 256+ bytes, cleared on store
recycling and subshell exit (S); single-byte `find`/`rfind` and word-wise
`compare` (9).

`bash-round4-before.exe` vs `bash.exe`. Targeted `-c` loops, median of
three alternating runs; b5, b11 and p5 one run each with `bench/run`.

| Workload | Before | After |
|---|---:|---:|
| 100k `[[ $s =~ ^[a-z]+[.](c\|h)$ ]]` | 0.6656 | 0.3406 |
| 100k `[[ $s == *.@(c\|h) ]]` | 0.1443 | 0.1175 |
| 100k `[[ $s == *.c ]]` | 0.1030 | 0.0817 |
| 40k `c=${s:i:1}`, 40,000-byte C.UTF-8 value | 0.1550 | 0.0659 |
| b5 | 0.23 | 0.18 |
| b11 | 0.75 | 0.68 |
| p5 | 0.50 | 0.46 |

## Fifth Windows x64 measurements (2026-12-15)

Round 5: `memcpy`/`memset` with overlapping head and tail stores up to 32
bytes and `rep movsb`/`stosb` above, word-wise `memcmp` (1, no loops, so
GCC cannot turn them back into self-calls; checked in the disassembly);
`push` reallocations without zeroing the slots they copy (3); `sclone`
writes each byte once, the copy then zeros over the rest of its block, so
image slack stays clean (7); `simpleprep` reuses its `findfunc` and
builtin results (E); plain argument words, with no declaration,
assignment or array-reference builtin, expand in one `expandwords` call
(F). Not done: D, U3.

`bash-round5-before.exe` vs `bash.exe`, `bench/run`, medians of 2-3 runs
in alternating order (b1, b2 and b7 include a third pass interleaved
with a build of round 5 with the old `memcpy`/`memset`):

| Benchmark | Before | After |
|---|---:|---:|
| b1 | 1.39 | 1.42 |
| b2 | 0.98 | 0.83 |
| b3 | 1.02 | 1.00 |
| b4 | 0.73 | 0.73 |
| b5 | 0.17 | 0.18 |
| b6 | 1.27 | 1.30 |
| b7 | 1.28 | 1.10 |
| b8 | 0.25 | 0.26 |
| b9 | 1.02 | 1.02 |
| b10 | 0.10 | 0.10 |
| b11 | 0.64 | 0.63 |
| b13 | 0.48 | 0.48 |

b2's gain comes from the core changes and b7's from the mem functions:
the build of round 5 with the old functions times like the baseline on
b7 and like round 5 on b2. b1, b6 and the rest are within the spread of
the runs. b12 took 77.9 s before and 73.8 s after, dominated by `cat`
launches; it ran once and was then stopped.

## Sixth Windows x64 measurements (2026-12-15)

U3: `printfmt` copies literal runs up to the next `%` or `\` with one
`print`. `bash-u3-before.exe` vs `bash.exe`, medians of three alternating
runs: 200k `printf -v` with a 50-byte literal format 0.323 → 0.293 s;
200k `printf -v x "%s:%d"` 0.273 → 0.274 s; b13 0.48 → 0.46 s (spread).

`bench/agent/run -n 5 -d "$PWD/bash-before.exe"`, original
`bash-before.exe` against rounds 1-5 plus U3, three runs each in the
order before, after, before, after, after, before. Modes full, ext and
floor; ms per command, median of the three:

| Mode | Original | Now |
|---|---:|---:|
| full | 50.2 | 47.6 |
| ext | 33.4 | 33.1 |
| floor | 11.5 | 11.1 |
| own (full - ext - floor) | 5.4 | 3.6 |

Single runs vary by several ms per command: an earlier pair of runs
with modes exit, noop and full had the current build 3-5 ms slower on
full, and a bisection over the saved round baselines gave the same
binary 58.0 and then 50.4. Only the interleaved three-way comparison
with ext and floor is reliable; it puts the shell's own time per agent
command about a third lower than the original.

## Seventh Windows x64 measurements (2026-12-15)

Round 7 adds the remaining high-impact items:

- T: native `i64` (`hasnum`/`num`) on `Value` with lazy `str`
  materialization (`valstr`, `setvarint`, `parsecani64`, `findvarhash`),
  `ArithEnv::getint` in `arithevalident`, and a 16-slot pure-arithmetic
  bytecode cache (`ArithCache` / `arithfast`) on `Sched` outside the
  journaled store and process images. Subscripts, errors, dynamic,
  nameref, array, readonly, hooked variables, non-decimal values, and
  multi-write expressions decline to `arith()`.
- U4: 8-slot `ParseCache` (`Sched::comsub`) with bounded 16 KiB arena
  compilation (`compilecomsub`) for single-unit `$(...)` and `${ ...; }`
  bodies in `runsource1`, keyed on source bytes, parser option flags,
  and starting line number, with active-depth eviction protection.
- D: `keepcmdtext` reuses `sh->cmdtext`'s owned store block when
  `!st->hold` and the new text fits the same free-list size class.

`bash_orig.exe` vs `bash.exe` (both `-O2`), single `bench/run` pass
across `b1`–`b11`, `b13`, and `p1`–`p6`, all checksums equal:

| Benchmark | `bash_orig.exe` | `bash.exe` |
|---|---:|---:|
| b1 arithmetic | 1.50 | 0.76 |
| b2 append | 2.44 | 0.84 |
| b3 indexed arrays | 1.12 | 0.78 |
| b4 associative arrays | 0.77 | 0.62 |
| b5 patterns | 0.20 | 0.16 |
| b6 read loops & mapfile | 2.26 | 1.33 |
| b7 command substitution | 1.52 | 1.18 |
| b8 builtin pipelines | 0.26 | 0.29 |
| b9 functions | 1.06 | 1.08 |
| b10 dynamic scope | 0.12 | 0.08 |
| b11 globbing | 0.76 | 0.60 |
| b13 printf | 0.52 | 0.47 |
| p1 POSIX arithmetic | 0.76 | 0.65 |
| p2 POSIX strings | 1.37 | 1.31 |
| p3 file reads & splitting | 0.71 | 0.33 |
| p4 command substitution | 0.16 | 0.16 |
| p5 patterns | 0.50 | 0.47 |
| p6 here-docs & printf | 0.12 | 0.12 |
| Sum (`b1`–`b11`, `b13`) | 12.53 | 8.19 |
| Sum (all 18) | 16.15 | 11.23 |

## Cumulative (2026-12-15)

`bench/run` seconds: the original `bash-before.exe` from the first table
and round 5's `bash.exe` from the table above. These are separate sessions
on one machine, and timings drifted between sessions (b7 measured 1.11
after round 1 but 1.28 on round 4's binary), so compare only large
differences. The targeted loops in rounds 3 and 4 show the
per-feature gains more clearly.

| Benchmark | Original | Round 5 |
|---|---:|---:|
| b1 | 1.36 | 1.42 |
| b2 | 0.96 | 0.83 |
| b3 | 1.04 | 1.00 |
| b4 | 0.72 | 0.73 |
| b5 | 0.20 | 0.18 |
| b6 | 2.13 | 1.30 |
| b7 | 1.31 | 1.10 |
| b8 | 0.24 | 0.26 |
| b9 | 1.01 | 1.02 |
| b10 | 0.10 | 0.10 |
| b11 | 0.67 | 0.63 |
| b13 | 0.46 | 0.48 |
| Sum | 10.20 | 9.05 |

## Review of 2026-12-20: remaining candidates

A sampling profile of HEAD (`-O2 -fno-omit-frame-pointer`, RIP plus RBP
chain about once per ms, from a ctypes sampler outside the repository;
frame pointers cost nothing measurable), subsystem reviews, and scratch
prototypes timed against an unmodified build with the same flags.
Ryzen 5500U (Zen 2, no FSRM).

On this machine a file-system call on C: costs 100-150 us (an
antivirus or filter driver), about 18 us on D:. b7 (77% of samples in
CreateFileW for `$(<file)`) and file-test loops on C: measure that
driver, not the shell; time file-system changes on D:.

Profile shape: `simpleprep` + `expandwords` + `runsimple` take 15-30%
of b9, p1, p3, p5 and b13; `memcpy` and `memset` take 84% of b2 (line 2);
`revstr` takes 63% of p2; b11 is about half kernel directory listing;
`bash -c` runs are almost all loader, child and teardown time.

Items 1-5 and 7 below are implemented (`fixedspan`, `selfappend`,
image-only slack clearing in `sclone`, `AO_ELEM`, `nullsink`, and the
plain `local` fast path). Element reads that keep declining, or name a
variable that is no indexed array when compiled, stop using the bytecode,
which kept b4 from paying twice.
`bash-before.exe` (HEAD) vs `bash.exe`, both README `-O2`, `bench/run`,
medians of three alternating rounds, all checksums equal:

| Benchmark | Before | After |
|---|---:|---:|
| b1 | 0.80 | 0.77 |
| b2 | 0.84 | 0.14 |
| b3 | 0.74 | 0.73 |
| b4 | 0.62 | 0.63 |
| b5 | 0.16 | 0.16 |
| b6 | 1.21 | 1.25 |
| b7 | 1.29 | 1.10 |
| b8 | 0.26 | 0.25 |
| b9 | 0.96 | 1.06 |
| b10 | 0.07 | 0.07 |
| b11 | 0.57 | 0.59 |
| b13 | 0.42 | 0.39 |
| p1 | 0.66 | 0.68 |
| p2 | 1.50 | 0.41 |
| p3 | 0.30 | 0.30 |
| p4 | 0.14 | 0.14 |
| p5 | 0.42 | 0.41 |
| p6 | 0.11 | 0.11 |
| Sum | 11.07 | 9.19 |

b9 measured 0.989 → 1.021 s in a separate seven-run comparison: none
of the changed paths runs in its loops but `selfappend`'s early exit
on each plain assignment (a few byte compares); a HEAD build with only
an unused function inserted at the same place timed like HEAD. The
other small differences are within the spread of the runs. A rerun
with the fixtures in place (both builds fresh, medians of three
alternating rounds) gave b9 0.93 → 0.94 s and the sum 10.26 → 8.45 s,
with b2 0.83 → 0.13, p2 1.39 → 0.35 and b7 1.13 → 1.04.
Targeted `-c` loops, min of three: 200k `: 2>/dev/null` 1.106 →
0.177 s; 300k `((s+=a[i%6]))` 0.309 → 0.175 s; 50k `t="$t$i"` 0.770 →
0.073 s.

Items 1-5 below record the measurements and constraints behind the
implemented changes; 6-9 are still open. Regression fixtures:
t/exec/1207-1210 (specs from Git for Windows' bash 5.3.15; re-record
them with `tools/record` when the oracle image is at hand).

Candidates, best first (1-5 done):

1. Prefix and suffix removal with a fixed-width pattern, or one with a
   single star at the outer end (`${t%?????}`, `${t#??}`, `${t%*.c}`,
   `${t##a*}`), tests the one candidate position instead of reversing
   the string: `evalspan` (src/pattern.cpp:2320) builds `revstr`,
   `revseq`, a context and a PosSet over all n positions for every
   removal. Prototype `fixedspan`, called after `truelen` (2345) for the
   four removal modes; double stars, groups, quirks, `bs` and
   `bashmatchlen` disagreements fall through. p2 1.23 → 0.44 s (three
   alternating runs); output identical on p2, b5 and edge scripts
   (C and C.UTF-8, invalid UTF-8, quoted stars, extglob, nocasematch).
   Follow-up: the same for fixed-width PF_FIRST (`${x/??/r}`).
2. `t="$t..."` as an in-place append. b2 line 2 takes 0.80 s; the same
   loop as `t+=$i` takes 0.08 s, which bounds the gain (about 9% of the
   `bench/run` sum). A 20 KB list built the same way shows no difference,
   so this matters only for long accumulations. When the value starts
   with `$t` or `${t}` naming the target, expand the rest and use
   setvar's `SV_APPEND` in-place path (src/vars.cpp:1525). Decline for
   integer, case-converting, array, nameref, readonly, dynamic or hooked
   variables, an unset target under `set -u`, xtrace, temporary
   bindings and declaration builtins, and whenever the rest could assign
   (`${t:=…}`, `$((t=…))`). The rest must not get tilde expansion at its
   start: in `t=$t~` the tilde is literal.
3. `sclone` (src/shell.cpp:253) zeroes the block's slack after the copy
   for image cleanliness: up to half the block, on every assignment and
   here-document body (src/exec.cpp:2006, 2046). Without it b2 took 896
   → 790 ms (unconditional prototype; b3 and b4 unchanged). Only image
   stores need it, and `Store.vproc` does not mark them: add a flag set
   in `imagebuild` (src/proc.cpp:574-578). Before relying on it, run the
   suites with the slack filled with 0x55 to find readers that expect a
   zero byte after `len`, then the VOS audit with and without
   `--fibers`.
4. Array elements in the arithmetic bytecode: `acident`
   (src/exec.cpp:641) declines on `[`, so every `a[i]` read in `(( ))`
   runs `arith()` and a nested one for the subscript. Prototype `AO_ELEM`
   (write-free subscripts; declines on assoc, nameref, dynamic,
   negative, missing, empty and non-canonical elements): 300k reads
   313 → 177 ms, b1 unchanged, outputs identical. b3 shows no gain: its
   `a[i]=i` stores the text `i`, which each read evaluates as an
   expression. Element writes (`((a[i]++))`, +0.65 us over `((k++))`)
   would follow.
5. `>/dev/null` opens, classifies and closes NUL on every use, about
   4.9 us. A prototype with one persistent sink File, created in the
   PK_NULL branch of the redirection open (src/exec.cpp:1982) for
   write-only opens: 200k `: 2>/dev/null` 1.14 → 0.20 s. The prototype
   uses a static; a real one needs per-Os storage for library hosts,
   storage outside the store, clearing in `shellcopy(..., image=1)`, and
   a check that File flags from the first open do not leak into later
   ones.
6. Per-command work in `simpleprep`, from the line profile of b9:
   - `arrayvarbuiltin` (src/exec.cpp:4625) compares the command word
     with ten names and then calls `tablebuiltin` again; a builtin flag
     checked on the `b` already found would do.
   - `tablebuiltin` (src/builtins.cpp:5555) binary-searches with the
     out-of-line `compare`. A prototype with an inline byte compare took
     b9 1078 → 1029 ms (min of five, noisy). A first-character or length
     index would remove the search.
   - The first word expands alone, then argv is rebuilt by pushing each
     field of the rest (src/exec.cpp:4972, 4989-4991; about 1.5% of b9
     on the push loop alone). Without assignment or array-reference
     arguments, `b`, `asgn` and `refs` depend only on the word as
     written, so all words could expand in one call.
7. Plain `local NAME[=value]` takes the whole `declarelike` path
   (src/builtins.cpp:983, `makelocal` at src/vars.cpp:1725): +0.30 us per
   `local a` and +0.37 us per `local a=1`, against +0.03 us for a global
   assignment. A single-name fast path that falls back for options,
   readonly, nameref, arrays and temporary bindings. Implemented for any
   number of plain names (`localfast`, 2026-12-25).
8. Native-mode `cd` (sh, ash, lash) runs `diskcase` (src/builtins.cpp:
   2601, called at 2830), which enumerates every parent directory to
   recover on-disk case: 530-635 us per `cd C:/Windows/System32` against
   about 160 us in MSYS mode (round-1 measurement, not re-checked). Look
   up each component with FindFirstFileExW on the exact name, or call
   GetFinalPathNameByHandleW once.
9. Small: a hashed command's spawn still stats the program in `locate`
   (src/spawn.cpp:636) because `commandpath` (src/exec.cpp:2719) does
   not fill `hit` on a hash hit (one 100-130 us file call per spawn
   here, about 1%); a cold PE is opened twice, by `plt_stat` and then
   `sniff`; `$1` inside `$(( ))` takes the general expander (0.16 us,
   no b9 gain); `simpleexpand` clones every field (src/expand.cpp:3417,
   about 1% of b9, needs a lifetime audit first).

Measured and not worth doing:

- Measured 2026-12-25 on macOS arm64 (clang -O2; not Windows):
  comparing names inline in `tablebuiltin` changed nothing (1M builtin
  calls 0.081 s both ways); `${x/??/r}` costs about 80 ns over `${x#??}`
  (PF_FIRST follow-up of item 1) and `$1` about 50 ns over a variable in
  `$(( ))` (item 9).
- 33-128 byte `memcpy`/`memset` with 16-byte overlapping stores: 8-30 ns
  faster per call in a microbenchmark, but no gain on b2, b3, b4 or b9
  (prototype, no self-calls in the disassembly).
- Allowing two writes in the arithmetic bytecode: declining costs about
  0.2 us (`((k++, j++))` 201 ms vs 142 ms per 300k), not the 2-3 us
  estimated, and relaxing it brings back the double-apply hazard.
- Dropping the MSYS `.exe` retry for missing files: t/msys/040-exe-suffix
  requires `[ -f /usr/bin/ls ]` to succeed with only `ls.exe`.
- Reusing a variable snapshot across pipeline stages: each stage still
  needs its own copy; avoiding that is m8's rejected copy-on-write.
- Removing `envexes` probes: 300 alternating launches showed no gain,
  as the no-cache comment expects.
- `-O3` and `-march=x86-64-v3`: within the 20% run-to-run spread. PGO
  needs libgcov, which needs stdio; LTO adds nothing to a unity build.
- `bigshl` in b13 is float formatting only; `glibclen` in b5 is about
  0.04 s in all.
- Startup: bash.exe imports only KERNEL32 (nothing to delay-load), the
  helper thread starts lazily, exit is ExitProcess. Loader time was not
  visible to the sampler and remains unmeasured.

## Shells without a console (2026-12-23)

Agents and services start `bash.exe` without a console, and every
measurement above had one. Without it each program got a console of its
own (CREATE_NO_WINDOW), and with that a conhost.exe: 24-26 ms for a
trivial program instead of 7.4. Now MSYS2 and Cygwin programs and
busybox applets that start nothing themselves run without a console
(DETACHED_PROCESS), and all others share one that the shell makes at
the first of them (AllocConsoleWithOptions, Windows 11 24H2; before it,
as ever). `-O2` builds, shell started with DETACHED_PROCESS, medians of
nine interleaved runs in ms, a control program at 7.6 before and after:

| `bash -c` with | Before | After |
|---|---:|---:|
| 1 native program | 38.4 | 39.1 |
| 3 native programs | 89.0 | 55.5 |
| 10 native programs | 257.0 | 119.0 |
| 1 w64devkit `ls` | 44.0 | 25.3 |
| 5 w64devkit `ls` | 171.8 | 74.7 |
| 1 Git `ls` | 53.7 | 38.5 |
| 5 Git `ls` | 223.1 | 138.4 |
| Git `cat \| grep \| wc` | 73.7 | 51.2 |
| `git status` | 64.1 | 63.8 |
| 5 `git rev-parse` | 214.3 | 152.4 |
| `bench/b17.sh` (configure's programs) | 6180 | 2410 |

- The console costs 16 ms once, as much as the first program's own did.
- Making it resets the control handlers: without `hushctrl` a program's
  Ctrl-C there ends the shell (0xc000013a). The standard handles stay.
- Detached MSYS2 parents (`find -exec`, `xargs`, `env`, `sh -c`, also
  through `cmd /c`) give native children a hidden console: no window
  appeared in twelve such cases.
- Not done: before 24H2 a shell could attach to the console of its first
  program or of a helper (AttachConsole, 0.3 ms). `git` could start
  detached too, which Git for Windows allows for and which would save its
  first 16 ms, but a native program it starts could then open a window.
- `t/win32/034` needs `tools/conmode`; `bench/bash_bench.py --console
  none` measures this case, and `bench/run` keeps the caller's console.

## Small programs in-process (2026-12-24)

Configure scripts and agents mostly start programs that do microseconds
of work. `src/applets.cpp` does the plain forms of `cat`, `head`, `wc`,
`basename`, `dirname`, `rm`, `mkdir` and `touch` in the shell when PATH
has led to an MSYS2 program or w64devkit's busybox, and starts the
program for everything else. Medians in ms, shell without a console,
off (`UNABASHED_APPLETS=0`) against on:

| `bash -c` with | Off | On |
|---|---:|---:|
| `x=$(cat small)` | 26.3 | 10.5 |
| `cat >f <<EOF` | 25.1 | 11.0 |
| `mkdir`, `touch` and `rm` | 54.9 | 11.6 |
| `basename` and `dirname` | 40.6 | 10.6 |
| `git log \| head` | 87 | 58 |
| `cat small \| wc -l` | 32.9 | 12.1 |
| `cat 80MB \| grep` | 103 | 90.5 |
| `wc -l 80MB` | 65.9 | 35.7 |
| `cat 80MB \| wc -l` | 82.8 | 77.6 |
| `bench/b17.sh` (configure's programs) | 2500 | 180 |

- The rule is to decline before anything is read or written, so that
  every message and odd case is the program's own. `tools/applets`
  compares some 215 commands for each of the two kinds.
- `wc -l` counts sixteen bytes at a time: byte by byte it was slower
  than the program on 80 MB. The pipes between stages in the shell also
  copied byte by byte, and now copy in blocks.
- Left out: `uname` (what it prints depends on the runtime's version),
  `sleep` (nothing to gain), `ls`, `sort`, `grep`, `sed` (large, with
  locale-dependent output). `wc` with three counts and `rm` of a
  directory differ between the two kinds or need care for no gain.

## File status by name (2026-12-24)

Opening a file costs about 70 us on C:, where a virus scanner's filter
looks at every open, and 12 us on D:. `GetFileAttributesExW` opens it
too. `GetFileInformationByName` (Windows 11 24H2) asks the file system
without an open, in 4 us on both, and says all `os_stat` needs of what
does not exist, of directories, and of files whose contents (`#!`, `MZ`)
do not matter. Links, devices, network paths and errors go on to the
open as before. Medians in ms, `bash -c` without a console:

| `bash -c` with | Before | After |
|---|---:|---:|
| nothing | 7.95 | 7.90 |
| 1 missing command, 28 PATH entries | 11.40 | 8.52 |
| 5 missing commands | 23.63 | 9.86 |
| 200 `[ -f missing ]` on C: | 36.91 | 10.81 |
| 200 `[ -f present ]` on C: | 24.15 | 9.20 |
| 200 `[ -d dir ]` on C: | 24.27 | 9.19 |
| 200 `[ -f present ]` on D: | 11.50 | 9.58 |
| 100 `cd` | 16.76 | 8.67 |
| `bench/b16.sh` (missing commands) | 1216 | 159 |
| `bench/b17.sh` (configure's programs) | 171 | 127 |

- This took the place of a planned parallel PATH search. For one missing
  name in 25 directories (us, in a fresh process): opens 5180, one
  `FindFirstFileExW(name*)` per directory 3550, that on four threads
  1750, by name 730, by name on four threads 580.
- `t/win32/035` runs both ways (`-x`) against one expected output.
- `[ -x file ]` still reads the file's first bytes.

## Plain commands (2026-12-24)

Most of a builtin's run was `simpleprep` finding out again what depends
only on the command as written. The parser now notes it (`plaincmd`,
`Node.plain`): no assignments or redirections, a literal name, its entry
in `builtins`, or assignments alone. `plainprep` then expands the words
and looks up only what can change: functions and `enable`. `set -x`,
`set -k`, POSIX mode, pipeline stages, jobs and the library take the
long way. ns per command in a loop, shell without a console:

| Command | Before | After |
|---|---:|---:|
| `:` | 435 | 246 |
| `x=1` | 434 | 327 |
| `[ $y -lt 7 ]` | 1023 | 451 |
| a function with `:` | 851 | 485 |
| a function with `local a=1` | 1176 | 802 |
| `echo hi` | 805 | 550 |
| `if :; then :; fi` | 661 | 364 |

b9 takes 20% less time, b13 20%, p5 about 40%, p6 12%, b1 7-10%.

- A shell started with Ctrl-C ignored, as agents start it, has a trap
  table without any action. It no longer prepares `BASH_COMMAND` for
  each `for ((` part (`Shell.trapacts`).
- Checked with 1500 `tools/shgen` scripts on the VOS against the build
  before: no differences. Not compared with bash 5.3 (no Docker).

## Command substitutions and array ends (2026-12-24)

- `compilecomsub` never kept a one-line `$(...)`: it wanted the parse to
  end at T_EOF, but the lexer gives a last line its newline. Fixed, only
  for real subshells (not `${ ...; }`), and `skipdollar` remembers where
  the last eight scans ended. `x=$(echo hi)` 3081 to 1452 ns (5b32ff0).
- Indexed arrays keep free room at both ends of their element block, and
  find consecutive indices directly from the first one. b18 (queue,
  reverse fill, 20,000 each): 1.89 to 0.44 s; b3 unchanged.
- `$(echo ...)` of literal words, quoted text and `"$name"` of a set
  scalar now runs without a subshell (`plainecho`, src/exec.cpp). With
  traps, jobs, `set -x`/`-v`, POSIX mode, `xpg_echo`, aliases or an
  `echo` function it takes the old path. 400,000 of them in a loop:
  0.66 to 0.38 s. Checked with 600 `tools/shgen` scripts: no
  differences. `printf` is still open.

## Plain echo parameters and local (2026-12-25)

- `plainecho` now also expands plain unquoted `$name` and `${name}` with
  default IFS splitting (declining custom IFS, glob metacharacters and
  nounset errors), positional `$1`/`${N}`, and lazy numeric scalars.
  With literals, quoted and unquoted variables and `$1`, 200,000
  `$(echo ...)` iterations on macOS (O2) took 0.57 → 0.37 s. Checked
  with t/exec/1216; Windows numbers are still needed.
- `b_local` takes option-free plain scalar `local NAME[=value]`
  directly, validating all names before binding any, and falls back for
  options, inherited locals, temporary bindings and attributes other
  than `V_LOCAL`. A 100,000-iteration function with three locals took
  0.13 → 0.12 s on macOS (O2). Checked with t/exec/1217.
- `main_win32.cpp` disables Windows background execution throttling
  (EcoQoS) at startup with `SetProcessInformation(ProcessPowerThrottling)`,
  resolved dynamically so XP still starts. Child programs do not inherit
  it. Unmeasured on Windows; the busybox-w32 approach. `bench/throttle.py`
  compares a build with `-DNO_UNTHROTTLE`.

## Arithmetic element writes (2026-12-25)

- The bytecode now compiles `a[i]=`, `a[i] op=`, `a[i]++`, `--a[i]` and
  the like (`AO_ELEMSTORE` and after), storing through `setelem`. As for
  scalars, the write must be the last instruction. It declines on
  integer, readonly, case-converting, associative and nameref arrays,
  negative indices and non-canonical old values.
- macOS native build (`main_darwin.cpp`, -O2, min of seven): 300,000
  `((a[i%6]+=i))` 101 to 40 ms; element reads and scalars unchanged.
  Not measured on Windows.
- t/exec/1218 (spec from bash 5.3 built on macOS). 700 random scripts
  behaved as before the change, stderr included.
- Looked at and left: fixed-width `PF_FIRST` already tries each start
  directly (what remains is compiling the `*` pattern, about 100 ns);
  `read` already tests `in->seek` first and takes a whole plain line.
  Items 8, 9 and U2 are Windows paths that need measuring there.

## Plain printf and command words (2026-12-25)

- `plainecho` also takes `$(printf ...)` with a quoted literal format of
  text, `%s`, `%d`, `%%`, `\n`, `\t` and `\\`, and `%d` arguments that
  are canonical integers. 100,000 on macOS (-O2): 51 to 21 ms. Checked
  with t/exec/1219 and 1500 random cases.
- Off the plain path, `simpleprep` expands the words after the first in
  one call and reuses the builtin it looked up: 600,000 such commands,
  122 to 107 ms.

## Native cd (2026-12-25)

- Item 8: `diskcase` asks `os_casename` for each component's stored
  spelling (one `FindFirstFileExW` of the name) and lists the parent only
  when that cannot say. OSVTABLE_VERSION 15. The library still lists.
  Not timed yet on Windows.

## Costs that grow with the data (2026-12-25)

Timing idioms at two sizes, against bash 5.3, finds what per-command
profiles miss. All on macOS arm64 (clang -O2), not yet on Windows.

- `${#a[@]}` built a list of every element to count them, so
  `for ((i=0;i<${#a[@]};i++))` was quadratic: 20,000 elements 0.76 ->
  0.008 s.
- `[[ $s == *text* ]]` and such `case` words ran the general matcher,
  which also walked to the end of the string for the last star, and
  quoted text (`*" "*`) missed the prefix and suffix shortcuts.
  `startext` searches for the text instead: 338 -> 98 ns on a 75-byte
  line (an empty loop is 80), 228 -> 4 us on 120 KB.
- `push` is inline except for growing: commands with nine arguments
  0.092 -> 0.069 s per 600k, `[ ]` tests 7% and function calls 2-3%
  faster, string operations unchanged; the binary is 17 KB smaller.
- Open: `${a[@]:i:n}` and `${@:i:n}` list everything before slicing
  (250 us at 40,000 elements); `a=("${a[@]}" x)` copies the array where
  `a+=(x)` would do; `${#s}` in UTF-8 decodes each character (62 us for
  120 KB).

## Where the time goes

The targets are bash.exe on Windows x64: startup, `bash.exe -c` latency
and script throughput. m8.md's closing numbers frame what is worth doing:

- Startup is at the floor (agent batch: exit 3.6 ms against a 3.5 ms
  floor). Little is left there.
- The shell's own time per agent command is 1.5 ms (full - ext - floor).
  noop - floor is about 0.6 ms (startup, snapshot, wrapper), so about
  0.9 ms goes to running the command: expansion, environment building,
  path work and spawn preparation around each program. Spawn-path items
  (A, C, Q, R) count for more in agent latency than their CPU size says;
  in cold `bash.exe -c` runs, `pesniff` (R), `locate`'s double stat (Q)
  and `envexes` (A, C) are all paid on the very first spawn.
- CPU-bound work on Windows is 15-25% slower than the same build on
  Linux (b1 0.74/0.64 s, b3 0.53/0.45, b9 0.55/0.45, b13 0.28/0.20).
  That fits slower primitives (1) and per-command polling (2), but
  neither has been shown to be the cause.
- b12 on Windows (47 s) is 2500 `cat` spawns; the shell's share is
  small, though `envlastarg` currently re-walks PATH on every spawn (Q).
  Here-document work (5, 7) is judged by its builtin half
  (`read <<EOF`) and by Linux b12 and p6.
- b11 on Windows (0.39 s) is listing, matching and sorting 50,000 names:
  18 globs and 120,000 extglob `[[ ]]` matches. Sorting and pattern
  compilation are a real share of it (4, B, O).
- b6 on Windows (1.18 s) and p3 (0.45 s) read 200,000 lines from a
  seekable regular file, currently paying `GetConsoleMode` + `ReadFile`
  + `SetFilePointerEx` per line (M, N).

The build is Windows x64 only; "XP" below means the XP I/O mode
(t/win32 `-x`), not a 32-bit build.


## Suggested order

Tier 1: cheap, low risk, clear benefit

1. Windows signal poll: a plain load before each exchange (2).
2. Win32 handle-type cache / guard `plt_read`'s `GetConsoleMode` with
   `FILE_TYPE_CHAR` (M, G). Fixes 0.5 us/read on every regular file and
   `plt_write`'s per-batch `GetFileType`.
3. 4 KiB read buffer in `SniffFile` for `pesniff` (R). Cuts ~105
   unbuffered syscalls to ~2-4 `ReadFile`s on every cold `bash.exe -c`
   spawn.
4. Multi-KiB wasted zeroing: `alloccopy` in `subshell()` and moving
   `Lexer`'s unused stack arrays past its zeroed header (P). Targets b7,
   p4, `eval`, and the agent wrapper (`source` + `eval`).
5. `sort()`: adaptive to both ascending and strictly-descending runs (or
   skip `reversed()` in `glob` when sorting), alternating buffers,
   insertion sort for short runs, a templated comparator; GS_NONE and
   GS_NAME sort `Slice<Str>` directly; pre-size `glob()`'s output slice
   (4, I, O). Targets b11 and every environment sort.
6. Here-document literal fast path, scanning only for `$`, `` ` `` and
   `\` (5).

Tier 2: medium effort, strong Windows payoff

7. Fix `envlastarg` to reuse `cmdhash` (`commandpath` first) and carry
   `(native, Stat)` from `pathlookup` into `wintarget`/`locate` (Q).
8. An `os_stat` advisory flag (`ST_NOEXEC`) for callers that need no
   execute bits, using `GetFileAttributesExW` (A). Covers `test`
   `-e -f -d -s -r -w -nt -ot`, `cd`, `source`, `envexes`, `GLOBSORT`.
9. Spawn pipeline: cheap `envexes` probes (A), then an environment cache
   keyed by `exportgen`, mode, mounts and `cwd` (C).
10. A compiled-pattern cache for `case` and `[[ == ]]`, plus `*lit` /
    `lit*` fast paths (B).
11. Non-zeroing `sclone` on `st->free[c]` reuse, with VOS process-image
    closure slack handled cleanly (7).
12. `b_read` on seekable files: check `in->seek` before `os_peek`,
    in-place scan fast path for `ahead` (files and pipes), then a
    lazy-synced per-`File` 16 KiB seekable read-ahead buffer (N).
13. Faster `memcmp`, `memcpy` and `memset` (1).

Tier 3: targeted wins and cleanups

14. 1-entry UTF-8 position memo for `${s:i:n}` (S; b5 C.UTF-8).
15. A regex compile cache for `[[ =~ ]]` (10).
16. A `static constexpr` default `" \t\n"` stop table in `simpleexpand`
    (8).
17. ASCII fast paths and non-zeroing buffers in `towide`/`fromwide`,
    and passing `PathCtx` by pointer (12, H).
18. Literal runs in `expandtext` (6) and `printfmt` (U3); `find`,
    `rfind` and `compare` on `memchr`/`memcmp` (9); non-zeroing counted
    allocation for `push` (3); lookup reuse, argv pushes, `hput`'s hash,
    sorted temporary-binding merge, and startup `SV_EXPORT`/`classify`
    cleanups (E, F, 13, 16, U1, U2).
19. Native `i64` on `Value` (+ optional pure-arithmetic fast path/cache)
    (T). High upside for b1/p1, higher complexity and diffuzz risk.

Notes only, nothing to do without a measurement: D, J, K, U4, 14, 15,
17.

Validation for any of these (AGENTS.md): bench/run on the -O2 build
against a saved bash-before.exe, and bench/agent for the spawn and
startup items (A, C, M, P, Q, R, K). Then `check`, t/win32 with `-x`,
t/msys, `STORE_POISON` (for 7), VOS `--images` closure audit (for 7, 10,
B, C, P, S), and the GLOBSORT, here-document and `case` cases in t/exec
for the items that could change behaviour (4, 5, A, B, C, Q).


## Primitives and memory

### 1. The CRT-free mem functions

main_win32.cpp:10-58. `memcpy` is `rep movsb`, `memset` is `rep stosb`,
`memmove` copies backward byte by byte when the ranges overlap, and
`memcmp` and `memchr` (unused) are byte loops.

Every variable-length `__builtin_memcpy`/`__builtin_memset` in the core
lands here: `copybytes`, `clone`, `sclone`, `print`, `xput` and its flag
fill, `salloc`'s zeroing, and `alloc<T>`'s placement-new loop (GCC turns
it into `memset`). Fixed-size copies and small struct inits are inlined
and never get here. `memcmp` backs `Str::operator==` above 16 bytes.

Suggested: word-at-a-time `memcpy`/`memset` with overlapping head and
tail stores for short lengths (SSE2 is always there on x64), keeping
`rep movsb`/`stosb` above a threshold; a word-wise `memcmp` that finds
the first differing byte (callers use only the sign); a has-zero-byte
scan for `memchr`.

- The gain depends on the CPU. Fast short `rep movsb` (FSRM: Ice Lake
  and Zen 3 onward) makes short copies cheap; Skylake-class parts pay
  20-35 cycles to start. Measure on more than one machine.
- Written in C, these can be turned back into calls to themselves by
  GCC's loop-idiom pass (`-ftree-loop-distribute-patterns`, on at -O2):
  infinite recursion. Use `optimize("no-tree-loop-distribute-patterns")`,
  `-fno-builtin`, inline asm or intrinsics, and check the disassembly.
- `memmove`'s byte loop matters only if hot callers overlap; check
  `aput`/`adel` and the editor first.
- `memcmp` and short `memcpy` are where the work is; `memchr` helps only
  once `find` uses it (9). Note that P and 7 eliminate a large share of
  the `memset` traffic before touching `main_win32.cpp`.

### 3. `push()` zeroes capacity it then overwrites

src/base.cpp:533-549 (`push`), `alloc` at 182-195. Growth zeroes the
new slots, and a reallocation zeroes `s.cap` slots before copying the
old ones; the pushes that follow overwrite them.

Suggested: a counted, non-zeroing allocator for trivially copyable `T`,
for `push` and for sites that fill every element at once
(src/array.cpp:302-304, exec.cpp:4410, expand.cpp:2156, history.cpp:912,
array.cpp:1082, and `glob`'s output slice in O).

- Small: doubling zeroes about the final size in all, 50-100 us for
  50,000 Strs against b11's 390 ms. A cleanup, not a benchmark mover.
- `allocraw<T>(Arena *)` (base.cpp:214) already exists, single-object
  and default-initialized. Give the counted one another name (`allocn`)
  and a `static_assert` that `T` is trivially copyable.
- `Assign` at exec.cpp:4410: `bindtemps` may leave entries past the
  `nassign` it returns unset. Change only sites that fill every slot.

### 7. Store allocations zero, then copy

src/shell.cpp:132-137 (`sizeclass`), 140-151 (`salloc`), 247-256
(`sclone`). `salloc` clears the whole class, 16<<c bytes and up to twice
the request, and `sclone` then copies over it. New blocks beyond the
free-list classes come from `alloc<Block>`, which zeroes too.

That double write is paid for every assignment value (`x=`, `s+=` on
growth), array element and associative value, and every here-document
body (exec.cpp:1829): b12's 32 KB body rounds to a 64 KB class, a 64 KB
`memset` and a 32 KB copy per iteration.

Suggested: a non-zeroing path for `sclone`. Audit for readers past
`len` first; STORE_POISON builds show them. The `sizeclass` loop runs
0-3 times for short strings; `__builtin_clzll` is tidier but saves
little.

- **Process-image closure trap (shellbench.md:144-147)**: `vimageescape`
  (src/vos.cpp:3026-3062) conservatively scans every aligned 8-byte word
  of a `&` process image `[0..im.len)` for pointers into the test heap
  or exe. VOS recycles image regions between runs, so leaving unzeroed
  slack `[s.len .. (16<<c))` inside an `imagebuild` store fails the
  audit.
- Safe boundary:
  1. Reused blocks from `st->free[c]` only exist in live shells (never
     in `imagebuild`'s fresh `Store`), so skipping the `(16<<c)` memset
     there for `sclone` is safe.
  2. For fresh `st->a` allocations (`alloc<Block>` -> `allocbytes`),
     newly committed Win32 pages are already zero; only recycled VOS
     image regions hold stale words. Either zero only the slack tail
     `[s.len .. real)` when `st` is an image store, or zero recycled
     image regions in VOS `os_imagenew` (outside `FUZZ_IMAGE` poison).
- Compatible with in-place `s+=` (src/vars.cpp:1425), which writes into
  `[old.len .. new.len)` of an owned block.

### P. Multi-KiB wasted zeroing in `subshell()` and `newlexer()`

src/exec.cpp:870-871 (`subshell`), 3200-3201 (ENOEXEC script);
src/parse.cpp:318-415 (`struct Lexer`), 3900-3910 (`newlexer`);
src/exec.cpp:1043-1059 (`fileread` for `$(<file)`).

- `struct Shell` is over 4.5 KiB (`dyncell[32]`, `envsnap[32]`, `opt`,
  `shopt`, `rl[RL_COUNT]`, `Hist`, `VtCon`, etc.). Every `subshell()`
  call (`$(...)`, `( ... )`, synchronous pipeline stages) runs
  `alloc<Shell>(&scratch)` (zeroing ~4.5 KiB) immediately before
  `*saved = *sh`. `alloccopy(&scratch, sh)` (src/base.cpp:199) already
  exists for this exact pattern. (Keep `alloc` or verify padding closure
  under `vimageescape` for `shellcopy` at src/proc.cpp:384.)
- `newlexer()` calls `alloc<Lexer>(a)`, zeroing ~2.7 KiB on every
  `eval`, `$(...)`, `` `...` ``, `${ ...; }`, `$(<file)` (`fileread`
  builds a full `Lexer` and runs `parseunit` twice per iteration), and
  `source` — including twice per command in `bench/agent`'s wrapper
  (`source snapshot && ... && eval '$c'`). Over 2.25 KiB (>80%) is three
  stack arrays never read before written: `nest[NESTMAX]` (2056 B,
  `ntop = -1`), `heredocs[HEREDOCMAX]` (128 B, `nheredoc = 0`), and
  `dstack[64]` (64 B, `ddepth = 0`). shellbench.md:165 noted `newlexer`'s
  2.7 KB zeroing as a top cost of `eval`.
- Fix: use `alloccopy` at exec.cpp:870 and 3200; move `dstack`,
  `heredocs` and `nest` to the end of `Lexer` and allocate with
  `allocraw<Lexer>` + zeroing only `offsetof(Lexer, dstack)` (~450 B).
  Optionally give `fileread` a quick lexical fast path for `< plainword`
  that declines anything complex to the parser.

### H. Zeroed conversion buffers

src/wide.cpp:35 (`towide`: `alloc<c16>(a, s.len+1)`), widepath
(src/win32.cpp:869), main_win32.cpp:141 and 173. Each zeroes a buffer
the loop then overwrites. Every path and command line, and each spawn's
environment block, goes through `towide`. Use a non-zeroing allocation
and write the terminator; combine with 12's ASCII fast path.

### I. `sort()` calls its comparator through a pointer

src/base.cpp:702. Templating the comparator type lets GCC inline
`exportless`, `winenvless`, `envless` and `globless`. With short names
the call is a large share of each step. Goes with 4; no behavior
change.


## Signals and per-command overhead

### 2. Three locked exchanges per command on Windows

src/win32.cpp:4555-4571 (`plt_sigpending`, `plt_siggroup`), from
`takeossigs` and `ossignals` (src/trap.cpp:634), which `checksigs` runs
after every simple command (src/exec.cpp:3947). The exec path at
win32.cpp:4662 does the same, but runs once.

`plt_sigpending` exchanges `os->sigown` and `os->chan->own`;
`plt_siggroup` exchanges `os->siggrp`. `chanopen` runs at every startup
(main_win32.cpp:191), so `os->chan` is always set: three locked RMWs per
command, one of them on a mapping other processes may write.

Suggested: as `bitstake` in the POSIX layer (src/posix.cpp:139-154),
load first and exchange only when nonzero. A signal set just after the
load is caught at the next poll, as now. Keep `plt_siggroup`'s
`nctrlseen`/`nbreakseen` loads unconditional: startproc's unseen rule
depends on them.

shellbench.md (commit `e4393f5`) already landed this exact optimization
in `src/posix.cpp` and measured 1-3% across most builtin rows; win32.cpp
was not updated alongside it. `plt_levelsig` already returns after a
plain load of `nlevels`.

### T. Arithmetic re-parsing, native `i64` values, and `storehold` defer churn

src/arith.cpp; src/exec.cpp:433-590 (`arithget`, `arithset`,
`arithrun`); src/vars.cpp:40-48 (`struct Value`).

- `arith.cpp` re-tokenizes and recursively parses the expression text on
  every evaluation (`((i<1000000))`, `((i++))`, `x=$((x+i*3%7))`).
- `Value` stores only `Str str` (no native `i64`), so every `((i++))`
  does: `getvar` (trie walk) -> decimal string parse -> `fmti64` ->
  `setvar` (second trie walk) -> `salloc` (16 B + memset) -> `copybytes`.
- Hidden `storehold` tax: `arithrun` (src/exec.cpp:581-583) holds the
  store around `arith()` so a variable's value text stays valid while
  evaluating it as an expression. Because `st->hold > 0`, `setvar`'s
  `sfreestr` of the old `"42"` block cannot return it to `st->free[0]`
  — it calls `sdefer()` on every `((i++))`, and `storeunhold()`
  immediately calls `sflush()`.

Largest remaining upside for CPU-bound arithmetic loops (b1, p1), but
higher complexity and semantic risk: bash's arithmetic error-token
ordering, recursive value evaluation, namerefs, dynamic variables and
subscripts are subtle and heavily tested by `tools/diffuzz`. If pursued
after Tier 1/2:
1. Add native `i64` storage (`i64 num; u8 hasnum;`) on `Value` with lazy
   `str` materialization, updating `num` in place on owned plain scalars
   without touching `salloc`/`sdefer`/`sflush`.
2. Optionally add a small fast path / bytecode cache for pure arithmetic
   expressions without subscripts, declining errors, non-decimal values,
   and special/dynamic/readonly variables to `arith()`.

### E. Repeated lookups in `simpleprep`

src/exec.cpp:4218-4521. After `tablebuiltin(first[0])`:

- `findfunc(sh, name)` at 4403, and again at 4408 when there are
  assignments and neither a builtin nor a function was found;
- `findbuiltin(sh, name)` again at 4468 when there are redirections, and
  at 4486 when they fail;
- `findfunc(sh, "command")` in the loop at 4459 when argv[0] is
  `command`.

Keep the first `findfunc` result, "not found" included. At 4468 reuse
`bi` or `entry` where they must equal `findbuiltin`'s answer
(`findbuiltin` and `usablebuiltin` differ for disabled builtins). Small,
but it runs for every command with a redirection.

### F. One `expandwords` call per argument word

src/exec.cpp:4320-4346. Each word is copied into a one-word list and
expanded on its own, re-reading options and IFS and setting up buffers,
and its fields are pushed into argv one at a time.

The per-word structure serves the declaration, assignment and `unset`
cases, but when `more.len == 1` (nearly always) push once without the
loop, and when `asgn`, `unset` and `refs` are all false expand the rest
in a single call. Check that comsub order, `$_` and error positions
stay the same.

### D. A printer run after every top-level command

src/exec.cpp:356-370 (`keepcmdtext`), called at 6561 after each unit in
`runsource1`. Before a unit's memory is reused, BASH_COMMAND's node
(nearly always inside it) is printed and the text cloned into the
store: once per top-level line of every script and sourced file. Loops
are one unit, so benchmarks barely see it; flat scripts (configure,
bash-completion) do.

BASH_COMMAND must survive, so laziness is hard. Cheap options: reuse
the old store block when the new text fits its class, and the
non-zeroing clone from 7. Only if profiling a flat script (B14) points
here.


## Expansion and patterns

### 5. Here-document bodies always take the general expander

src/expand.cpp:3720-3726 (`expandheredoc`), called from
src/exec.cpp:1827 only for unquoted delimiters; also `expandfilename`
(3730-3736). A body with nothing to expand still goes through the
per-byte path (6) and builds a flags buffer nobody reads.

Suggested: return the body when it has no `$`, `` ` `` or `\`, the only
bytes special in XC_HEREDOC. Not `literalword`, which `expandstring`
uses: it rejects `' " ~ * ? [ { } ( )`, ordinary text in a body, so
prose or code would rarely qualify. On the slow path, size `x->data` to
`body.len`.

- **XC_HEREDOC audit complete**: verified every branch of `expandtext`
  (src/expand.cpp:2495-2834) with `ctx == XC_HEREDOC` (`dq=0`, `hd=1`,
  `tildeok=0`, `aword=0`, `XC_SUBQ=0`, `XC_PARAM=0`, `XC_ASSIGN=0`).
  Only `$`, `` ` `` and `\` are special; quotes, CR, NUL and `\001` all
  go verbatim to `xputc`. The 3-byte scan fast path is exact.

Helps constant here-documents to builtins and functions (`read`,
`mapfile`, while-read loops, help text). Not Windows b12, which spawns
and whose bodies have `$`.

### 6. Literal runs in `expandtext` go byte by byte

src/expand.cpp:111-123 (`xput`, `xputc`), `expandtext` from 2495.
`xputc` is two `putbyte` calls, two capacity checks and two stores per
byte, for the plain bytes of any word that is not wholly literal:
`"prefix-$x-suffix"`, assignment values, `case` words.

Emit each run of ordinary bytes with one `xput`. A single conservative
static 256-entry stop table (stopping on any character that could be
special in any context, including `[` and `:`) keeps the state machine
simple and consistent across contexts while still batching plain runs.
Do 5 first: it takes the commonest long literal off this path more
cheaply. Cover with t/exec and t/parse.

### 8. `simpleexpand` zeroes a 256-byte table per expansion

src/expand.cpp:3363. Each unquoted simple `$name` clears and fills a
256-byte table from IFS and seven fixed bytes, then scans the value.

- **Avoid a `varchanged` or `(data, len)` cache**: shellbench.md:151-153
  tried and dropped caching IFS's value because temporary bindings and
  local unwinding bypass `varchanged`, and keying by `(ifs.data,
  ifs.len)` alone can alias if an IFS string is freed and reused at the
  same address.
- **Zero-hazard alternative**: keep a `static constexpr u8
  default_stop[256]` for the default `IFS=" \t\n"` (99%+ of calls).
  When `ifs.len==3 && ifs[0]==' ' && ifs[1]=='\t' && ifs[2]=='\n'`, use
  `default_stop` directly with zero setup, zero `Shell` state, zero
  invalidation bugs and zero image-closure risk; only build the stack
  table for custom IFS.
- `ifsvalue` (src/expand.cpp:355-365) already caches `sh->ifs` (commit
  `69d1a5c`), so each lookup is just a pointer load, not a trie walk.

### 9. `find`, `rfind`, `compare` and character-set tests

src/base.cpp:319-327 (`compare`), 346-357 (`find`), 359-370 (`rfind`).
`find` and `rfind` try every position and compare the needle at each;
`compare` is a byte loop and feeds every sort (4) and `globcmp`.

- `find`/`rfind`: `memchr` for the first byte, then a length check and
  `memcmp` (needs 1). Keep the empty-needle results (0, `s.len`).
- `compare`: `memcmp` for the shared prefix.
- `find(set, Str{s.data+i, 1}) >= 0` as a set test (src/parse.cpp:882,
  expand.cpp:1654, 1695, builtins.cpp:5060 and 5079): a switch or a
  256-bit set (`symbolicmode` is cold, the parser/expander sites matter
  more).

`resolve`'s `find(path, "dev")` (src/expand.cpp:3106) is not worth
reordering: in msys mode a relative path has already been joined to
`sh->wd`, so the cheap guard after it passes anyway.

### 10. `[[ =~ ]]` recompiles its regex every time

src/exec.cpp:4876-4895: `condregex` calls `rxcompile` on every
evaluation, so a constant pattern in a loop compiles every iteration.
Cache the last compiled expression, keyed by the pattern's bytes (it is
expanded text in scratch) and the REX_ICASE and REX_UTF8 flags. Don't
cache failures: an invalid pattern reports every time.

- **Image closure**: keep the cache in its own bounded fixed arena
  outside the journaled store (like `SniffCache`) and clear the pointer
  in `shellcopy(..., image=1)` (src/proc.cpp:382) so subshell rollbacks
  do not thrash it and `&` process images stay closed.

### B. `case` and `[[ == ]]` recompile glob patterns every time

src/pattern.cpp:1706-1756 (`runpat`, `patmatch`), `patcompile` at 910.
Only literal patterns skip compilation; `*.c`, brackets and extglob
groups go through `patcompile` and then `runpat` on every match.
Pathname expansion already compiles once (`patprog`, `globprog`).

`case` and `[[ == ]]` in loops are among the commonest script constructs
(p5); b11 alone compiles `*.@(c|h)` 120,000 times.

Suggested: a 2-8 entry cache of compiled `PatComp`/`PatSeq` in a
bounded side arena (like `SniffCache`, cleared in `shellcopy(...,
image=1)` for image closure), keyed by the pattern's bytes, flags and
`wide`, skipping very long patterns; locale changes are already in the
key. Also consider fast paths for `*literal` and `literal*` (suffix /
prefix compare when `!(flags & PM_NOCASE)`), the commonest `case`
patterns.

- **Immutability verified**: checked `runpat` (src/pattern.cpp:1706-
  1730). It only reads `k->deep` and `k->memo`; all mutable state
  (`PatCtx x`, `addmemo`, `PosSet`) lives in `scratch`. Cached
  `(PatSeq, PatComp)` entries are safe to share across calls without
  copying.

### S. `utf8substring` is O(n²) for `${s:i:1}` loops in UTF-8 mode

src/expand.cpp:1163-1221 (`utf8skip`, `utf8substring`).

In a UTF-8 locale (`sh->utf8`), `utf8substring` calls `utf8skip(v, 0,
start)` from byte 0 on every evaluation. Even with `utf8skip`'s 8-byte
ASCII stride, `bench/b5.sh` line 17 (`for ((i=0; i<20000; i++)); do
c=${s:i:1}; ...` on a string ending in `é`) scans ~200 million bytes
(~25 million loop iterations).

Suggested (research/perf.md §5, design/design-perf.md §3.4): keep a
1-entry UTF-8 position memo on `Shell`:
`(u8 *data, iz len, u64 strgen, i64 char_off, iz byte_off)`, bumping
`strgen` on `sfree` and in-place `s+=` to prevent reuse aliasing. When
`(data, len, strgen)` match and `start >= char_off`, advance `utf8skip`
from `byte_off` by `start - char_off` characters. Clear the memo in
`shellcopy(..., image=1)`. Makes sequential `${s:i:1}` O(1) per step.

### 4. Glob sorting (and O. `glob()`'s copy loop)

src/glob.cpp:337 (`globvector`), 633-675 (`sortglob`), 680-701 (`glob`);
src/base.cpp:702-723 (`sort`). With GLOBSORT unset, `sortglob` still
builds a 32-byte `GlobKey` per name and runs a bottom-up merge sort that
merges into `tmp` and copies all n back on each of its log2(n) passes,
calling `globless` through a pointer and `compare` as a byte loop.

b11 sorts about 150,000 names a round (`*` 40k, `*.c` 10k, `*/` 10k,
`f*[0-9][0-9].[ch]` about 16k, `!(*.o)` 30k, `*` 40k), three rounds:
about 7 million comparator calls and twice as many 32-byte copies,
perhaps 15-25% of b11 on Windows.

- **NTFS order subtlety (important correction)**: `plt_list`
  (src/win32.cpp:3840-3857) appends entries in **ascending** NTFS B-tree
  order, and then `globvector` (src/glob.cpp:337) calls
  `r.v = reversed(r.v);` to match bash's prepend order! So b11's
  listings arrive at `sortglob` in **descending** order, NOT ascending.
  An ascending-only check (`!less(a[mid], a[mid-1])`) would NOT fire on
  Windows NTFS / b11!
  - Fix 1: in `glob()` / `globvector()`, skip `reversed(r.v)` when
    `how != GS_NOSORT` (every `sortglob` mode breaks ties with
    `compare(x->name, y->name)`, a total order, so pre-sort order is
    only observable under `GLOBSORT=nosort`; verify multi-dir/`**` paths
    first).
  - Fix 2: make `sort()` itself detect BOTH already-ascending runs AND
    strictly-descending runs (`less(a[i], a[i-1])` strictly, then
    reverse in place — reversing a strictly descending run preserves
    stability). Helps environment re-sorts (C) and completion too.
- **O (`glob()` `push()` loop, src/glob.cpp:691-699)**: even when
  `GLOBIGNORE` is unset, `glob()` pushes `r.v[i].name` one by one into
  an empty `Slice<Str> out` (~16 doubling reallocations + zeroings for
  50k names). Pre-allocate `out.data` once with capacity `r.v.len`
  (non-zeroing once `allocn` from 3 exists), or sort `r.v` in place.
- GS_NONE and GS_NAME: sort `Slice<Str>` directly; full paths are
  unique. Keep `GlobKey` for the attribute sorts.
- `sort` generally: alternate buffers per pass, insertion sort below
  about 16, a templated comparator (I).
- The order must not change: check the GLOBSORT cases in t/exec and the
  VOS listings.


## Paths and files

### A. Windows `os_stat` opens and reads every regular file

src/win32.cpp:3499-3584 (`plt_stat`), `handlestat` at 3463;
src/exec.cpp:2149-2175 (`pathstat`), 4708-4737 (`envstat`, `envaccess`);
src/spawn.cpp:257 (`winmode`).

For a regular file not named `*.exe`, `plt_stat` opens it with
GENERIC_READ, calls GetFileInformationByHandle, reads two bytes (MZ,
`#!` or `:\n` decide the execute bits) and closes it: four syscalls and
a read open, which is what Windows real-time antivirus scans (cached
after the first scan). Without following, GetFileAttributesW too, and
FindFirstFileExW for reparse points. In native mode `winmode` may call
`sniff`, which opens the file again for its PE header.

Most callers want no execute bits: `test` `-e -f -d -s -r -w -nt -ot -N`
(note: on Windows `envaccess` at src/exec.cpp:4719-4737 routes `-r` and
`-w` through `pathstat`, and their bits come solely from
`FILE_ATTRIBUTE_READONLY` via `fromattrs`, NOT from the 2-byte read —
only `-x` and `-ef` need more), `cd` and CDPATH, `source` lookup,
GLOBSORT size and times, completion, `missingdll`, and `envexes`' probes
on every spawn (C). File tests in a loop pay this on every test.

Suggested: an `os_stat` advisory flag beside ST_OWN (say ST_NOEXEC:
type, size, times and read-only attribute suffice) letting `plt_stat`
make one GetFileAttributesExW call (plus the reparse-point check only
when `!follow && (fa.attr & FILE_ATTRIBUTE_REPARSE_POINT)`), with no
CreateFileW(GENERIC_READ) or ReadFile. Callers needing dev, ino, nlink
or execute bits (`-x`, `-ef`, `commandpath`/`locate`) do not pass it.
Keep src/api.cpp, src/dispatch.cpp, src/win32.cpp and src/vos.cpp in
sync (AGENTS.md).

### Q. `envlastarg` ignores `cmdhash` and `locate` re-stats every program

src/exec.cpp:3986-4003 (`envlastarg`), 4557 (`runprogram1`), 2061-2080
(`commandpath`), 3096 (`runexternal`); src/spawn.cpp:569-606 (`locate`),
863 (`wintarget`).

Two redundant PATH/stat costs on the Windows spawn path:
1. On every external command without `/`, `runprogram1` calls
   `envlastarg(sh, a, env, name, &searched)`, which unconditionally runs
   `pathlookup(sh, a, name)` — **ignoring `sh->cmdhash` completely**!
   Then `runexternal` calls `commandpath`, which hits `sh->cmdhash` and
   discards `searched`. Thus `cmdhash` currently saves zero PATH
   `os_stat` syscalls on repeated commands (b12's 2500 `cat`s, configure
   scripts, loops). With a 20-40 entry Windows PATH, a hashed command at
   entry #10 still wastes ~20 `CreateFileW` probes on every spawn.
2. Even on a cold hash miss (every `bash.exe -c` in `bench/agent`),
   `pathlookup` already resolved and `os_stat`'d the target via
   `pathstat`, and then `wintarget` -> `locate()` immediately calls
   `resolve` + `os_stat(l.native)` (`E_NOENT` for `/usr/bin/git`) +
   `os_stat(l.native + ".exe")` a second time on the same path.

Suggested:
1. Resolve `commandpath` (checking `sh->cmdhash` first, respecting
   `S_CHECKHASH`) before `envlastarg`, and pass the resolved path into
   `envlastarg`. (Verify `hash -p /custom/path foo; foo` -> `_=` against
   the bash 5.3 oracle; bash's `execute_disk_command` uses the result of
   `search_for_command`, which is the hashed path.)
2. Have `pathlookup`/`pathsearch` optionally return the resolved
   `(native, ext, Stat)` it just obtained and pass it into
   `wintarget`/`locate` to eliminate the duplicate stat on cold spawns.

### R. `pesniff` does ~100+ unbuffered syscalls per cold PE binary

src/spawn.cpp:70-81 (`sniffread`), 149-216 (`sniff`);
src/wide.cpp:760-849 (`pesniff`).

In `bash.exe -c` (every command in `bench/agent`), `SniffCache` is
always cold. On a binary's first spawn, `sniff()` opens it and calls
`sniffread`, which performs `os_seek` (`SetFilePointerEx`) + `os_read`
(`GetConsoleMode` [M] + `ReadFile`) on every read:
- `sniff()` reads 256 bytes at offset 0 (3 syscalls).
- `pesniff()` re-reads 64 bytes of MZ header at offset 0 (3 syscalls —
  already in `head`), 264 bytes of NT headers (3 syscalls), `40*nsect`
  bytes of section headers (3 syscalls), and then **for each imported
  DLL** (15-30 DLLs for `git.exe`, `rg.exe`, `node.exe`, `python.exe`,
  etc.) does TWO separate `os_seek` + `os_read` pairs: 20 bytes for the
  import descriptor + 64 bytes for the DLL name (6 syscalls per DLL).

For a 15-DLL binary, that is ~105 syscalls just to sniff one PE header
on every cold `bash.exe -c` spawn.

Suggested: put a stack-allocated 4 KiB sliding read buffer inside
`SniffFile` (`u8 buf[4096]; i64 base; iz len;`). Serve hits via
`copybytes`; on a miss, `os_seek` + one 4 KiB `os_read`. Headers fit in
the initial 4 KiB read, and the contiguous import descriptors + nearby
DLL names fit in 1-2 more reads: ~105 syscalls drop to **2-4 `ReadFile`
calls** in ~20 lines of code with zero semantic risk (works identically
for `missingdll` too).

### C. Each spawn rebuilds, converts and sorts the environment

In msys mode, the bash.exe default, every external program costs:

| step | where | work |
|---|---|---|
| makeenv | src/vars.cpp:1958 | walk the trie, format entries, print exported functions, sort (exportless) |
| temporaries | src/exec.cpp:4535 | merge, O(n·m) (16) |
| envlastarg | src/exec.cpp:3986 | `_=` for the program (currently re-walks PATH; see Q) |
| msyschildenv | src/spawn.cpp:470 | MSYS child: `towinlist` PATH etc., `towinabs` HOME etc., then `envexes` |
| nativechildenv | src/spawn.cpp:501 | native child: split off `=X:`, `msysenv`, `envexes`, SYSTEMROOT/WINDIR |
| msysenv | src/paths.cpp:1496 | convert list and path variables, `argheuristic` on every other value, sort (envless) |
| envexes | src/spawn.cpp:437 | `os_stat` for HOME, SHELL, TMPDIR, TMP, TEMP with a drive (and again with `.exe` when missing); only an identical neighbor is skipped |
| startproc | src/win32.cpp:4158 | copy, sort (winenvless), print into a Buf, `towide` |

None of it depends on the program but `$_` and the temporary bindings.
`envexes` alone is three or four full stats (each CreateFileW,
GetFileInformationByHandle, CloseHandle; see A). With a typical Git for
Windows environment (60-100 variables, a 20-40 entry PATH) this could
be tens to a couple of hundred microseconds per spawn: small next to
CreateProcess, but part of the 0.9 ms the agent batch shows.

Cheapest first:

1. An adaptive `sort` (4): the second and third sorts get nearly sorted
   input and become about O(n).
2. `envexes` on A's cheap stat (`ST_NOEXEC`). Its comment rules out
   caching probes across commands, so keep the probe, at one syscall
   instead of three.
3. Cache the converted environment outside the journaled store (cleared
   in `shellcopy(..., image=1)` for image closure). Key: `exportgen`
   (src/shell.cpp:900; verify `export -f`, `unset -f`, function
   redefinition and `badenv` bump it or add a counter), the path mode,
   the mount table and `sh->cwd` (`towinlist` resolves relative PATH
   entries against it). Bypass when `sh->dynexported` has live dynamic
   values (`collectexports` calls `dynvalue`) or temporary bindings
   exist; add `$_` afterward; run `envexes` on the cached copy, since
   its results are not to be cached. Later, the final UTF-16 block could
   be kept in Os for the no-temporaries case.
4. `argheuristic` on every value is MSYS2's behavior and stays; with 3
   it runs only when the environment changes.

This takes in the earlier finding (11) that `makeenv` rebuilds and
sorts for every program. Note that for single-spawn `bash.exe -c` calls
(bench/agent), R, Q and step 2 above pay off even on the very first
spawn where step 3's cache is still cold.

### M. `plt_read` calls `GetConsoleMode` on every regular-file read

src/win32.cpp:2993-3002 (`plt_read`), 994-1015 (`classify`, `track`).

`classify()` deliberately returns 0 for `FILE_TYPE_DISK` ("files, which
never block and need no state"), so `track()` never registers a `Wobj`
for regular files. Then `plt_read` runs:
`if (!w && GetConsoleMode(h, &mode)) w = track(os, h);`
Because `w` is always null for regular files, every `os_read` of a disk
file executes `GetConsoleMode(h, &mode)` before `ReadFile`.

m8.md:268 measured `GetConsoleMode` on a regular file at **0.5 us** (vs
0.1 us for `GetFileType`, and 1.3 us for `ReadFile(128)` + seek back).
M8 step 2 fixed this in `plt_write` (src/win32.cpp:2953), but missed
`plt_read`. On `b6`'s 200,000-line file read loop this is ~100 ms of
wasted syscalls, and it also multiplies `pesniff`'s cost (R).

Suggested: immediately guard with `GetFileType(h)==FILE_TYPE_CHAR &&
GetConsoleMode(h, &mode)`, and better yet cache handle `FILE_TYPE_*` in
`Os`'s handle table (unifying with G) so neither `plt_read` nor
`plt_write` makes any extra type-query syscall on known handles.

### G. `plt_write` calls GetFileType at each new batch

src/win32.cpp:2898-2915. A handle without a Wobj gets a GetFileType
call (a syscall for disk files and pipes) at every write that starts a
batch, i.e. once per command writing to a file. Pair directly with M:
caching the handle type in `Os`'s handle table fixes both M and G at
once.

### N. `b_read` on regular files does 2 syscalls/line and drains `ahead` byte by byte

src/builtins.cpp:3520-3727 (`b_read`); src/shell.cpp:345-363 (`File`).

1. Line 3558 calls `os_peek(sh->os, in->h, 0, 0)` on every `read` call
   before checking cached `fileseekable(sh, in)`, even when `in->seek`
   already knows it is a seekable disk file (never a pipe).
2. Lines 3576-3592 read 128 bytes (`ReadFile`) and immediately call
   `os_seek` (`SetFilePointerEx`) to rewind unread bytes on every line
   — 400,000 syscalls on b6's 200k-line file (600,000 with M).
3. Lines 3622-3727 drain `ahead[0..want-1]` through the byte-by-byte
   loop (`putbyte(&line, c)` + `putbyte(&esc, 0)` + `charstart()` per
   byte) even though `ahead` already holds the whole line (for both
   seekable files and peekable pipes!), unlike the `F_MEM` fast path
   right above it (lines 3520-3551).

Suggested, cheapest first:
1. Check `in->seek == 2` (cached seekable) before calling `os_peek`.
2. Extend `F_MEM`'s in-place scan fast path to `ahead[aoff..alen)` when
   `delim` is present (or EOF) and `(raw || no '\\'/NUL)` and no CR
   needs stripping. Speeds up both regular-file and pipe `while read`.
3. Add a lazy-synced 16 KiB per-`File` seekable read-ahead buffer
   (research/perf.md §6, design/design-perf.md §1.3): fill on demand and
   issue one `os_seek` back only at sync points (`os_spawn`, `os_exec`,
   `os_seek`, `os_write`, `fileunref` on last ref, shell exit — same
   discipline as `wbuf`, so `bash -c 'read x' < file` leaves the
   parent's offset exact). Cuts 400k syscalls in b6 to ~600 `ReadFile`s.

### 12. Path conversion on every path operation

src/win32.cpp:858-880 (`widepath`); src/wide.cpp:32-42 (`towide`),
44-62 (`fromwide`), 185 (`nativepath`); src/expand.cpp:3082-3118
(`pathctx`, `resolve`).

- `widepath` calls GetFullPathNameW even on paths `resolve` has already
  made absolute and normal. That runs in user mode (ntdll string work
  under the PEB lock), about a microsecond next to the CreateFileW
  that follows, so a fast path for canonical paths is low priority.
  (`\\?\` paths already skip it.)
- `towide` and `fromwide` convert each code point through
  `utf8decode`/`utf16encode`, for every path, command line, spawn
  environment block, and every directory entry in `plt_list` (50,000
  calls per listing in b11!). An ASCII fast path pays off; `fromwide`'s
  3·len reservation goes with it.
- `pathctx` copies about 500 bytes (`PathCtx`, with 26 `drivecwd` Strs)
  per `resolve`. A pointer to `*sh->paths` plus the three overridden
  fields would avoid it. Minor.

### J. Here-document text is cloned into the store each time

src/exec.cpp:1817-1833. The body, expanded or raw, becomes an F_MEM
file through `sclone`: a zeroed class of up to twice the size (7), then
a copy. With a quoted delimiter the body is the parsed node's, and the
file could borrow it where the node outlives the file, which it does
not for `exec 3<<'EOF'`. That takes a lifetime flag on File; judge it
after 7, which halves the cost anyway.

### K. Startup registers a thread-pool wait

main_win32.cpp:191, src/win32.cpp:2765-2782. Each process, `-c :`
included, creates a named mapping and event and calls
RegisterWaitForSingleObject, which starts the thread pool. Other shells
need the channel to signal this one, so it cannot be lazy. Startup is
within 0.1 ms of the floor, which bounds any gain. If startup is
revisited: wait on the channel event in `plt_wait` instead of in the
pool; polling `chan->own` between commands already covers a busy
shell. Measure first.


## Small items

- 13: `hput` hashes the key twice (src/array.cpp:166-185): `hfind`, then
  `hashkey` again for the insert. Pass the hash through; b4 does 200k
  inserts.
- 14: `addentry` is O(n²) (src/glob.cpp:130), but only over the fixed
  /proc, /dev and mount lists.
- 15: `hash` (src/base.cpp:444) is a serial multiply per byte; names are
  short. Unlike `hashkey` in array.cpp, which must stay bash's FNV-1
  for associative array order, it could change freely.
- 16: `runprogram1`'s temporary-binding merge (src/exec.cpp:4535-4550)
  is O(nassign × nenv), a `cut` per entry. The environment is sorted
  by `exportless`, so binary search or a merge works. It deliberately
  does not stop at the first match: duplicates (bad imports) are all
  replaced.
- 17: `newx` (src/expand.cpp:84-92) takes an X and two 64-byte Bufs per
  text. Bump allocations, and Buf does not zero; only `alloc<X>` does.
- U1: `initvars` (src/unabashed.cpp:928-929) calls `setvar` then
  `setattrs(sh, c.head, V_EXPORT, 0)`, hashing and walking `sh->vars`
  twice for every inherited environment variable at startup. An
  `SV_EXPORT` flag on `setvar` halves env-import lookups.
- U2: `mainCRTStartup` (main_win32.cpp:209-212) calls `track`
  (`classify`) then `handleaccess` (`classify` again) for each of
  `std[0..2]`. Passing the known `Wobj` kind saves 3 duplicate
  `GetFileType`/`GetConsoleMode` calls at startup.
- U3: `printfmt` (src/b_printf.cpp:2252-2260) emits literal format
  characters one byte at a time via `putbyte`; scanning runs up to `%`
  or `\` and calling `print` is a tidy minor win for b13.
- U4: `runcapture` (src/exec.cpp:1114) re-parses `$(...)` and
  `${ ...; }` bodies on every loop iteration (b7, p4; research/perf.md
  §1.1/§1.2). Unlike P (trivial, zero risk), a parse cache must key on
  `(src, aliasseq, extglob, posix, extquote, expand_aliases)` and handle
  `LINENO` shifts; only revisit if b7/p4 still need more after P.


## Checked and fine

So the next review can pass over them:

- `safepoint` is a decrement and a branch (src/sched.cpp:473).
- `plt_levelsig` returns after a plain load of `nlevels` (a SEQ_CST load
  is an ordinary mov on x64).
- Buf does not zero (`allocbytes`): `callbuiltin`'s 4 KiB output buffer
  (src/exec.cpp:4037) is a pointer bump.
- `taskwrite` has a single-task fast path; `fileistty` and
  `fileseekable` cache per File.
- `pwd -P` walks components only in PM_POSIX; on Windows it prints the
  logical path, so the agent wrapper's `pwd -P >| file` is cheap.
- `assert` is `__builtin_unreachable`: checked `operator[]` costs
  nothing.
- Stripping `bash.exe`'s symbols. The README `-O2` build already emits
  no `.debug_*` sections; what remains is a 3,625-entry COFF symbol
  table, 109,462 bytes or 6.4% of the 1,700,246-byte file (`strip`, or
  the `-s` CMake already passes to `unabashed`, removes it). The loader
  maps only sections, so the table costs nothing while running: six
  interleaved rounds of 200 warm `-c :` launches, both binaries in one
  directory, had medians of 11.32 ms (unstripped) and 11.22 ms
  (stripped), within noise, and every section's bytes are identical
  (`objcopy` + `md5sum`). Cold first-touch I/O is the only possible
  difference, about 27 pages at worst, which warm `bench/agent` runs do
  not exercise. Keep `-s` on the release binary for size, but do not
  expect a throughput gain; a real cold-start lever would be section
  merging or a smaller `.text`, not the symbol table. (`debug` keeps
  `-g3` by design.)


## Left alone

- `s+=` is now O(n) in-place within its store size class when
  `!st->hold` and `data >= st->mark` (src/vars.cpp:1425-1435,
  t/exec/1206-scalar-append.sh). Only `t="$t..."` stays O(n²), since
  `expandstring` builds the concatenated value in scratch before
  `setvar` sees a plain assignment.
- m8.md measured and rejected the variable-binding cache, and rejected
  copy-on-first-write fibers and launcher fibers.
- m8.md did the constant-word and simple-parameter fast paths,
  coalesced file writes and pipe read-ahead.
- Plain globs use the two-pointer matcher and `${x//p/r}` uses
  PatSearch; leave both alone while doing 4, B and 10.
- The job object per spawn (`newjob`: CreateJobObjectW,
  SetInformationJobObject, AssignProcessToJobObject, a suspended start)
  is how Ctrl-C is judged since Windows 8.
