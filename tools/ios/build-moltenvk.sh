#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -ne 2 ]; then
    echo "usage: $0 <output-directory> <work-directory>" >&2
    exit 2
fi

out=$(mkdir -p "$1" && cd "$1" && pwd)
work=$(mkdir -p "$2" && cd "$2" && pwd)
revision=b93bdef3e3a218a2a670c9a25f65682967ebdc85
mesh_outputs=$(cd "$(dirname "$0")" && pwd)/localize_mesh_outputs.py
loop_values=$(cd "$(dirname "$0")" && pwd)/keep_loop_values.py
shader_cache=$(cd "$(dirname "$0")" && pwd)/trim_shader_cache.py
pass_order=$(cd "$(dirname "$0")" && pwd)/order_passes.py
tessellation=$(cd "$(dirname "$0")" && pwd)/size_tessellation_buffers.py
precise_math=$(cd "$(dirname "$0")" && pwd)/inline_precise_math.py
cross_revision=6c09849fe88c48eaed08413aa022aaa136a3a057
cross_fixes_from=aa217aeb6c9f0ace7a0ab233b28807edf45eb165
cross_fixes_to=3220300a3da593cf46e45cecdee526b6d974e1d1
cross_corrections=(
    090bb6b7d6fad49f04327d4b54c16ad5c697a345
    5c372ffb4346af8d254f19489379f1b4d4d64fd5
    57e4efcc84112abcd426dc5ec248b5339bee04f2
    8cf33388af1979da1328cd91d4d87e40ef94041f
    5cd99a5697bca1bba04c7b87254b8421d8b6140d
    0188ab26da5ded98c799dc8c0d246259c1e6e9a2
    48cef239211880ab2ed011c544ce1619ad79b6fb
)
library="$out/libMoltenVK.dylib"
marker="$out/moltenvk.key"
log="$work/build.log"

key=$( { xcodebuild -version; xcrun --sdk iphoneos --show-sdk-version; cat "$0" "$mesh_outputs" "$loop_values" "$shader_cache" "$pass_order" "$tessellation" "$precise_math"; } | shasum -a 256 | awk '{ print $1 }')
if [ -f "$library" ] && [ -f "$marker" ] && [ "$(cat "$marker")" = "$key" ]; then
    echo "MoltenVK is up to date: $library" >&2
    printf '%s\n' "$library"
    exit 0
fi

fetch() {
    git -C "$1" cat-file -e "$2^{commit}" 2>/dev/null || git -C "$1" fetch -q --depth 1 origin "$2"
}

checkout() {
    if [ ! -d "$1/.git" ]; then
        rm -rf "$1"
        git init -q "$1"
        git -C "$1" remote add origin "$2"
    fi
    fetch "$1" "$3"
    git -C "$1" checkout -q --force --detach "$3"
    git -C "$1" clean -fdq
}

rm -f "$marker"
: > "$log"
checkout "$work/SPIRV-Cross" https://github.com/KhronosGroup/SPIRV-Cross.git "$cross_revision"
fetch "$work/SPIRV-Cross" "$cross_fixes_from"
fetch "$work/SPIRV-Cross" "$cross_fixes_to"
git -C "$work/SPIRV-Cross" diff "$cross_fixes_from" "$cross_fixes_to" -- '*.cpp' '*.hpp' > "$work/cross-fixes.patch"
git -C "$work/SPIRV-Cross" apply --3way --whitespace=nowarn "$work/cross-fixes.patch"
for correction in "${cross_corrections[@]}"; do
    git -C "$work/SPIRV-Cross" cat-file -e "$correction^^{commit}" 2>/dev/null || git -C "$work/SPIRV-Cross" fetch -q --depth 2 origin "$correction"
    git -C "$work/SPIRV-Cross" diff "$correction^" "$correction" -- 'spirv_*.cpp' 'spirv_*.hpp' > "$work/cross-correction.patch"
    git -C "$work/SPIRV-Cross" apply --3way --whitespace=nowarn "$work/cross-correction.patch"
done
python3 "$mesh_outputs" "$work/SPIRV-Cross"
python3 "$loop_values" "$work/SPIRV-Cross"
checkout "$work/MoltenVK" https://github.com/KhronosGroup/MoltenVK.git "$revision"
python3 "$shader_cache" "$work/MoltenVK"
python3 "$pass_order" "$work/MoltenVK"
python3 "$tessellation" "$work/MoltenVK"
python3 "$precise_math" "$work/SPIRV-Cross" "$work/MoltenVK"
python3 - "$work/MoltenVK/MoltenVK/MoltenVK/GPUObjects/MVKDevice.mm" <<'PYTHON'
import pathlib
import sys

path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
split = "(lim.maxComputeSharedMemorySize - sizeof(uint32_t[2]) - meshPrims * sizeof(uint32_t[4])) / 2;"
if text.count(split) != 1:
    sys.exit(f"{path} no longer splits the mesh memory as expected")
path.write_text(text.replace(split, "lim.maxComputeSharedMemorySize - sizeof(uint32_t[2]);"), encoding="utf-8")
PYTHON
[ "$(cat "$work/MoltenVK/ExternalRevisions/SPIRV-Cross_repo_revision")" = "$cross_revision" ] || { echo "MoltenVK $revision names another SPIRV-Cross revision" >&2; exit 1; }

echo "Building MoltenVK; its log is $log" >&2
rm -rf "$work/MoltenVK/Package"
if ! (cd "$work/MoltenVK" && env -u CC -u CXX -u CPP -u LD ./fetchDependencies --ios --spirv-cross-root "$work/SPIRV-Cross" && env -u CC -u CXX -u CPP -u LD make ios) >> "$log" 2>&1; then
    grep -nE "error:|fatal|FAILED" "$log" | head -40 >&2 || true
    tail -40 "$log" >&2
    echo "MoltenVK did not build; the full log is $log" >&2
    exit 1
fi

built=$(find "$work/MoltenVK/Package" -name libMoltenVK.dylib -path '*iOS*' ! -path '*imulator*' -type f | head -n 1)
if [ -z "$built" ]; then
    built=$(find "$work/MoltenVK/Package" -path '*dynamic*' -path '*ios-arm64/MoltenVK.framework/MoltenVK' -type f | head -n 1)
fi
[ -n "$built" ] || { echo "MoltenVK was built, but no device library was found under $work/MoltenVK/Package" >&2; exit 1; }
[ "$(lipo -archs "$built")" = arm64 ] || { echo "$built is not an arm64 library: $(lipo -archs "$built")" >&2; exit 1; }
vtool -show-build "$built" | grep -Eq 'platform (IOS|2)$' || { echo "$built is not an iOS device library" >&2; exit 1; }
for name in VK_EXT_mesh_shader vkCmdDrawMeshTasksEXT RX_LIST_GPU_BUFFERS "#pragma metal fp contract(off)" "gl_LocalInvocationIndex + (gl_LocalInvocationIndex & "; do
    LC_ALL=C grep -aqF "$name" "$built" || { echo "$built has no $name" >&2; exit 1; }
done
cp "$built" "$library.new"
mv "$library.new" "$library"
printf '%s\n' "$key" > "$marker"
printf '%s\n' "$library"
