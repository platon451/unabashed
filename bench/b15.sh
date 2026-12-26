# Repeated native launches from an MSYS-mode shell. Set BENCH_ARGV to
# the MSYS directory containing tools/argv.cpp built as argv.exe, e.g.
# /c/scratch/ub-bench/bin after bench/agent/run. Start without argv on PATH.
PATH=$PATH:${BENCH_ARGV:?directory containing argv.exe}
export ARGV_SHOW=BENCH_VALUE BENCH_VALUE=/c/bench
for ((i=0; i<100; i++)); do
    argv || exit 1
done
