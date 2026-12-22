#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(cd -- "$script_dir/../../.." && pwd)
if [ "$(uname -s)" != Darwin ]; then
    echo "RxProbe Objective-C++ SDK preflight requires macOS and Xcode" >&2
    exit 1
fi
if [ "$#" -ne 1 ] || [ ! -d "$1" ]; then
    echo "usage: preflight-objcxx.sh <existing-log-directory>" >&2
    exit 2
fi
log_dir=$1
clang=$(xcrun --find clang++)
sdk_root=$(xcrun --sdk iphoneos --show-sdk-path)
target=arm64-apple-ios18.0
includes=(
    -I"$script_dir"
    -I"$repo_root/tools/ios/toolchain"
    -I"$repo_root/tools/ios/convert"
    -I"$repo_root/core/recompiler/player"
    -I"$repo_root/core/recompiler/src"
    -I"$repo_root/core/recompiler/include"
    -I"$repo_root/core/relinker/domain/include"
    -I"$repo_root/core/relinker/elfpatcher/include"
    -I"$repo_root/core/relinker/relinker/include"
    -I"$repo_root/core/relinker/codegen/include"
    -I"$repo_root/core/relinker/io/include"
)

check_source() {
    local label=$1
    local source=$2
    shift 2
    local log="$log_dir/objcxx-syntax-$label.log"
    if ! "$clang" -std=c++20 -fobjc-arc -fblocks -target "$target" -isysroot "$sdk_root" -fsyntax-only \
        "${includes[@]}" "$@" "$source" >"$log" 2>&1; then
        echo "RxProbe Objective-C++ syntax preflight failed for $label; see $log" >&2
        tail -100 "$log" >&2
        return 1
    fi
    printf 'RxProbe Objective-C++ syntax preflight passed: %s\n' "$label"
}

check_source base-main "$script_dir/Main.mm"
check_source toolchain-main "$script_dir/Main.mm" -DRXPROBE_TOOLCHAIN=1
check_source integrated-main "$script_dir/Main.mm" -DRXPROBE_TOOLCHAIN=1 -DRXPROBE_CONVERT=1 -DRXPROBE_PLAYER_UPDATE=1
check_source player-update "$repo_root/core/recompiler/player/Player.mm"
