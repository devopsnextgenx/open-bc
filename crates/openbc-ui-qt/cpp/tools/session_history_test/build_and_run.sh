#!/bin/sh
# Builds and runs the SessionHistory XDG config-path regression test.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
CPP=$(cd "$HERE/../.." && pwd)
OUT=${OUT:-/tmp/session_history_test_build}; mkdir -p "$OUT"
g++ -std=c++17 -fPIC -Wall -Wextra -I"$CPP" $(pkg-config --cflags Qt6Core Qt6Gui) \
  "$HERE/session_history_test.cpp" -o "$OUT/session_history_test" $(pkg-config --libs Qt6Core Qt6Gui)
"$OUT/session_history_test"
