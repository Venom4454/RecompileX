#!/usr/bin/env bash
set -euo pipefail

app=${1:?usage: package-rx-probe-app.sh <RxProbe.app> <output.ipa> <app-provenance.json> [build-directory]}
ipa_path=${2:?usage: package-rx-probe-app.sh <RxProbe.app> <output.ipa> <app-provenance.json> [build-directory]}
build_metadata=${3:?compiled-app provenance metadata is required}
build_dir=${4:-$(dirname -- "$app")}
script_dir=$(cd -- "$(dirname -- "$0")" && pwd)

case "$app" in
    /*) ;;
    *) app="$(pwd)/$app" ;;
esac
case "$ipa_path" in
    /*) ;;
    *) ipa_path="$(pwd)/$ipa_path" ;;
esac
case "$build_dir" in
    /*) ;;
    *) build_dir="$(pwd)/$build_dir" ;;
esac
case "$build_metadata" in
    /*) ;;
    *) build_metadata="$(pwd)/$build_metadata" ;;
esac
case "$ipa_path" in
    *.ipa) ;;
    *) echo "RxProbe output path must end with .ipa: $ipa_path" >&2; exit 2 ;;
esac

if [ ! -d "$app" ] || [ -L "$app" ]; then
    echo "RxProbe package input is not an application directory: $app" >&2
    exit 1
fi
for tool in zip unzip; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "required RxProbe packaging tool is missing: $tool" >&2
        exit 1
    fi
done
if command -v ditto >/dev/null 2>&1; then
    app_copy_tool=ditto
elif command -v cp >/dev/null 2>&1; then
    app_copy_tool=cp
else
    echo "required RxProbe application-copy tool is missing: ditto or cp" >&2
    exit 1
fi

zip_path="${ipa_path%.ipa}.zip"
manifest_path="${ipa_path%.ipa}-manifest.json"
output_dir=$(dirname -- "$ipa_path")
mkdir -p "$output_dir" "$build_dir"
for output in "$ipa_path" "$zip_path" "$manifest_path"; do
    if [ -e "$output" ] || [ -L "$output" ]; then
        echo "refusing to replace an existing RxProbe output: $output" >&2
        exit 1
    fi
done

candidate_dir=$(mktemp -d "$build_dir/unvalidated-candidate.XXXXXX")
promoted_ipa=0
promoted_zip=0
promoted_manifest=0
validated=0
finish() {
    status=$?
    if [ "$status" -eq 0 ] && [ "$validated" -eq 1 ]; then
        rm -rf "$candidate_dir"
    else
        if [ "$promoted_manifest" -eq 1 ]; then rm -f "$manifest_path"; fi
        if [ "$promoted_zip" -eq 1 ]; then rm -f "$zip_path"; fi
        if [ "$promoted_ipa" -eq 1 ]; then rm -f "$ipa_path"; fi
        printf 'Unvalidated package candidates and stage logs retained at: %s\n' "$candidate_dir" >&2
    fi
}
trap finish EXIT

ipa_name=$(basename -- "$ipa_path")
candidate_ipa="$candidate_dir/$ipa_name"
candidate_zip="${candidate_ipa%.ipa}.zip"
candidate_manifest="${candidate_ipa%.ipa}-manifest.json"
mkdir -p "$candidate_dir/Payload"

if ! provenance_fields=$(python3 "$script_dir/probe/app_provenance.py" \
    --verify --app "$app" --metadata "$build_metadata" --print-fields \
    2>"$candidate_dir/provenance.log"); then
    echo "RxProbe compiled-app provenance verification failed; see $candidate_dir/provenance.log" >&2
    exit 1
fi
IFS=$'\t' read -r source_revision xcode_version xcode_build sdk_version <<< "$provenance_fields"

if [ "$app_copy_tool" = ditto ]; then
    if ! ditto "$app" "$candidate_dir/Payload/RxProbe.app" >"$candidate_dir/package.log" 2>&1; then
        echo "RxProbe packaging stage failed while copying the built application; see $candidate_dir/package.log" >&2
        exit 1
    fi
else
    if ! cp -Rp "$app" "$candidate_dir/Payload/RxProbe.app" >"$candidate_dir/package.log" 2>&1; then
        echo "RxProbe packaging stage failed while copying the built application; see $candidate_dir/package.log" >&2
        exit 1
    fi
fi
if ! (cd -- "$candidate_dir" && zip -qry "$candidate_ipa" Payload) >>"$candidate_dir/package.log" 2>&1; then
    echo "RxProbe packaging stage failed while creating the IPA; see $candidate_dir/package.log" >&2
    exit 1
fi
if ! unzip -t "$candidate_ipa" >>"$candidate_dir/package.log" 2>&1; then
    echo "RxProbe IPA archive integrity stage failed; see $candidate_dir/package.log" >&2
    exit 1
fi
if ! bash "$script_dir/package-unsigned-ipa.sh" "$candidate_ipa" "$candidate_zip" >>"$candidate_dir/package.log" 2>&1; then
    echo "RxProbe LiveContainer ZIP packaging stage failed; see $candidate_dir/package.log" >&2
    exit 1
fi
if ! python3 "$script_dir/probe/verify_artifacts.py" \
    --app "$app" --ipa "$candidate_ipa" --zip "$candidate_zip" \
    --source-revision "$source_revision" \
    --xcode-version "$xcode_version" --xcode-build "$xcode_build" \
    --sdk-version "$sdk_version" --output "$candidate_manifest" \
    >"$candidate_dir/verification.log" 2>&1; then
    echo "RxProbe artifact verification failed; see $candidate_dir/verification.log" >&2
    exit 1
fi

if ! mv "$candidate_ipa" "$ipa_path"; then
    echo "RxProbe publication stage failed while moving the verified IPA" >&2
    exit 1
fi
promoted_ipa=1
if ! mv "$candidate_zip" "$zip_path"; then
    echo "RxProbe publication stage failed while moving the verified LiveContainer ZIP" >&2
    exit 1
fi
promoted_zip=1
if ! mv "$candidate_manifest" "$manifest_path"; then
    echo "RxProbe publication stage failed while moving the verified provenance manifest" >&2
    exit 1
fi
promoted_manifest=1
validated=1
printf 'Verified RxProbe deliverables: %s %s %s\n' "$ipa_path" "$zip_path" "$manifest_path"
