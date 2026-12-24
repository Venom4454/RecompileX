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
if [ -n "$("${NM:-llvm-nm-18}" -gU "$library")" ]; then
    echo "failed: the tweak exports a symbol, which could shadow one of the game's"
    exit 1
fi
echo "ok rebind"
"$cxx" -std=c++20 -O2 -Wall -Wextra -Werror -o "$work/signature" "$source_dir/SignatureTest.cpp" "$source_dir/../probe/GamePackage.cpp" "$source_dir/../probe/IpaArchive.cpp" -lz
printf 'int counters[100000] = {1}; int Next(int at) { return ++counters[at]; }\n' > "$work/signed.cpp"
"$cxx" --target=arm64-apple-macos15.0 -O1 -ffreestanding -c "$work/signed.cpp" -o "$work/signed.o"
printf -- "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-macos ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\nexports:\n  - targets: [ arm64-macos ]\n    symbols: [ dyld_stub_binder ]\n...\n" > "$work/libSystem.tbd"
for signing in adhoc_codesign no_adhoc_codesign; do
    "${LD:-ld64.lld-18}" -dylib -arch arm64 -platform_version macos 15.0 15.0 "-$signing" -install_name @rpath/signed.dylib -o "$work/$signing.dylib" "$work/signed.o" "$work/libSystem.tbd"
done
"$work/signature" "$work/adhoc_codesign.dylib" "$work/no_adhoc_codesign.dylib"
