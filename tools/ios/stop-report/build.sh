#!/usr/bin/env bash
set -euo pipefail
source_dir=$(cd "$(dirname "$0")" && pwd)
output=${1:?usage: build.sh <output folder>}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$output"
symbols="'dyld_stub_binder', '_mach_task_self_', '_vm_read_overwrite', '_mach_vm_region', '_dlsym', '_setenv', '_signal', '_raise', '_write', '_memset'"
printf -- "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\ncurrent-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n    symbols: [ %s ]\n...\n" "$symbols" > "$work/libSystem.tbd"
"${CXX:-clang++-18}" --target=arm64-apple-ios18.0 -std=c++20 -O2 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -fno-exceptions -fno-rtti -nostdinc++ -c "$source_dir/StopReport.cpp" -o "$work/StopReport.o"
"${LD:-ld64.lld-18}" -dylib -arch arm64 -platform_version ios 18.0 18.0 -install_name @rpath/RecompileX-StopReport.dylib -o "$output/RecompileX-StopReport.dylib" "$work/StopReport.o" "$work/libSystem.tbd"
