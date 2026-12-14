# libunabashed: the shell inside a host process

libunabashed runs bash scripts inside the calling process, on the real
OS. One run, `ub_run(os, cmd)`, is one "bash" process: bash's
arguments, environment, directory and std handles in, its status out.
Programs it starts are real processes, while subshells, pipelines,
command substitutions and background levels run inside the run. When
the run ends, everything it started has ended too, and the host is as
it was. unabashed.h is the API; this note covers the contract around it,
how it is built, and where it differs from the executable.

The first host in view is Prospero (~/src/harness), which runs each tool
command as `SHELL -c CMD` and needs a soft stop, a hard stop, and no
leftovers.


## Building

The Windows x64 root, `libunabashed_win32.cpp`, is one translation unit, compiled as an
object and linked into a C or C++ host with the C compiler:

    c++ -std=c++20 -O2 -fno-exceptions -fno-rtti -fno-threadsafe-statics \
        -c libunabashed_win32.cpp

- Windows: it needs kernel32, plus advapi32 at run time (for entropy,
  loaded once per handle). It needs memcpy, memmove, memset, memcmp and
  strlen from the host's CRT or the host's own (tools/ubhostw.c).
- Exports: only `ub_*`. Every name of the shell's is in
  `namespace unabashed { namespace { ... } }`, so none merges with a
  host's, not even the inline members of its types. The asm labels are
  local. There are no global constructors, no C++ runtime, no entry
  point, and TLS only on POSIX.

With CMake (CMakeLists.txt), a host takes the library as a subproject,
which defines only the library: `unabashed::unabashed`, an object
library with unabashed.h on its include path, built with the host's
build type.

    FetchContent_Declare(unabashed URL ... URL_HASH SHA256=...)
    FetchContent_MakeAvailable(unabashed)
    target_link_libraries(host PRIVATE unabashed::unabashed)

A host built with ASan adds it to the library's target as well:
`target_compile_options(libunabashed PRIVATE -fsanitize=address)`.

At the top level, `check-lib` builds the x64 hosts `ubhost.exe` and
`ubtiny.exe` and checks the library objects at -O2 and -O0. Run the
hosts separately.

`tools/check-lib` checks the objects:
- `nm` shows only `ub_*` and imports, at -O2 and -O0;
- no static constructors and no C++ runtime symbols;
- no `.unabash` section.

`ubcollide` links a translation unit that defines the shell's own names
(`Str`, `Arena`, `fiberswap`, `jmpsetasm`, placement new) beside the
library.


## How it fits the shell

The library is the shell's core, plus the real platform layer
(src/posix.cpp with src/linux.cpp or src/darwin.cpp, or src/win32.cpp)
and a library module (src/libposix.cpp with src/liblinux.cpp or
src/libdarwin.cpp, or src/libwin32.cpp). Each root includes the pieces
for its platform, then src/ub.cpp, the entry points.

**The platform table.** The module's table, `libvtable`, is the
executable's `pltvtable` with some entries replaced:
- refusals for whatever would change the host process: exec, images,
  signal dispositions, terminals, process groups, limits;
- records around each entry that creates a resource.

Both tables are constexpr, so calls through either fold to direct calls.

**LIBMODE.** Library-only code in the core and the layers sits in
`if constexpr (LIBMODE)` branches, or in conditions the front end folds
(`!LIBMODE || ...`). `UB_LIBRARY` is 1 only in the libunabashed_*.cpp roots. A name
used only in such a branch is declared for every build (api.cpp, the
`lib_*` hooks) but defined only in the module, so the executables never
reference it. The executables stay byte-identical across library work.
This is checked by per-function disassembly of release builds with
clang, g++ and both mingw targets.

**A run.**
1. `ub_run` does its setup on the host's fiber, using raw reserve and
   commit only.
2. `sh_main` runs on a fiber of the run's own. On Windows the thread is
   converted to a fiber for the run, unless it already is one.
3. Teardown runs back on the host's fiber.

**Ending a run from anywhere.** Every resource is recorded the moment
it exists: reservations, descriptors and handles, fibers, helpers,
registered waits, programs. An abort (out of memory, a cancel, a
deadlock) can then switch straight back to the host's fiber,
abandoning every fiber of the run where it stands. Teardown frees what
the records list, without calling the core.

**Teardown order.**
1. Flush output.
2. With `linger`, ask the programs still running to end (SIGTERM, with
   SIGCONT, to their groups on POSIX; through `softsig` on Windows,
   else not at all) and wait up to that many ms for them.
3. Kill the run's programs: their sessions on POSIX, the job on
   Windows. Then wait up to 1 s for them. In terminal mode, but after a
   cancel, steps 2 and 3 instead reap those exited and leave the rest
   running; after a cancel they reach each program by its pid and a
   group it made, but not what it started in the host's group (see
   Terminal mode).
4. Windows: unregister the pool waits.
5. Close the recorded descriptors and handles.
6. Terminal mode (POSIX): give the terminal back (see Terminal mode).
7. End or orphan the helpers.
8. Free the fibers.
9. Release the reservations.
10. Restore the thread's signal mask (POSIX), then release the
    terminal's claim.


## Decisions

- **Leftovers are killed when a run ends**, but in terminal mode, where
  only a cancel kills them (see Terminal mode). Top-level procsubs first
  get up to 1 s to finish, so that `cmd > >(sort > out)` and
  `exec > >(tee log)` complete.
  A host that sets `linger` gives the programs left a SIGTERM and that
  long to act on it first, however the run ends (a cancel too). It
  waits for the programs the run started, not for what they started.
  - POSIX: a program that calls `setsid` itself escapes.
  - Windows: the run's kill-on-close job holds every program.
- **`$$` is a virtual pid**, unique across runs and hosts, and never a
  real pid. `sh -c "kill $$"` cannot reach the host, and concurrent runs
  never collide on `/tmp/x.$$`. `$PPID` is the host's pid. `ub_cmd.pid`
  and `.ppid` override both; the drop-in hosts pass their own.
- **Programs are isolated from the host's terminal, console and group.**
  - POSIX: each program starts a session, but under `UB_TERMINAL`,
    where it stays in the host's session and group (see Terminal
    mode).
  - Windows: each program gets a console process group and a hidden
    console of its own (CREATE_NEW_PROCESS_GROUP|CREATE_NO_WINDOW),
    unless it is handed a console handle.
  - `UB_SHARECONSOLE` shares the host's console and group, as the
    executable does.
  - No terminal or console mode is ever changed, except under
    `UB_TERMINAL` (POSIX), where runs use the host's terminal and give
    it back (see Terminal mode).
- **Soft stop is a signal; hard stop is a cancel.**
  - `ub_signal(os, TERM|UB_GROUP)` reaches every level and every
    program, as a terminal's signal would. For a non-terminal signal it
    follows bash: a level waiting on a program takes the signal once
    the program ends.
  - Under `UB_TERMINAL` a `UB_GROUP` signal means the terminal sent it:
    the kernel gave it to the programs already, or never will, so it
    reaches every level and no program. To end programs, cancel, with a
    linger to let them exit first.
  - On Windows a program gets a forwarded signal through, in order:
    - the signal channel, if it is an unabashed shell;
    - the host's `softsig` hook;
    - termination with 128+n.
  - `ub_cancel` ends the run at its next check point and returns
    `-UB_ECANCELED`.
- **Limits are finite by default.**
  - `memlimit`: min(1 GiB, RAM/4).
  - `fds`: min(256, RLIMIT_NOFILE/4), or 256 on Windows.

  A run past a limit fails with `-UB_ENOMEM` (or E_MFILE inside the
  run), and the host never fails.
