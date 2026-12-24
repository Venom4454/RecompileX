#!/usr/bin/env bash
set -euo pipefail
source_dir=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cxx=${CXX:-clang++-18}
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -shared -fPIC -Wl,-z,lazy -o "$work/libstopreport.so" "$source_dir/StopReport.cpp"
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -rdynamic -o "$work/host" "$source_dir/StopReportTest.cpp" -ldl
"$work/host" "$work/libstopreport.so"
