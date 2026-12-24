#!/usr/bin/env bash
set -euo pipefail
source_dir=$(cd "$(dirname "$0")" && pwd)
output=${1:?usage: build.sh <output folder>}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$output"
symbols="'dyld_stub_binder', '_mach_task_self_', '_mach_thread_self', '_thread_suspend', '_thread_resume', '_thread_get_state', '_task_info', '_task_set_exception_ports', '_mach_port_allocate', '_mach_port_insert_right', '_mach_port_deallocate', '_mach_msg', '_vm_protect', '_mincore', '_pthread_get_stackaddr_np', '_pthread_get_stacksize_np', '_pthread_attr_setstacksize', '__Exit', '_os_proc_available_memory', '_vm_read_overwrite', '_dlsym', '_dladdr', '_setenv', '_sigaction', '_sigaltstack', '_raise', '_atexit', '_usleep', '_pthread_self', '_pthread_getname_np', '_pthread_create', '_write', '_memset', '_bzero', '__exit', '_exit', '___error', '_mprotect', '_open', '_close', '_pread', '_getpid', '_csops', '_clock_gettime_nsec_np', '_CC_SHA256', '__dyld_image_count', '__dyld_get_image_header', '__dyld_get_image_name', '_memcmp', '_memcpy'"
printf -- "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\ncurrent-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n    symbols: [ %s ]\n...\n" "$symbols" > "$work/libSystem.tbd"
"${CXX:-clang++-18}" --target=arm64-apple-ios18.0 -std=c++20 -O2 -Wall -Wextra -Werror -ffreestanding -fno-stack-protector -funwind-tables -fno-exceptions -fno-rtti -nostdinc++ ${STOP_REPORT_THOROUGH:+-DSTOP_REPORT_THOROUGH} -c "$source_dir/StopReport.cpp" -o "$work/StopReport.o"
"${LD:-ld64.lld-18}" -dylib -arch arm64 -platform_version ios 18.0 18.0 -install_name @rpath/RecompileX-StopReport.dylib -o "$output/RecompileX-StopReport.dylib" "$work/StopReport.o" "$work/libSystem.tbd"