- **On Windows the library never names the host's image.**
  - `root` is the directory of the install's shell. It gives the
    persona, fstab, profile, default PATH and `command -p`.
  - `self` is a real unabashed executable, for `$BASH`, `$SHELL` and
    sh/bash `#!` scripts.
  - With no `self`, such scripts run in-process, as scripts without `#!`
    do, with the `#!` line's options applied.
  - With no `root`, built-in defaults apply, and paths show in msys form
    with `/` as the drive of the working directory, or with `UB_SYSROOT`
    as the system drive (the Windows directory's), so that runs started
    on other drives agree on what `/` means. Every drive is `/c/...`, and
    a one-letter directory at the top is a drive, as in MSYS2.
- **Signal numbers** are the host's on POSIX and Linux's on Windows.
- **The interface has a version, not struct sizes.** `UB_VERSION`
  (0xMMmmpp) names the release that last changed unabashed.h.
  - Its structs only gain fields, at their ends.
  - In the structs the host fills (`ub_config`, `ub_cmd`), zero means
    the default, or off.
  - So a host written for an older version, its structs zeroed, builds
    and runs as before.
  - A host is built with the header beside the library's source, as
    the library is only built from source, so the two cannot disagree
    on a layout.


## The host contract

`ubhost --check` enforces what it can (see Testing).

**The library guarantees:**
- **No process-wide state changes:** no signal handler or disposition,
  terminal or console mode, cwd, umask, rlimit or environment. Only
  `ub_run`'s thread mask changes, and it is restored. Under
  `UB_TERMINAL` the run changes the mode of its session's terminal, and
  gives it back as it ends (see Terminal mode). A script's
  `umask` is the run's own: files it creates get their mode by
  `fchmod`, and its programs a fork that sets their mask. One
  exception: where the mask cannot be read from `/proc/self/status`
  (macOS, Linux before 4.7), a script that asks for the inherited mask
  (`umask` printing it, or a symbolic mode) reads it the only way
  POSIX has, setting it and setting it back at once.
- **No process-level calls:** no `waitpid(-1)`, `exit` or `setsid` in
  the host.
- **Host handles are left alone.** `ub_cmd`'s handles are duplicated at
  the start:
  - POSIX: `F_DUPFD_CLOEXEC`, at 10 or above;
  - Windows: non-inheritable.

  The run owns and closes the duplicates. Any other descriptor is EBADF
  inside the run, and nothing of the host's is made inheritable outside
  `spawnlock`. A `ub_cmd.std` of -1 (Windows also 0) is the null device,
  and `UB_CLOSED` none: that std is closed for the run and its programs,
  as for the executable started without it. A POSIX host that passes
  it for one closed on entry holds that number open until `ub_run`
  returns (`/dev/null` will do), so that none of the library's own
  descriptors takes the number (`/dev/fd/0` would name it). Any other
  value must be open.
- **Nothing is left behind.** After `ub_run` returns, no thread,
  mapping, descriptor, handle, child or zombie remains. Three
  exceptions:
  - a killed straggler that was not yet reapable after 1 s, which a
    later call reaps;
  - in terminal mode, the programs a run leaves running, which a later
    call reaps once they end (see Terminal mode);
  - the Windows helper orphans described under Known deviations.

  Both kinds of POSIX leftover wait in the process's 64 graves: past 64
  at once, the rest stay zombies until the host exits.
- **Signals reach only its own programs (POSIX).** Each program leads
  a process group, which may outlive it, and the run signals that
  group (a group signal, teardown's kill). So that its id is never
  another's by then, an exit is read with WNOWAIT and the zombie held,
  its pid in use, until teardown's kill, which reaps it. Past 64 held,
  the oldest is reaped, and its group is never signalled again.
  Linux's raw `waitid` gives the program's resource usage at once.
  macOS's gives none, so there a program alone in its group is reaped
  at once, its group forgotten, and a held one's time is counted only
  when it is reaped. In terminal mode a job's programs are in its
  group, which the run signals once per pass, while it is known to
  exist; the host's group it never signals: a program there gets its
  signal by its pid, and a group it made (see Terminal mode).

**The host must:**
- **Not reap children it did not spawn.** A SIGCHLD of SIG_IGN, or
  SA_NOCLDWAIT, makes `ub_run` return `-UB_ECHILD`. Nor set
  SA_NOCLDSTOP: a stop then sends no SIGCHLD, and a foreground wait
  polls for one every 16 ms.
- **On macOS, ignore SIGPIPE and SIGXFSZ.** macOS directs both at the
  process, not the thread, so `ub_run` refuses with `-UB_EINVAL`
  otherwise. On Linux the run blocks both in its thread and drains them
  afterward.
- **Keep `ub_cmd` valid until `ub_run` returns**, and close its own
  write ends only then.
- **Keep its own descriptors out of programs.** Make them close-on-exec
  (on Windows, non-inheritable), or create them under the same
  `spawnlock`. That lock brackets every moment the library holds a
  handle a program could inherit.
- **Use `flock` or OFD locks.** A POSIX `fcntl` lock belongs to the
  process, so a run that closes a file the host has locked releases the
  host's lock.
- **Build the library with ASan if the host uses it.** Hooks run on
  library fibers, and only an ASan build tells ASan about them (POSIX
  only: the Windows fibers are not annotated).
- **On POSIX, feed the `child` hook to a keeper** if programs must not
  outlive a crashed host. On Windows the job ends them. In terminal
  mode a program the run leaves running gets its `live 0` as the run
  ends: it is no longer the run's, and its pid may later be another's.
- **Not call the library from a hook, nor unwind out of one.** A hook
  must be brief (see Hooks).
- **Under `UB_TERMINAL`, lead the terminal's session** with its own
  group in front, pass its own pid as `ub_cmd.pid`, and forward each
  signal it gets, SIGCHLD too, plainly and without delay (see Terminal
  mode). On macOS, catch SIGWINCH, SIGURG, SIGIO and SIGCHLD, so that
  they reach its forwarder.

**Threading:**
- **`ub_run`** blocks its thread until the run ends. Each handle runs
  one at a time, and separate handles may run concurrently on separate
  threads, but only one run in the process may hold the terminal under
  `UB_TERMINAL` (`-UB_EBUSY`).
- **`ub_signal` and `ub_cancel`** may be called from any thread, even a
  signal handler or console control handler. They use only atomics,
  one wake and, in terminal mode, a `tcgetpgrp`. A forwarded SIGCHLD only wakes the run, to look for its
  programs' stops: it sets no signal and runs no CHLD trap (the run
  reaps its programs and queues those itself). 0.8.0 took it as a
  signal to the shell (a wait it interrupted returned 145), so a host
  forwards it only to 0.9.0 and later. Sent while no run is active,
  they apply to the next run, so a host that reuses a handle should not
  signal it while idle.
- **`ub_free`** must not race any other call on the handle.

**Running confined.** A host may confine its whole process before
`ub_new`: a Landlock ruleset or seccomp on Linux, a Seatbelt profile on
macOS, a restricted token on Windows. Programs inherit it, so spawn and
wrap need no part in it. The library makes no thread of its own on
POSIX, so a confinement applied to the process covers every run (on
macOS a prompt's `\u` calls getpwuid_r, which may start system worker
threads; Windows uses I/O helper threads and thread-pool waits, which
a token covers). What the library touches on its own, and how each
degrades when refused:
- **POSIX:**
  - the temporary directory for here-documents: access(2) picks the
    first writable of TMPDIR, /tmp, /var/tmp, /usr/tmp, and where the
    file is then refused (EACCES, EPERM, EROFS, as under Landlock, which
    access(2) doesn't consult) the next is tried; with none, the
    here-document fails as bash's does;
  - `/dev/null`, for a std the run closes, and for `&` jobs' input;
  - `/dev/tty`, stat only, to classify std;
  - `/proc/self/status` for the umask, else the set-and-restore race
    (see the guarantees above); `/proc/self/fd` for a directory pin's
    name, else the name's own resolution; a host's thread is told by
    tgkill, so `kill` of one is refused without /proc;
  - directory pins (`O_DIRECTORY` opens of the run's directories),
    which need read on macOS; without one, a program starts by chdir
    to its directory's name;
  - a program's first bytes (the `#!` sniff), and the files item 2 of
    the access hook asks for;
  - NSS (getpwuid_r) for `~user` and `\u`;
  - pidfd and epoll (Linux), kqueue (macOS), each falling back to
    polling; proc_pidinfo (macOS) for the descriptors to close in a
    child, else closing up to the limit;
  - Seatbelt must allow process-fork and process-exec;
  - terminal ioctls, on the host's descriptors only, in terminal mode.
- **Windows:**
  - `NUL`;
  - the run's TMP, TEMP and USERPROFILE for here-documents, each tried
    in turn where the file is refused, and TEMP first for msys mode's
    named files (a procsub read by name);
  - named pipes (`\\.\pipe\unabashed-*`), whose creation a token's
    denial fails at once with EACCES rather than retrying names; a
    pipe's later instances (a procsub's bridge) are made with the
    token's default DACL, since the named-pipe file system otherwise
    gives them a descriptor of its own that a write-restricted token
    can't open;
  - job objects: programs run without one where assignment is refused;
  - the signal paths (chansend, softsig, TerminateProcess);
  - the console's classification of std;
  - advapi32 for entropy, and for the token's default DACL above.

  A host under a write-restricted token must make that token's default
  DACL grant a restricting SID (the logon SID, say), or what the run
  makes for itself (pipes, events, its programs' processes) is
  read-only to it. Programs built on the MSYS2 or Cygwin runtime (Git
  for Windows' tools) fail to start under such a token ("couldn't
  create signal pipe"); w64devkit's busybox and native programs run.

A refusal by the system reads as its error (`f: Permission denied`, or
macOS's `Operation not permitted`), never a hook's reason. The confined
checks (`ubhost --check --confined`, see Testing) run every case under
such a confinement.


## Terminal mode

`UB_TERMINAL` (POSIX, in `ub_config.flags`) lets runs use a terminal
interactively, as a shell in a terminal tab: Prospero's "bash
(builtin)". The terminal is std[2]'s, else std[0]'s. With neither a
terminal the flag does nothing, and the run is isolated as without it.

**The host:**
- leads the terminal's session, with its own group in front:
  `getsid(0)==getpid()==tcgetsid(fd)` and `tcgetpgrp(fd)==getpgrp()`;
- passes its own pid as `ub_cmd.pid`;
- forwards each signal it gets with `ub_signal`, plainly (without
  `UB_GROUP`), from a signal thread, as ubcheck's terminal child does
  (termforward, tools/ubcheck.c), SIGCHLD too, with SIGCHLD blocked in
  every thread. A program's stop comes with no exit event, so the run
  learns of it by that wake. On Linux it is needed (the run blocks
  SIGCHLD in its own thread, since Linux drops a default SIGCHLD that
  the thread that forked does not block); without it a foreground wait
  polls every 16 ms. On macOS the run's kqueue records SIGCHLD itself,
  and the forward is harmless. A HUP too, though the run makes its own
  of a hangup (below). It forwards without delay: the kernel sends the
  terminal's ^C to the programs at the same moment (Signals, below).
- on macOS, catches SIGWINCH, SIGURG, SIGIO and SIGCHLD with a handler
  of its own (one that never runs, the signal blocked in every thread).
  There a signal whose default is to ignore it is discarded when sent,
  blocked or not, so a resize, say, would never reach the forwarder.

`ub_run` returns `-UB_EINVAL` if any of that fails, and `-UB_EBUSY`
while another run in the process holds the terminal: one at a time, by
a process-wide claim, and runs may follow one another. On Windows
`UB_TERMINAL` is refused with `-UB_EINVAL`, its meaning left open.

**Modes.** A run changes the mode of its session's terminal and of no
other. A descriptor is that terminal when `tcgetsid(fd)==getsid(0)`,
which `/dev/tty` is too. Any other terminal is none to the run
(E_NOTTY), as in every run without the flag. So the line editor's raw
mode (^C, ^Z and ^\ are keys), the mode `bind -x` code runs in, `read
-s`, `-n` and `-e`, and checkwinsize work as in the executable. A resize
comes as the host's forwarded SIGWINCH: the library installs no
handler. The run blocks SIGTTIN and SIGTTOU in its thread until it
returns, so that it may take the terminal back from a group that took
it.

**Handback.** As the run ends, however it ends, before its mask is
restored and the claim released:
- the host's group is put back in front, if another holds the terminal;
- after a cancel, the mode is the one the run began with;
- otherwise the run's own change, if still in effect (an abort inside a
  `bind -x` key, out of memory), is undone, with bracketed paste off. A
  program's change (`stty -echo; exit`) stays, as under bash.

The calls are TCSANOW, and their errors ignored: a terminal hung up has
nothing to give back.

**Job control.** An interactive run has job control (`-m`), as bash
on a terminal, with the host's group as the shell's: `$$`'s group is
the host's, and the shell gives the terminal to its jobs and takes it
back. A non-interactive run has none, as bash's.

**Programs.** The terminal is their controlling terminal (`/dev/tty`
opens). They start with an empty mask and default dispositions, but for
what the run ignores (on entry, `trap ''`, and INT and QUIT for a
background job of shell code). Where each runs:
- A program in front, and a pipeline in front whose every stage starts
  directly (decided up front, a script without `#!` sniffed as shell
  code), is a job: its group of its own holds the terminal until it
  ends or stops, so the terminal's ^C, ^\ and ^Z reach it from the
  kernel, and `tcgetpgrp` names it meanwhile. These start by `fork()`
  (the child takes the terminal before its exec), so the host's
  `pthread_atfork` handlers run. A stopped job waits for `fg`, `bg` or
  `%N`, as in bash.
- A background program that starts directly (a simple command, its
  redirections plain and its words free of code: Known deviations) is a
  job in a group of its own too, with its real pid as `$!`; `fg` hands
  it the terminal, and it stops on TTIN when it reads the terminal from
  the background.
- Shell code stays in the run, its programs in the host's group: `( )`,
  a mixed pipeline (a builtin or function stage, as `true | sleep 5`),
  and in the background shell code, every pipeline (all-direct ones
  too), `( prog ) &` and every coproc. These can't stop (stage b2).
  Background ones, fiber jobs, ignore INT and QUIT and read the null
  device unless redirected; `fg`, `bg` and `%N` refuse them with bash's
  "job N started without job control".
- A pipeline gives the terminal back as its last stage ends, while
  earlier stages may still run (`tail -f log | head -1`), and at once if
  a stage falls back to shell code (a race, a DEBUG trap that changed
  PATH, `command_not_found_handle`); the terminal's ^C and ^\ that
  reach the host meanwhile are relayed to the pipeline's group, with a
  SIGCONT. Before each prompt the shell takes the terminal back, should
  anything have left it with a job.
- `exec` at an interactive top ends job control first: its program runs
  in the host's group, gets the signals sent to `$$`, and ignores ^Z
  there (the group is orphaned).

**Signals.** The host's forwarded INT, QUIT and TSTP are the terminal's
only while the host's group holds the terminal (`ub_signal` asks
`tcgetpgrp`): they go to every level of the run, as to every process
of bash's foreground job, and to no program, which the kernel signalled
already. While a job holds the terminal they are the shell's own, as a
`kill -INT $$` from elsewhere. A level waiting for a program acts on
the terminal's signal only if the program died of it too, as bash does.
The kernel signals the host and an ungrouped program at once, but the
run hears of it only through the host's forwarder, while bash has it at
once: so a program reaped dead of INT or QUIT, with no such signal
forwarded since it started, holds the run up to 250 ms for the host's
(none comes for another's `kill -INT`, and the run goes on without it).
The shell ignores QUIT, and the host's group is orphaned (its parent is
in another session), so ^Z stops nothing in it. The script's `kill 0`,
`kill -STOP 0` and `kill -$$` reach every level and each program still
in the host's group, by its pid, never a job's group or the host.
`suspend` and `kill -STOP $$` are refused (status 1), and `kill -TSTP
$$` (TTIN, TTOU) at the interactive top does nothing, as bash ignores
them. `ub_signal` with `UB_GROUP` is the terminal's too; to interrupt a
job in front, a host writes VINTR to the terminal instead.

**Stops.** A foreground job's stop has no exit event: the run learns of
it from the host's forwarded SIGCHLD (Linux) or its kqueue's
EVFILT_SIGNAL (macOS), in tens of microseconds, with a once-a-second
look as a safety net. Without either (Linux and no forwarding, or a
handler with SA_NOCLDSTOP) a foreground wait looks every 16 ms. An idle
prompt has no wakeups; background stops and ends are reported at the
next prompt (`set -b` notifies nothing at once).

**Hangup.** A read or write of the run's terminal (std's, or
`/dev/tty`) that finds it hung up, its master closed (POLLHUP: Linux's
hung up descriptors, macOS's TS_ZOMBIE), is taken as the kernel's SIGHUP
to the session's leader, the host: the shell takes a HUP before the
read's end of file. Each hangup is one HUP, however the host's
forwarded one races it: none is made if the host forwarded one already
in the run, and the host's next after one made is its duplicate, and
dropped. An interactive shell then dies of it as bash does: its history
saved, the job in front sent HUP to its group (during `fg` too), every
job sent HUP, and CONT if stopped, but those `disown -h` marked, its
EXIT trap run, and `ub_run` returns `UB_SIGNALED|129`. Not while
PROMPT_COMMAND, a trap or a sourced file runs, as in bash: then it saves
nothing and sends its jobs nothing. As bash, the terminal's controlling
process, would then have exited, and the kernel sent SIGHUP and SIGCONT
to the foreground group, a run that dies of a HUP sends them to each of
its programs still running in the host's group before it leaves them.

**Leftovers.** A run that ends otherwise than by a cancel (`exit`, end
of file, a death by a signal, out of memory, a deadlock) leaves its
programs running, as bash leaves its jobs. A job with a stopped program
gets SIGHUP and SIGCONT first, as the kernel gives a group whose leader
orphans it. Jobs lead groups of their own, so they outlive the run and
the host, as bash's do; programs in the host's group get the kernel's
SIGHUP as the host exits (only those that ignore HUP or left the
session survive). Those exited are reaped, the rest handed to the
process's graves (as `ub_free` leaves programs stuck in the kernel),
which any later call of the library reaps once they end: no later run
signals or waits for them. The `child` hook gets each one's `live 0`
then, as it is no longer the run's. Past 64 at once in the graves, the
rest are left unreaped, zombies until the host exits. A cancel ends
every program and job the run started, disowned ones too: SIGTERM and
SIGCONT, the linger, then SIGKILL, to each job by its group, once, and
to each other program by its pid and a group it made of its own (never
the host's). What a program started in the host's group is beyond a
cancel's reach: it lives on until the host's exit hangs it up.

**Deviations from bash on a terminal** (stage b1):
- Shell code can't stop (b2): `( )`, fiber jobs, and mixed or
  background pipelines. `make | tee log &` is a fiber job, and ^Z does
  nothing to `true | sleep 5` (a builtin stage), where `/usr/bin/true |
  sleep 5` stops.
- Fiber jobs and coprocs: `fg` and `bg` refuse them; they ignore INT
  and QUIT, so `kill -INT %N` doesn't end them; they read the null
  device unless redirected, where bash's would stop on TTIN; and their
  programs, in the host's group, get the kernel's SIGHUP when the host
  exits (Close, `exit`, `logout`, end of file), disowned or not.
  `kill %N` of a compound one reaches its level, not the program it
  runs.
- `kill 0` and `kill -STOP 0` reach the levels and the programs in the
  host's group, not the host (in bash -m `kill -STOP 0` stops bash).
- `suspend` and `kill -STOP $$` are refused, and `set -m` when the
  terminal can't be used ("no job control in this shell"), where bash's
  always succeeds.
- ^Z at the prompt is an editor key, so a TSTP trap doesn't run there.
- A background fiber job that traps INT runs its trap on each ^C at the
  prompt.
- A demoted pipeline stalls on a stage that ignores INT and QUIT and
  reads the terminal; once a pipeline's last stage has ended, ^Z does
  nothing while earlier stages run.
- After `kill` of a stopped job, bash announces it again as Stopped
  when the next prompt comes before its death; the run doesn't, as the
  executable doesn't.
- CHLD traps don't run for a stopped child (shared core), and a stage's
  INT death in a pipeline at an interactive top abandons the line (130)
  where bash keeps the pipeline's status outside a loop or list (shared
  core).
- A FIFO open in a redirection blocks the run, and a cancel can't end
  it.
- A level waiting for a program drops the terminal's INT, QUIT and TSTP
  that came meanwhile unless the program died of it, even when the
  level traps it, where bash runs the trap after the program (QUIT and
  TSTP always, INT in a non-interactive shell). The rule is the core's,
  as in the executable (waitdone).


## Hooks

Every hook in `ub_config` is optional. Each runs on `ub_run`'s thread,
inside the run, on whichever of its fibers reached it.
- **Brief.** A hook that blocks stalls the whole run, and `ub_cancel`
  takes effect only once it returns.
- **Small frames.** Deep in a recursion, a hook has only part of the
  64 KiB the shell's depth check keeps in reserve (stackroom,
  src/unabashed.cpp).
- **No reentry.** A hook never calls the library, nor unwinds out.
- **Borrowed strings.** What a hook is given is the library's, for the
  call only.

**`exit`** is called once as a run ends, with `ub_exit`:
- `status`, as `ub_run` will return it;
- `pwd`, the logical directory as `pwd` shows it, or null once the
  shell has lost its directory's name;
- `cwd`, the native directory programs start in, or null where there
  is none (Windows: a virtual directory, such as /proc);
- `env`, the exports as a program the run starts gets them (Windows: a
  native program, so converted from msys form);
- `delta`, what the run changed of those: `NAME=value` for each export
  set or changed, exported functions included (`BASH_FUNC_f%%=...`),
  and a bare `NAME` for each unset or unexported. It is against the
  exports as the command starts, after the startup files, compared as
  `env` is built, so neither the library's own HOME and PATH (Windows)
  nor a profile's PATH prefix shows in it. Null when unknown: the run
  ended within its startup files, or building the environment escaped
  (a deep function's export).

A host starts the next run from that state: `cwd` as its `ub_cmd.cwd`,
and `env` as its `ub_cmd.env`, or its own environment with `delta`
applied. Prospero keeps the directory and delta beside the tool's
output, so that the next command follows the agent's `cd` and
`export`. It applies the carried exports to the environment it passes
in, before the startup files, so one that a profile sets again shows in
neither the base nor the delta: by design, as the profile has the last
word on the next run too.
- **When:** after the EXIT trap, history, the last flush and the procsubs'
  second, before teardown. Programs left in the background are still
  running then.
- **What calls it:** `exit`, set -e, `exec` (a spawn and a wait here),
  a signal's death, and the end of the script.
- **Never on an abort** (a cancel, out of memory, a deadlock) nor when
  `ub_run` refuses to start, so its status is never negative.
- **Without the hook** the run builds no environment, at its start or
  its end.

**`access`** is asked of each file the script names, before the
platform's call, with `ub_access`: an op, flags, the path, and what it
is for (`why`, from 0.10.0).
- **Asked:** redirections and `$(<f)`, `source`, `test`, `cd`, globs,
  PATH and hash lookups, a script without `#!` as it is read, the
  history file, and a here-document's anonymous file (`UB_TEMPFILE`,
  with the directory it is made in: the first of the run's TMPDIR,
  /tmp, /var/tmp and /usr/tmp that access(2) finds writable, or on
  Windows the run's TMP, TEMP or USERPROFILE. Where the system then
  refuses the file, with EACCES, EPERM or EROFS as under a sandbox,
  the next is asked and tried; the host's refusal ends the walk). A rename is asked as an open of
  its target that replaces it.
- **Asked though the shell reads them** (from 0.10.0), since the script
  steers them: `BASH_ENV` and `ENV` (CONFIG, with UB_STARTUP, where a
  `source` inside a startup file is SOURCE with UB_STARTUP), the file
  `$INPUTRC` names, `HOSTFILE` (or `hostname_completion_file`), a
  zoneinfo file `TZ` names (CONFIG), any `$include` in those, in
  `bind -f`'s file or in a `bind` argument (CONFIG, or BUILTIN from
  `bind`, whose `-f` asks for its file twice: once to report, once to
  read), the `#!` line read to report a bad interpreter (COMMAND), and
  the file fc's editor leaves
  (HISTORY). A refused `BASH_ENV` prints its reason and startup goes
  on; a refused `TZ` file falls back to the TZ string; the others read
  as missing files.
- **Not asked:** what the shell opens or examines on its own, at fixed
  places, marked `OF_OWN` or `ST_OWN` where it calls the platform: a
  program's first bytes (the `#!` sniff, and the NUL check of a script
  without `#!`, whose text is then read asked), `/dev/null`, the
  password, group, services and hosts files, `/etc/localtime`, the
  profile and bashrc files (and `--rcfile`'s, which the host names),
  `~/.inputrc` and `/etc/inputrc`, terminfo's directories, the checks
  that its directory still leads there. None of these prints what it
  reads, and the startup files' own accesses carry UB_STARTUP. A site
  never marked is merely shown to the host, the safe direction for a
  mistake.
- **Paths** are absolute, as the system gets them. On POSIX they are
  joined, not resolved: `.`, `..` and links remain, so `source ./s`
  shows `$PWD/./s`. A policy that cares resolves them itself.
  On Windows they are native, with forward slashes, devices as
  `//./NUL`; a `//./` or `//?/` prefix before a drive is dropped, so
  `<//./C:/x/f` is asked as `C:/x/f`; virtual paths (/proc, /dev/clipboard) are never asked;
  nothing reads a link; and the file msys mode makes for a program to
  read a procsub by name is asked as `UB_TEMPFILE`, in its directory.
- **What for:** `why & 0xff` names the purpose, so that a host can
  hold `cd` to a read policy without breaking command lookup:
  - REDIRECT: redirections, `exec N<`, `$(<f)`, set -C's stat, and
    the file msys mode makes for a procsub (Windows);
  - SOURCE: `source` and `.`, their PATH search included;
  - SCRIPT: `bash FILE` (its PATH search too), and a program without
    `#!` as the shell reads it;
  - COMMAND: PATH and hash lookups, `type`, `command`, `exec`, `hash`,
    a `#!` interpreter's search, and the stats that explain a failed
    start;
  - CHDIR: the stat `cd`, `pushd` or `popd` decides on (and its retry
    from the directory itself), never a probe;
  - CDPATH: cd's probes: CDPATH's candidates, the `..` checks, `-P`'s
    walk, `cdspell` and native mode's case lookup;
  - TEST: `test`, `[` and `[[ ]]`. `-r`, `-w` and `-x` are asked with
    UB_READ, UB_WRITE or UB_EXEC on POSIX, then answered by the system
    (faccessat), and as a plain stat on Windows, from its mode bits;
  - GLOB: pathname expansion, `compgen -G`, and completion's patterns;
  - COMPLETE: completion's own lookups;
  - HISTORY: the history file and its replacement, fc's file;
  - HEREDOC: a here-document's anonymous file;
  - BUILTIN: `bind -f`, `cygpath -f`;
  - OTHER: anything else: `pwd -P`'s walk, and every READLINK.

  The core marks each call (`W_*`, src/api.cpp) in bits the library
  strips from os_open's flags and os_stat's follow, and in *err before
  os_list, so no state outlives the call. `UB_STARTUP` is or'd in while
  the startup or logout files run (profile, bashrc, BASH_ENV, ENV,
  bash_logout): a background job they start is marked only until they
  finish. BASH_ENV and ENV are startup files, so the expansion of their
  value, the file itself and everything it runs carry UB_STARTUP: a
  host that exempts UB_STARTUP accesses as the user's own exempts
  whatever an exported BASH_ENV names too, unless it exempts them only
  for an environment without BASH_ENV or ENV (and with its own HOME).
- **A refusal** fails the access as its error would, so a script sees
  what bash shows for that error: `f: Permission denied` and status 1
  for a redirection, no match for a glob, false for `test`, `command not
  found` for a PATH search, 126 for a script read (127 for
  `-UB_ENOENT`, with or without a reason), "cannot create temp file
  for here-document" for
  `UB_TEMPFILE`.
- **A reason** replaces the error's text: its first line, at most 255
  bytes, cut before a character it would split. The run keeps the last
  16 reasons, each with its error, as error codes of their own above
  any the system reports (`E_HOST`, src/libhooks.cpp); `errtext` shows
  the reason. Without a reason the plain error stands. `-UB_ENOENT`
  looks absent either way: status 127, the msys `.exe` retry, and a
  script's PATH search move on, and a reason shows only where the
  error is reported.
- **Loud refusals** (`UB_LOUD` in ub_config.flags, from 0.10.0): a
  refusal with a reason is reported where the shell would otherwise go
  on as if the file weren't there. A glob in word expansion fails as
  under failglob, with or without nullglob: `PATTERN: REASON`, status 1,
  the command discarded (a non-interactive shell ends, as bash's does).
  source's PATH search stops at the refused candidate (`source:
  PATH: REASON`, status 1), and cd's CDPATH search likewise (`cd: DIR:
  REASON`). The library records a glob's latest such refusal as the
  hook gives it (lib_globrefused), and expansion takes it after each
  glob. A PATH lookup and `test` keep their meaning (a refused
  candidate is skipped; test is false), completion and `compgen -G`
  stay quiet, and a refusal without a reason still looks like its
  error. So under UB_LOUD, a host that wants a source or CDPATH
  candidate skipped refuses it without a reason.

**`spawn`** is asked of each program the run starts, after the checks
that could refuse it anyway and before the platform's spawn, with
`ub_spawn`: the image, argv, environment and directory as the program
will get them. Pipeline stages, `&` jobs, coprocs and `exec` (a spawn
and a wait here) are all asked.
- **A script without `#!`** is never asked. The kernel would refuse
  it, and the shell runs it itself; the access hook sees it read. On
  POSIX the library tells first with a raw look at its first 80 bytes
  (no `#!`, no NUL), outside the run's descriptors and the access hook.
  A file the kernel would run anyway as text (a Linux binfmt_misc
  format) runs as shell code instead when the hook is set.
- **A refusal** fails as the system's would: `path: REASON` (or the
  error's text), status 126, or 127 for `-UB_ENOENT`. It is always a
  host's error (`E_HOST`), so the shell reports it in the hook's words
  rather than guessing at a cause ("bad interpreter", a lost working
  directory). PIPESTATUS keeps it, an `&` job ends with it, and a
  refused `exec` ends the run with it.
- **A wrapper** (`wrap`) starts instead: `wrap[0]`, absolute or the
  spawn is refused with `UB_EINVAL`. On POSIX its argv is `wrap[0]`,
  `wrap[1...]`, the path, then the program's argv, from `argv[0]`;
  everything else (descriptors, environment, directory, ignored
  signals, limits, its own session or the host's, an empty mask) is
  as the program's would be. A wrapper must:
  - inherit all of that and exec the program, so that `$!`, `kill` and
    the run's kill of its programs reach it;
  - otherwise stay in its session and exit as the program did,
    re-raising a signal it died of;
  - report its own failure to exec as bash does: 127 if the program is
    not there, else 126.

  `env` cannot serve: it loses the split between the path and
  `argv[0]`. `ubhost --wrap` is the test's wrapper.
- **A wrapper on Windows** gets a command line of `wrap[0]`,
  `wrap[1...]`, the path (backslashes), then the program's own line as
  one argument, so that splitting its line as any program does gives
  both back whole. Its image is `wrap[0]`, with the program's standard
  handles, CRT descriptors (`lpReserved2`), environment and directory.
  A wrapper must:
  - be a native program, and start the path with that line and all of
    those, untouched;
  - keep the program in a kill-on-close job of its own, since the run
    ends a program it started by ending the wrapper;
  - exit with the program's exit code.

  In msys mode the program's line is as the shell built it, arguments
  converted (`/c` is `C:/`, as in Git Bash).

**`trace`** is told of each simple command, with `ub_trace`: a START
once its words expand (as `set -x` shows them: its argv, its kind, its
id, and the shell level, `$BASHPID`, it runs in), and an END with its
status, before ERR and set -e. Ids count STARTs from 1, and an END
repeats its START's id; `ub_spawn.trace` is the id of the command
starting the program.
- **No START** for assignments or redirections alone, nor a command
  the DEBUG trap skips.
- **A command that started a program** ends once both it and the
  program have, with the program's status (`UB_SIGNALED|(128+n)` for a
  signal's death) and pid. A pipeline's stages end as they are reaped,
  so in join order, and an `&` job when it is reaped, perhaps long
  after. `exec prog` ends at the program's reap.
- **A command an escape abandons** (`exit`, set -e unwinding its
  callers, a fatal error, a cancel) has no END, unless it started a
  program.
- **A pipeline stage, `&` job or coproc** starting a program holds its
  START until the spawn: one that turns out to be shell code (a script
  without `#!`) is retracted unseen and starts again as what it runs.
- **At the run's end** the programs it kills end after the exit hook,
  from teardown, on the host's fiber; any that cannot be reaped then
  never end.
- **Records** are the library's (src/libhooks.cpp), from the run's
  arena with a free list: each fiber's open commands, innermost first,
  keyed by the core's `Simple` and the frame it started in. A START
  pops the fiber's records at its depth or deeper, which an escape
  left; an END pops those above its own; a fiber's end and teardown
  abandon what remains. One that started a program waits off the
  stack, its LibKid holding it, for the reap and its status
  (`lib_reaped`). The core makes one guarded call at START and at each
  END; no core struct grows.


## Known deviations and limits

**From the executable and bash, by design.** tools/ubhost.expect lists
the suite tests that fail through the drop-in, with reasons:
- No job control, and no terminal without `UB_TERMINAL` (with it, see
  Terminal mode). In a POSIX run without a terminal monitor never
  turns on by itself. At an interactive run's top,
  `set -m`, `set -o monitor` and `shopt -o -s monitor` fail with status
  1 ("no job control"), so `$-` has no m and a background job reads
  /dev/null, as under `bash +m`. `-m` in the arguments is refused at
  startup ("no job control in this shell"), as bash finding no
  terminal. A script or a subshell can still turn monitor on: nothing
  gets a group of its own, but fg and bg act on running jobs, and
  `set -e; set -m` goes on, as in bash. `suspend` is refused, and
  nothing stops.
- A background level is a fiber, not a process, so `$!` is a virtual
  pid, as under `tests --fibers`. A background simple command, coproc
  or pipeline stage that is a program starts directly instead, and `$!`
  is its pid. POSIX: plain redirections don't prevent that (files,
  dups, moves, closes, here-documents and here-strings, with no word
  that runs code, no `{var}`, and none naming BASHPID or PATH). Their
  open errors are reported before `[N] PID`, and a file without `#!`
  that the kernel would refuse is shell code from the start. A defined
  command_not_found_handle keeps a command a fiber only when its name
  has no slash and some word binds or names PATH; a program that isn't
  found after all runs the handler as shell code.
- `exec` does not replace the host. The program runs while the run
  waits, so the shell keeps its pid.
- A subshell is a level, so a stop signal it sends to `$$` is refused.
  Under bash the parent process would run its trap.
- Windows: no Ctrl-C judging, and no signal channel between separate
  shells.
- The working directory is held by name. POSIX: the directories the
  run enters are pinned too (plt_cwd), as the executable's are, but as
  the run's own descriptors, closed as it ends, and none where its
  budget is low (`ub_config.fds` under 24, as a `ulimit -n` under 96
  makes it): there programs cannot start in a removed directory. As the
  run never enters a pin, `pwd -P` and `cd` take the system's name for
  it (`/proc/self/fd` on Linux, `F_GETPATH` on macOS) where getcwd's
  would be, and the run's own relative names in a moved directory are
  lost until one of them renames it.
- `ulimit` keeps a table for the run's programs, as a subshell's; the
  run's own writes, descriptors and stack are not limited by it.
- A background level's open of a FIFO with no peer blocks the whole
  run, its own other levels too.

**Under a group TERM.** bash's top level dies at once, even while an
in-process subshell traps the signal; the library waits for the nested
level. "Terminated" job messages differ in a few cases.

**Residual delays.** A cancel or signal is seen at the next check point:
- every simple command;
- every 1024 loop iterations;
- every 4096 matcher steps;
- `plt_wait`, `plt_commit` and `plt_spawn`.

Still uninterruptible:
- opening a FIFO with no peer;
- a stuck kernel call;
- a long builtin other than a loop or a match.

**Speed.** The library always submits reads and writes that may block.
`read` takes a pipe a byte at a time, as in bash. While data is waiting,
a submitted pipe read is a FIONREAD and a read, so a read loop over a
pipe costs about 1.5x the executable's direct read (bench/b6: 9.3 s
through ubhost, 12.5 s through the executable, whose procsub reads
still poll first). A count of waiting bytes is never kept across reads:
another reader (a task, a program, the host) could empty the pipe in
between and leave a read blocked where a cancel cannot reach it.

**POSIX:**
- A program that calls `setsid` itself escapes the final kill. Hosts
  that care use the `child` hook.
- A fired one-shot macOS NOTE_EXIT can come before the program is
  reapable. Such a program drops to the backoff scan.

**Windows:**
- **Console writes** stay direct on the run thread, as the executable's
  are, so a console blocked by a selection blocks the run.
- **A console read in flight** at teardown is orphaned, not cancelled:
  cancelling would make the console drop the next line typed. The
  orphaned helper takes that line, and the handle is never freed, since
  the helper may still signal it.
- **Overlapped std handles** keep the executable's null-OVERLAPPED
  behaviour; bridging them is deferred.
- **XP (no CancelSynchronousIo).** A pipe read, write or connect in
  flight whose peer is outside the run orphans its helper. The helper
  frees itself on the peer's next operation, and that operation's data
  may be consumed. ubhost's "hard: read a host pipe" case checks this.
- **XP (no handle list).** Programs inherit by the spawn lock alone, so
  any inheritable host handle reaches them.
- **Before Windows 8 jobs do not nest.**
  - The run's job allows breakaway, so that a nested shell's programs
    can join that shell's own job.
  - A program created with CREATE_BREAKAWAY_FROM_JOB sits in no job
    until it is assigned to the nested run's job. If an outer run kills
    the nested host in that window, the suspended program is left in
    neither job, holding its inherited handles.
  - Inside a host job that forbids breakaway, a program runs jobless on
    a fallback list. Its own descendants then escape the final kill.
- **Vista and 7** are untested (no machine).


## Testing

**`ubhost`** (tools/ubhost.c with tools/ubcheck.c, or tools/ubhostw.c
with tools/ubcheckw.c on Windows) is a drop-in for the shell. It passes
its own pid, ppid, descriptors and entry dispositions, and forwards its
signals (on Linux the real-time ones too) or console events with
`ub_signal`. On POSIX, when it leads its terminal's session with its
group in front (std[2]'s terminal, else std[0]'s), as a terminal tab's
shell, it sets `UB_TERMINAL` and forwards every signal plainly, as
Prospero does; elsewhere the terminal's INT, QUIT and TSTP go with
`UB_GROUP` (Linux, by their SI_KERNEL code). `UBHOST_TERM=1` sets the
flag regardless (with no terminal it does nothing; a refused run is
reported, status 126, never retried without it) and `UBHOST_TERM=0`
never; the run does not see the variable. On macOS it catches SIGWINCH,
SIGURG and SIGIO (Terminal mode) in every drop-in run, but those
ignored on entry. The suites run through it:
- Linux (oracle image):

      ls t/exec/*.sh t/posix/*.sh |
      xargs -P 8 -n 4 env RECORD_SHELL=$PWD/build-lin/ubhost RECORD_CHECK=1 tools/record

- Windows:

      t/win32/run -s $PWD/ubhost.exe -x WORKDIR

- The editor sessions, in terminal mode on ptyrun's pty, with a Linux
  ubhost built for the oracle image (tools/README.md, Editor sessions):

      EDRECORD_SHELL=$PWD/build-lin/ubhost EDRECORD_CHECK=1 tools/edrecord t/edit/*.ed

Anything failing beyond tools/ubhost.expect is a bug. Three tests are
flaky for the executable too: t/exec/931 under the parallel run's load,
t/exec/1113's merged order, and t/win32/015 on XP; t/edit/097 and 099
are flaky through ubhost under load (a resize's WINCH by the signal
thread, behind the next keys).

**`ubhost --check [--quick]`** snapshots the host, runs each case
several times after a warm-up, and compares the snapshots by identity:
- mappings;
- each descriptor or handle with its flags;
- threads;
- signal and terminal state, or console state on Windows;
- cwd, umask, rlimits and the environment;
- descendants.

The cases cover:
- statuses and refusals;
- syntax checks (`bash -n -c`);
- the hooks, through a log each case checks, a second run started
  from the state the exit hook was given, refusals by rule, and
  programs wrapped in `ubhost --wrap`, and each command traced (with
  `$$` fixed, so that a subshell's shows), in a directory of files
  made for the cases ($T). The access log's lines read `WHY OP flags
  path` ("+S" after WHY for the startup files), and a case per purpose
  checks its mark, among them a host holding `cd` from a directory on
  PATH, whose program still runs. The "steered:" cases ask for each
  file the script steers the shell to read, and the "loud:" cases
  check UB_LOUD's reports, with and without a reason or the flag;
- leftovers and shutdown;
- children's signal state;
- concurrency (8 threads);
- soft and hard stops with timing;
- out of memory, including a sweep that aborts everywhere, run again
  with every hook set;
- the descriptor budget;
- SIGPIPE;
- on Windows, helper queues and fibers (`ub_system` is ubtiny's, below);
- on POSIX, `UB_TERMINAL`: every case but the pty ones again with the
  flag and no terminal (the "flag:" cases), the refusal of a host that
  does not lead its terminal's session, and the terminal cases below.

**`ubhost --check --confined`** (Linux, macOS) runs the same cases,
the terminal ones too, in a fresh ubhost it executes (`--confined-in
H`; a forked ASan process maps its allocator unevenly), confined as a
host may confine itself (Running confined above): writes only beneath /tmp and /dev,
TMPDIR at $T/tmp, and nothing readable beneath a directory $H
(/var/tmp/ubcheck.h.PID) that the unconfined parent makes and
removes. Landlock (Linux, by syscall, the ABI declared in ubcheck.c)
can only allow, so $H is left out by granting reads on every other
entry of / and /var/tmp, which therefore can't be listed; macOS uses a
Seatbelt profile. Confined-only cases read $H's file (plain error,
asked of the hook first), write to $HOME (refused), make a 200 KiB
here-document in TMPDIR, fall back from a TMPDIR of $HOME that
access(2) passes but Landlock refuses, run jobs, pipelines, procsubs
and kill, and on Linux try `kill -0` of an idle host thread's id ($HT,
refused). `ubhost --confine DIR[,DIR...][,-HIDDEN] ARGS` runs `ubhost
ARGS` so confined, writes beneath the DIRs only.

**`ubhost.exe --check --confined`** (Windows) runs the check in a child
under a write-restricted token, as a host may start: administrators
denied, privileges dropped, the logon SID, Everyone and RESTRICTED as
the restricting SIDs, the default DACL granting the logon SID, in a
kill-on-close job. Its TMP and TEMP are %TMP%\ubcheck.c, the one
directory granted to the logon SID, and the parent maps the spare drive
letter the token can't (UBCHECK_DRIVE). Confined-only cases write to
%USERPROFILE% (refused) and in TMP, make a 200 KiB here-document there
(asked as HEREDOC), run jobs, pipelines and procsubs, and run busybox.
`ubhost.exe --confine ARGS` runs `ubhost ARGS` under that token.

**The terminal cases** (POSIX) each run in a child of the check that
leads a fresh pty's session, its group in front, the pty its descriptors
0-2, as a terminal tab's host: `ubhost --term-case N`, executed anew
since the check has threads by then. It blocks every signal and forwards
each plainly from a sigwait thread, runs the case with `UB_TERMINAL`,
and reports over a pipe. Its snapshots add the terminal's mode (every
flag and `c_cc`) and foreground group, and each run must leave the mode
as it found it, but for what the case lets a program keep, and its group
in front. Its dispositions and mask are also compared with those before
the warm-up run, so that a handler the first run installs for good is
caught. The check's side pumps the pty's master: it drains the output,
and plays each run the case's steps (keys once some output shows,
delays, a resize, a cancel, a SIGINT|UB_GROUP, a plain SIGTSTP, a
hangup), then checks the output, and what the case left: programs that
must outlive the run, with their `live 0` from the `child` hook (then
killed, the last left for the library to reap), a file $UBF. A step
that waits for output may have a deadline in ms (scaled under ASan), as
for a prompt that must come back at once. An idle step samples the
host child's wakeups and CPU time over its span (Linux: its threads'
context switches and schedstat; macOS: proc_pid_rusage's interrupt and
package-idle wakeups, and user and system time), which must stay
within the case's limits (by default 1 wakeup, 5 ms). A case may name
signals the host must not get meanwhile (a mask). An outlive case's
script writes `L pid` (must outlive the run) and `G pid` (must not)
lines to $UBF: the check polls them for 1 s, then kills the L ones,
only ever the host's own unreaped children. `ubhost --tcfront [MS]`
prints "front" or "back", whether its group holds the terminal, and
each change for MS ms more. `UBCHECK_TERM=TEXT` runs only the terminal
cases whose names hold TEXT. A case that hangs up has its pty to one run, with no warm-up, and compares
what the dead terminal leaves alone: the dispositions and mask, the
threads, the descriptors' files, and the rest but the mappings. The
forwarder can hold a HUP back (300 ms), so that the hangup's comes
first, and an INT or QUIT (30 ms), so that the program's death comes
first. Whatever a case leaves, failed or not, the child kills as it
ends. The cases cover the refusals (a wrong pid, a second run, another
group in front), `read -s` and `-n` (on `/dev/tty` too), another
terminal left alone (`read -n` there stays canonical), the line editor's
keys in raw mode, a resize picked up by checkwinsize, and the handback
after a cancel at the prompt, in `read -s` and after a program's `stty`,
out of memory inside a `bind -x` key, and `stty -echo; exit`. Then
terminal mode's programs and signals: ^C to a program with an INT trap
($? 130, a new prompt) and to a subshell (every level), ^C and a
subshell's QUIT trap with the host's signal late, ^\ to a program, ^Z
doing nothing, a host's TSTP reaching a subshell's trap, a WINCH trap,
`/dev/tty` in a program, `kill 0` sparing the host, a SIGINT|UB_GROUP no
program gets, the terminal taken back from a program that took it and
died (`ubhost --tcgrab`), a cancel reaching a group a program made
(`ubhost --pgsleep`), and a cancel's linger (a TERM trap runs, once even
after `kill 0`); and its leftovers and hangups: `sleep 9 & exit` leaving
sleep running past the next run, a hangup at the prompt
(UB_SIGNALED|129, history written, `nohup sleep` alive, `sleep &` hung
up), in a comsub (its program hung up), with the host's HUP late, in a
script's read, and the one-HUP rule four ways (HUP trap lines: at once,
the host's late, the host's first, the host's during the handle's next
run). Then job control (interactive runs, `-m`): ^Z stopping a program
(148, with and without SIGCHLD forwarded), fg and bg (`ubhost
--tcfront` in back, then in front, ^C reaching it alone), an all-direct
pipeline stopped and continued, ^C relayed to a pipeline whose last
stage ended (the prompt back within 1 s), one ^C ending pipelines with
a script without `#!`, cancels with a job in front and a stopped one
(one TERM), a script's `kill -INT $$` while a job is in front (the
trap runs), `kill -STOP 0` sparing a job, exit warning of a stopped job
and then ending it, hangups with a stopped job, during `fg` and with an
exec'd program, a stopped leftover hung up and continued as the run
ends, the refusals (`suspend`, `kill -STOP $$`; `kill -TSTP $$`
silent), `wait` for a job something else stops (147), 500 grouped
programs with no ECHILD race lost, idle wakeups after every kind of
wait ended by ^C (with and without SIGCHLD forwarded), `fg` refusing a
fiber job, an interactive `exec` saving history and ignoring ^Z, its
program getting one WINCH per resize, `--tcgrab` grouped and not, and a
resize interrupting no `wait`.

On Windows, a watcher thread samples descendants while each case runs,
so leftovers are caught before `ub_free` closes the job.

Windows system objects the check tolerates:
- thread pool objects that come and go;
- critical sections' lock events, found through the process's
  critical-section list;
- handles protected from closing, which XP caches under load.

Limits of the check:
- Pool wait packets are budgeted (at most 8 more over the whole check).
  Before Windows 8 they are not objects, so a leaked registered wait
  shows only as a wait thread, every 63 waits.
- Images and views are compared whole, by allocation, since their pages
  split as copy-on-write data is first written.

Planted bugs it catches:
- an unrecorded handle;
- the spawn lock released before the inheritable duplicates close;
- no UnregisterWaitEx at teardown (the check crashes).

**`ubtiny.exe`** is a CRT-free x64 host with no `root`, no `self` and
no marker. It checks:
- `echo`;
- `#!/bin/sh` scripts, including a `-e` on the `#!` line;
- a script without `#!`;
- `ub_system`;
- that no program starts as its own image.

**Machines.** `--check` passes on:
- the Mac;
- Linux (the ubuntu VM);
- the Windows 11 ARM64 VM (x64);
- biron (x64).

**AddressSanitizer** (POSIX). Build the library and host with
`-fsanitize=address`, then run `ubhost --check`. Fibers are annotated
when the build has ASan (src/fibers_posix.cpp):
- every switch is announced, so ASan neither warns about
  `__asan_handle_no_return` nor misreads a fiber's stack;
- a fiber's last switch out (back to the host at the end of a run)
  passes no save, which frees its fake stack under
  `detect_stack_use_after_return`;
- a freed fiber that still owns a fake stack is entered once more to
  release it, and teardown does so for every fiber left.

`STACKAT` (src/base.cpp) takes the frame address for the stack-depth
checks instead of a local's, which ASan may move to a fake stack. ubhost
sets `quarantine_size_mb=0` by default: a quarantine holds freed blocks
and maps more memory every case, so snapshots would differ.

ASan passes `--check` on the Mac (clang) and the ubuntu VM (gcc), with
and without `detect_stack_use_after_return=1`, and catches a planted
overflow on the shell fiber. Linux clang cannot build the shell for
arm64 (no `__builtin_setjmp`). On the Mac the 300-programs case runs
about 9x slower under ASan, since each fork copies its shadow mappings.

## Deferred

- persistent shells and input fragments;
- host-supplied tables;
- a table version floor;
- job control for shell code on the terminal (stage b2): `( )`, fiber
  jobs and mixed or background pipelines that stop, all-direct
  background pipelines and `( prog )` as groups, direct coprocs,
  `kill %N` reaching a fiber job's program, and stop-aware pipeline
  joins (a pipeline's group kept in front until every stage ends, ^Z
  relayed after the take-back);
- terminal modes saved after a stop or a signal death, CHLD traps for
  stopped children, and bash's rule for a pipeline stage's INT death at
  an interactive top (shared core);
- a keeper process inside the library;
- `sh -c` in-process with no `self`;
- FIFO opens that a cancel can interrupt;
- bridging overlapped std handles;
- pidfd/kqueue in the executables;
- signals tagged with a run generation for reused handles;
- Vista and 7 testing.
