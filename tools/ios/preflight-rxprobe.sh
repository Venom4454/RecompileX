#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(cd -- "$script_dir/../.." && pwd)
stamp_path=
build_dir=
while [ "$#" -gt 0 ]; do
    case "$1" in
        --stamp)
            [ "$#" -ge 2 ] || { echo "preflight-rxprobe: --stamp requires a path" >&2; exit 2; }
            stamp_path=$2
            shift 2
            ;;
        --build-dir)
            [ "$#" -ge 2 ] || { echo "preflight-rxprobe: --build-dir requires a path" >&2; exit 2; }
            build_dir=$2
            shift 2
            ;;
        *) echo "preflight-rxprobe: unknown argument: $1" >&2; exit 2 ;;
    esac
done

if [ -n "$(git -C "$repo_root" status --porcelain --untracked-files=all)" ]; then
    echo "preflight-rxprobe: validation requires a clean source checkout" >&2
    exit 1
fi
source_revision=$(git -C "$repo_root" rev-parse --verify 'HEAD^{commit}')

case "$(uname -s)" in
    Darwin)
        cxx=${RXPROBE_HOST_CXX:-$(xcrun --find clang++)}
        SDKROOT=${SDKROOT:-$(xcrun --sdk macosx --show-sdk-path)}
        export SDKROOT
        for tool in cmake xcodebuild xcrun; do
            command -v "$tool" >/dev/null 2>&1 || { echo "preflight-rxprobe: required Apple preflight tool is missing: $tool" >&2; exit 1; }
        done
        ;;
    *) cxx=${RXPROBE_HOST_CXX:-${CXX:-g++}} ;;
esac
if ! command -v "$cxx" >/dev/null 2>&1; then
    echo "preflight-rxprobe: host C++ compiler is unavailable: $cxx" >&2
    exit 1
fi
printf 'RxProbe preflight source: %s\n' "$source_revision"
printf 'RxProbe preflight host compiler: %s\n' "$cxx"
RXPROBE_HOST_CXX="$cxx" bash "$script_dir/probe/test-host.sh"

sanitizer_dir=$(mktemp -d "${TMPDIR:-/tmp}/rx-probe-sanitizers.XXXXXX")
trap 'rm -rf "$sanitizer_dir"' EXIT
includes=( -I"$repo_root/core/relinker/domain/include" -I"$repo_root/core/relinker/elfpatcher/include" )
signature="$repo_root/core/relinker/elfpatcher/src/macos/MacOsCodeSignature.cpp"
"$cxx" -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    "${includes[@]}" "$script_dir/probe/IpaArchive.cpp" "$script_dir/probe/GamePackage.cpp" \
    "$script_dir/probe/PkgInspector.cpp" "$script_dir/probe/PlaintextExtractionSelfTest.cpp" \
    "$script_dir/probe/PkgInspectorHost.cpp" "$signature" -lz -o "$sanitizer_dir/pkg_inspector_host_sanitized"
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    python3 "$script_dir/probe/test_pkg_inspector.py" "$sanitizer_dir/pkg_inspector_host_sanitized"
"$cxx" -std=c++20 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
    "$script_dir/probe/IpaArchive.cpp" "$script_dir/probe/GamePackage.cpp" \
    "$repo_root/tools/ios/convert/LinkedGameRecovery.cpp" "$script_dir/probe/GamePackageHost.cpp" -lz \
    -o "$sanitizer_dir/game_package_host_sanitized"
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    python3 "$script_dir/probe/test_game_package.py" "$sanitizer_dir/game_package_host_sanitized"

if [ "$(uname -s)" = Darwin ]; then
    if [ -z "$build_dir" ]; then
        build_dir=$(mktemp -d "${TMPDIR:-/tmp}/rx-probe-xcode-preflight.XXXXXX")
    else
        if [ -e "$build_dir" ] || [ -L "$build_dir" ]; then
            if [ ! -d "$build_dir" ]; then
                echo "preflight-rxprobe: Xcode preflight path is not a directory: $build_dir" >&2
                exit 1
            fi
            shopt -s nullglob dotglob
            existing_items=("$build_dir"/*)
            shopt -u nullglob dotglob
            if [ "${#existing_items[@]}" -ne 0 ]; then
                echo "preflight-rxprobe: refusing non-empty Xcode preflight directory: $build_dir" >&2
                exit 1
            fi
        else
            mkdir -p "$build_dir"
        fi
    fi
    configure_log="$build_dir/rxprobe-preflight-cmake.log"
    if ! cmake -S "$script_dir/probe" -B "$build_dir" -G Xcode \
        -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=iphoneos \
        -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=18.0 \
        -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO -DRX_LLVM_IOS_PREFIX= \
        >"$configure_log" 2>&1; then
        echo "preflight-rxprobe: base iOS Xcode project configuration failed; see $configure_log" >&2
        tail -80 "$configure_log" >&2
        exit 1
    fi
    python3 "$script_dir/probe/preflight.py" --root "$repo_root" --build-dir "$build_dir" || exit 1
    bash "$script_dir/probe/preflight-objcxx.sh" "$build_dir"
    settings_log="$build_dir/rxprobe-preflight-target-settings.log"
    if ! xcodebuild -project "$build_dir/RxProbe.xcodeproj" -scheme RxProbe -configuration Release \
        -sdk iphoneos -destination 'generic/platform=iOS' \
        CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY= \
        -showBuildSettings >"$settings_log" 2>&1; then
        echo "preflight-rxprobe: target-scoped Xcode settings query failed; see $settings_log" >&2
        tail -80 "$settings_log" >&2
        exit 1
    fi
    reference_settings="$build_dir/rxreference-preflight-target-settings.log"
    if ! xcodebuild -project "$build_dir/RxProbe.xcodeproj" -target RxReference -configuration Release \
        -sdk iphoneos -destination 'generic/platform=iOS' \
        CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY= \
        -showBuildSettings >"$reference_settings" 2>&1; then
        echo "preflight-rxprobe: RxReference settings query failed; see $reference_settings" >&2
        tail -80 "$reference_settings" >&2
        exit 1
    fi
    cat "$settings_log" "$reference_settings" >"$build_dir/rxprobe-preflight-all-settings.log"
    sdk_version=$(xcrun --sdk iphoneos --show-sdk-version)
    python3 "$script_dir/probe/preflight.py" --root "$repo_root" --build-dir "$build_dir" \
        --build-settings "$build_dir/rxprobe-preflight-all-settings.log" \
        --xcode-project "$build_dir/RxProbe.xcodeproj/project.pbxproj" --sdk-version "$sdk_version"
    printf 'RxProbe base iOS/Xcode settings validated for iPhoneOS SDK %s; no iOS compilation was run. Logs: %s\n' \
        "$sdk_version" "$build_dir"
else
    printf 'RxProbe Linux host checks passed; Apple SDK, generated Xcode settings and iOS linking remain unvalidated.\n'
fi
if [ -n "$stamp_path" ]; then
    python3 "$script_dir/probe/preflight.py" --root "$repo_root" --write-host-preflight-stamp "$stamp_path"
    python3 "$script_dir/probe/preflight.py" --root "$repo_root" --verify-host-preflight-stamp "$stamp_path"
fi
