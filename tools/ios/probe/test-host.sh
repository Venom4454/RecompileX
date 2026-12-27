#!/usr/bin/env bash
set -euo pipefail

script_dir=$(cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(cd -- "$script_dir/../../.." && pwd)
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/rx-probe-tests.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT
case "$(uname -s)" in
    Darwin)
        cxx=${RXPROBE_HOST_CXX:-$(xcrun --find clang++)}
        SDKROOT=${SDKROOT:-$(xcrun --sdk macosx --show-sdk-path)}
        export SDKROOT
        ;;
    *) cxx=${RXPROBE_HOST_CXX:-${CXX:-g++}} ;;
esac
if ! command -v "$cxx" >/dev/null 2>&1; then
    echo "RxProbe host C++ compiler is unavailable: $cxx" >&2
    exit 1
fi
printf 'RxProbe portable tests use: %s\n' "$cxx"
common=( -std=c++20 -Wall -Wextra -Werror -O2 )
strict=( -std=c++20 -Wall -Wextra -Wconversion -Wsign-conversion -Werror -fsyntax-only )
includes=( -I"$repo_root/core/relinker/domain/include" -I"$repo_root/core/relinker/elfpatcher/include" )
signature="$repo_root/core/relinker/elfpatcher/src/macos/MacOsCodeSignature.cpp"
probe_sources=( "$script_dir/Probe.cpp" "$script_dir/Signature.cpp" "$script_dir/IpaArchive.cpp" "$script_dir/GamePackage.cpp" "$script_dir/LinkInputs.cpp" "$script_dir/PkgInspector.cpp" "$script_dir/PlaintextExtractionSelfTest.cpp" "$signature" )

for shell_script in \
    "$repo_root/tools/ios/build-rx-probe.sh" \
    "$repo_root/tools/ios/build-local.sh" \
    "$repo_root/tools/ios/install-local-build-launcher.sh" \
    "$repo_root/tools/ios/preflight-rxprobe.sh" \
    "$repo_root/tools/ios/build-llvm-ios.sh" \
    "$repo_root/tools/ios/fetch-llvm-source.sh" \
    "$script_dir/build-directory.sh" \
    "$script_dir/preflight-objcxx.sh" \
    "$repo_root/tools/ios/package-rx-probe-app.sh" \
    "$repo_root/tools/ios/package-unsigned-ipa.sh" \
    "$repo_root/tools/ios/probe/test-host.sh" \
    "$repo_root/tools/ios/verify-codemagic-build-context.sh" \
    "$repo_root/tools/ios/prepare-hosted-runner.sh"; do
    bash -n "$shell_script"
done
python3 -m py_compile "$script_dir/app_provenance.py" "$script_dir/preflight.py" "$script_dir/test_preflight.py" "$script_dir/recovery_archive.py" "$script_dir/test_recovery_archive.py" "$script_dir/test_build_directory.py" "$script_dir/local_build.py" "$script_dir/test_local_build.py" "$script_dir/verify_artifacts.py" "$script_dir/test_verify_artifacts.py" "$script_dir/test_package_rx_probe_app.py" "$script_dir/test_app_provenance.py" "$script_dir/test_probe.py" "$script_dir/test_ipa_archive.py" "$script_dir/test_game_package.py" "$script_dir/test_link_inputs.py" "$script_dir/test_pkg_inspector.py" "$script_dir/create-synthetic-cnt-fixture.py" "$repo_root/tools/ios/convert/test_self_unwrap.py" "$repo_root/core/recompiler/tests/CompilerScalability.py" "$repo_root/core/recompiler/tests/TranslationStreaming.py" "$repo_root/core/recompiler/tests/GuestImageStreaming.py"
python3 "$script_dir/preflight.py" --root "$repo_root"
python3 "$script_dir/test_local_build.py"
python3 "$script_dir/test_build_directory.py"
python3 "$script_dir/test_preflight.py"
python3 "$script_dir/test_verify_artifacts.py"
python3 "$script_dir/test_app_provenance.py"
python3 "$script_dir/test_recovery_archive.py"
python3 "$script_dir/test_package_rx_probe_app.py"

"$cxx" "${strict[@]}" "$script_dir/IpaArchive.cpp"
"$cxx" "${strict[@]}" "$script_dir/GamePackage.cpp"
"$cxx" "${strict[@]}" "$script_dir/LinkInputs.cpp"
"$cxx" "${strict[@]}" "$script_dir/LinkInputsHost.cpp"
"$cxx" "${strict[@]}" "$script_dir/PkgInspector.cpp"
"$cxx" "${strict[@]}" "$script_dir/PlaintextExtractionSelfTest.cpp"
"$cxx" "${strict[@]}" "$repo_root/tools/ios/convert/SelfUnwrap.cpp"
"$cxx" "${strict[@]}" "$repo_root/tools/ios/convert/ConversionJournal.cpp"
"$cxx" "${strict[@]}" "$repo_root/tools/ios/convert/LinkedGameRecovery.cpp"
"$cxx" "${strict[@]}" "${includes[@]}" "$script_dir/Probe.cpp"
"$cxx" "${strict[@]}" -I"$repo_root/core/recompiler/src" "$repo_root/core/recompiler/src/GuestImage.cpp"
"$cxx" "${strict[@]}" "$repo_root/core/recompiler/tests/CheckedSize.cpp"
"$cxx" "${strict[@]}" "$repo_root/core/recompiler/player/tests/TaskMemoryMetrics.cpp"
"$cxx" "${strict[@]}" "$repo_root/core/recompiler/player/tests/ThreadUse.cpp"
"$cxx" "${strict[@]}" -I"$repo_root/tools/ios/toolchain" "$repo_root/tools/ios/toolchain/tests/CompileSourcePathTests.cpp"

