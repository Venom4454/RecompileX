#!/usr/bin/env bash
set -euo pipefail
source_dir=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cxx=${CXX:-clang++-18}
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -fno-omit-frame-pointer -shared -fPIC -Wl,-z,lazy -o "$work/libstopreport.so" "$source_dir/StopReport.cpp"
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -fno-omit-frame-pointer -rdynamic -pthread -o "$work/host" "$source_dir/StopReportTest.cpp" -ldl
"$work/host" "$work/libstopreport.so"
"$cxx" -std=c++20 -O1 -Wall -Wextra -Werror -o "$work/rebind" "$source_dir/RebindTest.cpp"
"$source_dir/build.sh" "$work/ios"
library=$work/ios/RecompileX-StopReport.dylib
found=$("$work/rebind" "$library" _raise _mach_task_self_ _absent)
objdump=${OBJDUMP:-llvm-objdump-18}
lazy=$("$objdump" --macho --lazy-bind "$library" | awk '$NF == "_raise" { print tolower($3) }')
bound=$("$objdump" --macho --bind "$library" | awk '$NF == "_mach_task_self_" { print tolower($3) }')
wide() { printf '0x%016x' "$1"; }
expected=$(printf '_raise %s\n_mach_task_self_ %s\n_absent' "$(wide "$lazy")" "$(wide "$bound")")
if [ "$found" != "$expected" ]; then
    printf 'failed rebind\nexpected:\n%s\nfound:\n%s\n' "$expected" "$found"
    exit 1
fi
for name in _Aps5StartGuest_nid_no_patch _EnterGuestMainStack_nid_no_patch; do
    "${NM:-llvm-nm-18}" -gU "$library" | grep -q " T $name\$" || { echo "failed: $name is not exported"; exit 1; }
done
echo "ok rebind"
