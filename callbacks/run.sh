#!/usr/bin/env bash
# Builds HiGHS (shared), then checks its callbacks from C, C++, Python (highspy built
# from the same source) and C#: correctness checks drawn from past HiGHS issues, and
# the time a do-nothing simplex callback adds to a solve. Prints one result line per
# test and writes <work-dir>/results.csv.
#
# usage: run.sh <highs-source> <work-dir>
# EXPECTED_FAILURES: optional file of "<lang> <test>" lines that must fail. The exit
#   status is non-zero when any result differs from that.
# JOBS: build jobs, default 4.
set -eu
src=$(cd "$1" && pwd)
mkdir -p "$2"
work=$(cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
prefix=$work/install
models=$work/models
export CMAKE_BUILD_PARALLEL_LEVEL=${JOBS:-4}
export LD_LIBRARY_PATH=$prefix/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH} # for C#
# simplex-overhead fails when the callback makes the solve slower than this. Before
# HiGHS#3850 is fixed, the C API pays about 2.6 on Linux with gcc; C++ about 1.0.
ratio_limit=1.5

cmake -S "$src" -B "$work/highs-build" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
  -DBUILD_TESTING=OFF -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$work/highs-build" --config Release
cmake --install "$work/highs-build" --config Release
# The timings depend on it: clang elides the copy of #3850, gcc does not
compiler=$(sed -n 's/^CMAKE_CXX_COMPILER:FILEPATH=//p' "$work/highs-build/CMakeCache.txt")
echo "compiler: $compiler $("$compiler" -dumpversion)"

mkdir -p "$models"
python3 "$here/gen_models.py" "$models"

cmake -S "$here" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$prefix"
cmake --build "$work/build" --config Release

python3 -m venv "$work/venv"
venv_python=$work/venv/bin/python
"$venv_python" -m pip install --quiet "$src"

dotnet build "$here/csharp" -c Release -p:HighsSource="$src" -o "$work/csharp" \
  -p:BaseIntermediateOutputPath="$work/csharp-obj/"

failed=0
echo "lang,test,result,expected,seconds_without,seconds_with,calls,ratio,us_per_call" >"$work/results.csv"
check() { # <lang> <command...>
  local lang=$1
  shift
  local tests test out status result expected time
  # Its own statement, so that set -e stops the run when a program cannot start
  tests=$("$@" --list)
  [ -n "$tests" ] || { echo "$lang lists no tests"; exit 1; }
  for test in $tests; do
    # A hang (#3822) or a crash fails this test only
    status=0
    out=$(timeout -k 10 120 "$@" "$models" "$test" 2>&1) || status=$?
    [ "$status" != 124 ] || out="$out
timed out after 120 s"
    result=PASS
    [ "$status" = 0 ] || result=FAIL
    time=,,,,
    if echo "$out" | grep -q '^TIME,'; then
      time=$(echo "$out" | awk -F, '/^TIME,/ { printf "%s,%s,%s,%.2f,%.1f", $2, $3, $4, $3 / $2, $4 ? 1e6 * ($3 - $2) / $4 : 0 }')
      # No calls means the callback never ran, so the timing shows nothing
      echo "$time" | awk -F, -v limit="$ratio_limit" '{ exit !($3 > 0 && $4 <= limit) }' || result=FAIL
    fi
    expected=PASS
    if [ -n "${EXPECTED_FAILURES:-}" ] && grep -qx "$lang $test" "$EXPECTED_FAILURES"; then
      expected=FAIL
    fi
    [ "$result" = "$expected" ] || failed=1
    echo "$lang,$test,$result,$expected,$time" >>"$work/results.csv"
    echo "$result $lang $test (expected $expected) $time"
    [ "$result" = PASS ] || echo "$out" | tail -5 | sed 's/^/    /'
  done
}
check c "$work/build/callbacks_c"
check cpp "$work/build/callbacks_cpp"
check py "$venv_python" "$here/callbacks.py"
check cs dotnet "$work/csharp/callbacks.dll"
exit "$failed"
