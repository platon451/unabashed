# unabashed: bash features at dash speeds

A from-scratch, faithful clone of GNU Bash 5.3 for **Windows x64 only**.
The executable is CRT-free. Substantially faster than Bash, with
performance matching or exceeding dash. The architecture
uses platform layers, and tests run against a virtual operating system.

The shell has two modes depending on its invocation name:

* `sh`/`ash`/`lash`: *native* mode with native paths, like [busybox-w32][]
* `bash` or any other name: *msys* mode with unix paths

The plain forms of `cat`, `head`, `wc`, `basename`, `dirname`, `rm`,
`mkdir` and `touch` run inside the shell when PATH leads to the MSYS2 or
w64devkit program. `UNABASHED_APPLETS=0` in the environment starts the
programs instead.

unabashed is written in a C++20 subset without the C++ standard library.
Line editing is built in and it has no dependencies.

## Build

Build directly with x64 [w64devkit][]:

    gcc -nostartfiles -fno-exceptions -O2 -o bash.exe main_win32.cpp

For development, CMakeLists.txt builds the shell, its tests and tools
at once, and gives a host the shell as a library (libunabashed,
unabashed.h, notes/library.md) through FetchContent or add_subdirectory.

### Quick development builds

From the repository root, configure once with `cmake -B build -G Ninja`.
Build only the target you need:

    cmake --build build --target fast
    build/fast.exe -c 'echo $((6*7))'

    cmake --build build --target fast-check
    sh tools/fast-check t/exec/1206-scalar-append.sh t/edit/001-echo.ed

`fast-check` runs the built-in tests. The script also runs the named
fixtures, rebuilding `fast-tests.exe` only when needed. It configures
`build/` on first use; set `UNABASHED_BUILD` for another Ninja directory.

These opt-in targets skip debug symbols and sanitizer checks. Use `check`
for final verification and the `-O2` build for performance measurements.


[busybox-w32]: https://frippery.org/busybox/
[w64devkit]: https://github.com/skeeto/w64devkit