"$cxx" "${common[@]}" "$repo_root/core/recompiler/tests/CheckedSize.cpp" -o "$build_dir/checked_size_tests"
"$build_dir/checked_size_tests"

"$cxx" "${common[@]}" "$repo_root/core/recompiler/player/tests/TaskMemoryMetrics.cpp" -o "$build_dir/task_memory_metrics_tests"
"$build_dir/task_memory_metrics_tests"

"$cxx" "${common[@]}" "$repo_root/core/recompiler/player/tests/ThreadUse.cpp" -o "$build_dir/thread_use_tests"
"$build_dir/thread_use_tests"

"$cxx" "${common[@]}" -I"$repo_root/tools/ios/toolchain" "$repo_root/tools/ios/toolchain/tests/CompileSourcePathTests.cpp" -o "$build_dir/compile_source_path_tests"
"$build_dir/compile_source_path_tests"

"$cxx" "${strict[@]}" -I"$repo_root/core/recompiler/src" "$repo_root/core/recompiler/tests/TranslationPartitionTests.cpp"
"$cxx" "${common[@]}" -I"$repo_root/core/recompiler/src" "$repo_root/core/recompiler/tests/TranslationPartitionTests.cpp" -o "$build_dir/translation_partition_tests"
"$build_dir/translation_partition_tests"
"$cxx" "${strict[@]}" "$repo_root/tools/ios/convert/tests/CompilationPolicyTests.cpp"
"$cxx" "${common[@]}" "$repo_root/tools/ios/convert/tests/CompilationPolicyTests.cpp" -o "$build_dir/compilation_policy_tests"
"$build_dir/compilation_policy_tests"
"$cxx" "${strict[@]}" "$repo_root/tools/ios/convert/tests/NativeObjectTests.cpp"
"$cxx" "${common[@]}" "$repo_root/tools/ios/convert/tests/NativeObjectTests.cpp" -o "$build_dir/native_object_tests"
"$build_dir/native_object_tests" "$build_dir/native-object-fixtures"
"$cxx" "${strict[@]}" "$repo_root/tools/ios/convert/tests/CompilationCacheTests.cpp"
"$cxx" "${common[@]}" "$repo_root/tools/ios/convert/tests/CompilationCacheTests.cpp" -o "$build_dir/compilation_cache_tests"
"$build_dir/compilation_cache_tests" "$build_dir/compilation-cache-fixtures"

"$cxx" "${common[@]}" "$repo_root/tools/ios/convert/ConversionJournal.cpp" \
    "$repo_root/tools/ios/convert/tests/ConversionJournalTests.cpp" -pthread -o "$build_dir/conversion_journal_tests"
"$build_dir/conversion_journal_tests"

"$cxx" "${common[@]}" -I"$repo_root/core/recompiler/src" \
    "$repo_root/core/recompiler/src/GuestImage.cpp" "$repo_root/core/recompiler/tests/GuestImageHost.cpp" \
    -o "$build_dir/guest_image_host"
python3 "$repo_root/core/recompiler/tests/GuestImageStreaming.py" "$build_dir/guest_image_host"

"$cxx" "${common[@]}" "${includes[@]}" "$script_dir/IpaArchiveTests.cpp" "${probe_sources[@]}" -lz -o "$build_dir/ipa_archive_tests"
"$build_dir/ipa_archive_tests"

"$cxx" "${common[@]}" "$script_dir/IpaArchive.cpp" "$script_dir/IpaArchiveHost.cpp" -lz -o "$build_dir/ipa_archive_host"
python3 "$script_dir/test_ipa_archive.py" "$build_dir/ipa_archive_host"

"$cxx" "${common[@]}" "$script_dir/IpaArchive.cpp" "$script_dir/GamePackage.cpp" \
    "$repo_root/tools/ios/convert/LinkedGameRecovery.cpp" "$script_dir/GamePackageHost.cpp" -lz -o "$build_dir/game_package_host"
python3 "$script_dir/test_game_package.py" "$build_dir/game_package_host"

"$cxx" "${common[@]}" "$script_dir/IpaArchive.cpp" "$script_dir/GamePackage.cpp" "$script_dir/LinkInputs.cpp" "$script_dir/LinkInputsHost.cpp" -lz -o "$build_dir/link_inputs_host"
python3 "$script_dir/test_link_inputs.py" "$build_dir/link_inputs_host"

"$cxx" "${common[@]}" "${includes[@]}" "$script_dir/IpaArchive.cpp" "$script_dir/GamePackage.cpp" "$script_dir/PkgInspector.cpp" "$script_dir/PlaintextExtractionSelfTest.cpp" "$script_dir/PkgInspectorHost.cpp" -lz -o "$build_dir/pkg_inspector_host"
python3 "$script_dir/test_pkg_inspector.py" "$build_dir/pkg_inspector_host"

"$cxx" "${common[@]}" "$repo_root/tools/ios/convert/SelfUnwrap.cpp" "$repo_root/tools/ios/convert/SelfUnwrapHost.cpp" -o "$build_dir/unwrap_self_host"
python3 "$repo_root/tools/ios/convert/test_self_unwrap.py" "$build_dir/unwrap_self_host"

"$cxx" "${common[@]}" "${includes[@]}" "$script_dir/Host.cpp" "${probe_sources[@]}" -lz -o "$build_dir/probe_host"
python3 "$script_dir/test_probe.py" "$build_dir/probe_host"
