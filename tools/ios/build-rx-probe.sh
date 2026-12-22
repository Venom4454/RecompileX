#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(cd -- "$script_dir/../.." && pwd)
build_dir=${RXPROBE_BUILD_DIR:-"$repo_root/build-rx-probe"}
case "$build_dir" in
    /*) ;;
    *) build_dir="$(pwd)/$build_dir" ;;
esac
target_arch=${IOS_TARGET_ARCH:-arm64}
deployment_target=${IOS_DEPLOYMENT_TARGET:-18.0}
host_arch=$(uname -m)

case "$host_arch" in
    arm64|aarch64|x86_64|amd64) ;;
    *) echo "unsupported macOS host architecture: $host_arch" >&2; exit 1 ;;
esac

if [ "$target_arch" != arm64 ] || [ "$deployment_target" != 18.0 ]; then
    echo "RxProbe requires the fixed iOS arm64, deployment target 18.0" >&2
    exit 1
fi

for tool in cmake xcodebuild xcode-select xcrun python3 git zip unzip ditto awk tee grep; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "required build tool is missing: $tool" >&2
        exit 1
    fi
done
if [ ! -x /usr/libexec/PlistBuddy ]; then
    echo "required Apple bundle metadata tool is missing: /usr/libexec/PlistBuddy" >&2
    exit 1
fi

developer_dir=${DEVELOPER_DIR:-$(xcode-select -p)}
if [ ! -d "$developer_dir/Platforms/iPhoneOS.platform" ]; then
    echo "selected Xcode has no iPhoneOS platform: $developer_dir" >&2
    exit 1
fi
export DEVELOPER_DIR="$developer_dir"

for shell_script in \
    "$script_dir/build-rx-probe.sh" \
    "$script_dir/build-local.sh" \
    "$script_dir/install-local-build-launcher.sh" \
    "$script_dir/probe/build-directory.sh" \
    "$script_dir/package-rx-probe-app.sh" \
    "$script_dir/package-unsigned-ipa.sh" \
    "$script_dir/probe/test-host.sh" \
    "$script_dir/probe/preflight-objcxx.sh" \
    "$script_dir/preflight-rxprobe.sh" \
    "$script_dir/build-llvm-ios.sh" \
    "$script_dir/fetch-llvm-source.sh" \
    "$script_dir/verify-codemagic-build-context.sh" \
    "$script_dir/prepare-hosted-runner.sh"; do
    bash -n "$shell_script"
done

host_cxx=${RXPROBE_HOST_CXX:-$(xcrun --find clang++)}
if ! command -v "$host_cxx" >/dev/null 2>&1; then
    echo "Xcode host C++ compiler is unavailable: $host_cxx" >&2
    exit 1
fi
printf 'RxProbe portable test compiler: %s\n' "$host_cxx"
if [ -n "$(git -C "$repo_root" status --porcelain --untracked-files=all)" ]; then
    echo "RxProbe build requires a clean source checkout so provenance identifies the compiled source" >&2
    exit 1
fi
source_revision=$(git -C "$repo_root" rev-parse --verify 'HEAD^{commit}')
if [ -n "${RXPROBE_HOST_PREFLIGHT_STAMP:-}" ]; then
    if ! python3 "$script_dir/probe/preflight.py" --root "$repo_root" \
        --verify-host-preflight-stamp "$RXPROBE_HOST_PREFLIGHT_STAMP"; then
        echo "RxProbe build cannot reuse the earlier host preflight; rerun tools/ios/preflight-rxprobe.sh" >&2
        exit 1
    fi
    echo "RxProbe build reuses clean source-bound host preflight for $source_revision"
else
    RXPROBE_HOST_CXX="$host_cxx" bash "$script_dir/probe/test-host.sh"
fi
python3 "$script_dir/probe/preflight.py" --root "$repo_root"
if [ -e "$build_dir/Release-iphoneos/RxProbe.app" ] || [ -e "$build_dir/rxprobe-app-provenance.json" ] ||
   [ -e "$build_dir/RxProbe-compiled-recovery-not-installable.tar.gz" ]; then
    echo "RxProbe build directory already contains a compiled app or provenance. Repackage it with package-rx-probe-app.sh, or choose a fresh RXPROBE_BUILD_DIR." >&2
    exit 1
fi

ipa_path=${1:-"$repo_root/RxProbe-unsigned.ipa"}
case "$ipa_path" in
    /*) ;;
    *) ipa_path="$(pwd)/$ipa_path" ;;
esac
case "$ipa_path" in
    *.ipa) ;;
    *) echo "RxProbe output path must end with .ipa: $ipa_path" >&2; exit 1 ;;
esac
zip_path="${ipa_path%.ipa}.zip"
manifest_path="${ipa_path%.ipa}-manifest.json"
mkdir -p "$(dirname -- "$ipa_path")"
for output in "$ipa_path" "$zip_path" "$manifest_path"; do
    if [ -e "$output" ] || [ -L "$output" ]; then
        echo "refusing to replace an existing RxProbe output: $output" >&2
        exit 1
    fi
done

printf 'Build host architecture: %s\n' "$host_arch"
printf 'iOS target architecture: %s\n' "$target_arch"
printf 'iOS deployment target: %s\n' "$deployment_target"
printf 'Xcode developer directory: %s\n' "$DEVELOPER_DIR"
xcode_version_output=$(xcodebuild -version)
printf '%s\n' "$xcode_version_output"
xcode_version=$(awk 'NR == 1 { print $2 }' <<<"$xcode_version_output")
xcode_build=$(awk '$1 == "Build" && $2 == "version" { print $3; exit }' <<<"$xcode_version_output")
sdk_version=$(xcrun --sdk iphoneos --show-sdk-version)
printf 'iPhoneOS SDK: %s\n' "$sdk_version"

source "$script_dir/probe/build-directory.sh"
prepare_rxprobe_build_directory "$build_dir"
configure_log="$build_dir/rxprobe-cmake-configure.log"
cmake -S "$repo_root/tools/ios/probe" -B "$build_dir" -G Xcode \
    -DCMAKE_SYSTEM_NAME=iOS \
    -DCMAKE_OSX_SYSROOT=iphoneos \
    -DCMAKE_OSX_ARCHITECTURES="$target_arch" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$deployment_target" \
    -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO \
    -DRX_LLVM_IOS_PREFIX="${RX_LLVM_IOS_PREFIX:-}" 2>&1 | tee "$configure_log"

python3 "$script_dir/probe/preflight.py" --root "$repo_root" --build-dir "$build_dir"

app_settings_log="$build_dir/rxprobe-target-settings.log"
reference_settings_log="$build_dir/rxreference-target-settings.log"
settings_log="$build_dir/rxprobe-build-settings.log"
if ! xcodebuild -project "$build_dir/RxProbe.xcodeproj" \
    -scheme RxProbe -configuration Release \
    -sdk iphoneos -destination 'generic/platform=iOS' \
    CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY= \
    -showBuildSettings >"$app_settings_log" 2>&1; then
    echo "RxProbe target-scoped Xcode settings stage failed; see $app_settings_log" >&2
    cat "$app_settings_log" >&2
    exit 1
fi
if ! xcodebuild -project "$build_dir/RxProbe.xcodeproj" \
    -target RxReference -configuration Release \
    -sdk iphoneos -destination 'generic/platform=iOS' \
    CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY= \
    -showBuildSettings >"$reference_settings_log" 2>&1; then
    echo "RxReference target-scoped Xcode settings stage failed; see $reference_settings_log" >&2
    cat "$reference_settings_log" >&2
    exit 1
fi
cat "$app_settings_log" "$reference_settings_log" >"$settings_log"
python3 "$script_dir/probe/preflight.py" --root "$repo_root" --build-dir "$build_dir" \
    --build-settings "$settings_log" \
    --xcode-project "$build_dir/RxProbe.xcodeproj/project.pbxproj" \
    --sdk-version "$sdk_version"

build_log="$build_dir/rxprobe-xcodebuild.log"
set +e
xcodebuild -project "$build_dir/RxProbe.xcodeproj" \
    -scheme RxProbe -configuration Release \
    -sdk iphoneos -destination 'generic/platform=iOS' \
    CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY= \
    build 2>&1 | tee "$build_log"
build_statuses=("${PIPESTATUS[@]}")
set -e
build_status=${build_statuses[0]}
log_status=${build_statuses[1]}

python3 "$script_dir/probe/preflight.py" --root "$repo_root" --build-dir "$build_dir" --build-settings "$settings_log" --build-log "$build_log" || exit 1
if [ "$log_status" -ne 0 ]; then
    echo "RxProbe build log could not be retained at $build_log" >&2
    exit 1
fi
if [ "$build_status" -ne 0 ]; then
    exit "$build_status"
fi

app="$build_dir/Release-iphoneos/RxProbe.app"
if [ ! -f "$app/Info.plist" ] || [ ! -x "$app/RxProbe" ]; then
    echo "RxProbe compiled app validation failed: Info.plist or executable is missing from $app" >&2
    exit 1
fi
if [ -e "$app/_CodeSignature" ] || [ -e "$app/embedded.mobileprovision" ]; then
    echo "RxProbe compiled app validation failed: app has signing or provisioning material" >&2
    exit 1
fi
if ! xcrun lipo "$app/RxProbe" -verify_arch arm64; then
    echo "RxProbe compiled app validation failed: executable is not ARM64" >&2
    exit 1
fi
reference="$app/Frameworks/RxReference.framework/RxReference"
if [ ! -f "$reference" ] || ! xcrun lipo "$reference" -verify_arch arm64; then
    echo "RxReference framework validation failed: ARM64 framework executable is missing" >&2
    exit 1
fi
if ! xcrun nm -gUj "$reference" | grep -Fx _rx_probe_reference; then
    echo "RxReference framework validation failed: required native probe export is missing" >&2
    exit 1
fi
if ! /usr/libexec/PlistBuddy -c 'Print :UIApplicationSceneManifest' "$app/Info.plist" >/dev/null ||
   ! /usr/libexec/PlistBuddy -c 'Print :CFBundleExecutable' "$app/Info.plist" | grep -Fx RxProbe >/dev/null; then
    echo "RxProbe compiled app metadata validation failed" >&2
    exit 1
fi

if [ "$(git -C "$repo_root" rev-parse --verify 'HEAD^{commit}')" != "$source_revision" ] ||
   [ -n "$(git -C "$repo_root" status --porcelain --untracked-files=all)" ]; then
    echo "RxProbe source changed during the build; refusing to create compiled-app provenance" >&2
    exit 1
fi
provenance_path="$build_dir/rxprobe-app-provenance.json"
if ! python3 "$script_dir/probe/app_provenance.py" \
    --record --app "$app" --source-revision "$source_revision" \
    --xcode-version "$xcode_version" --xcode-build "$xcode_build" \
    --sdk-version "$sdk_version" --metadata "$provenance_path"; then
    echo "RxProbe compiled-app provenance recording failed; the .app and build logs are retained" >&2
    exit 1
fi
recovery_archive="$build_dir/RxProbe-compiled-recovery-not-installable.tar.gz"
if ! python3 "$script_dir/probe/recovery_archive.py" \
    --create --app "$app" --metadata "$provenance_path" --archive "$recovery_archive"; then
    echo "RxProbe compiled-app recovery archive creation failed; the .app, provenance and build logs are retained" >&2
    exit 1
fi
bash "$script_dir/package-rx-probe-app.sh" \
    "$app" "$ipa_path" "$provenance_path" "$build_dir"
