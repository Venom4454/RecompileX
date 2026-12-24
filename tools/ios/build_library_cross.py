#!/usr/bin/env python3
import argparse
import hashlib
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from macho_inspect import inspect

ROOT = Path(__file__).resolve().parents[2]
FRAMEWORKS = "Payload/RxPlayer.app/Frameworks/"
SITE = """#ifndef _LIBCPP___CONFIG_SITE
#define _LIBCPP___CONFIG_SITE
#define _LIBCPP_ABI_VERSION 1
#define _LIBCPP_ABI_NAMESPACE __1
#define _LIBCPP_HAS_NO_VENDOR_AVAILABILITY_ANNOTATIONS
#define _LIBCPP_PSTL_CPU_BACKEND_THREAD
#define _LIBCPP_HARDENING_MODE_DEFAULT 2
#define _LIBCPP_HAS_NO_TIME_ZONE_DATABASE
#endif
"""
GUEST_LIBRARIES = {"libkernel": "libkernel.prx", "libc": "libc.prx", "librx_runtime": "librx_runtime.dylib"}
SYSTEM_LIBRARIES = {"libc++": "/usr/lib/libc++.1.dylib", "libSystem": "/usr/lib/libSystem.B.dylib"}


def run(command):
    subprocess.run([str(part) for part in command], check=True)


def output(command):
    return subprocess.run([str(part) for part in command], check=True, capture_output=True, text=True).stdout


def defined_symbols(nm, library):
    lines = (line.split() for line in output([nm, "-gU", library]).splitlines())
    return sorted({parts[-1] for parts in lines if len(parts) == 3})


def imported_symbols(nm, libraries):
    found = {name: set() for name in SYSTEM_LIBRARIES}
    for library in libraries:
        for line in output([nm, "-um", library]).splitlines():
            for name in SYSTEM_LIBRARIES:
                if line.endswith(f"(from {name})"):
                    found[name].add(line.split(" external ")[1].split(" (from")[0].strip())
    found["libSystem"].add("dyld_stub_binder")
    return found


def dependency_versions(otool, library):
    lines = (re.match(r"\s+(\S+) \(compatibility version (\S+), current version (\S+)\)", line) for line in output([otool, "-L", library]).splitlines())
    return {line[1]: (line[2], line[3]) for line in lines if line}


def write_stub(path, install_name, symbols, versions):
    names = ", ".join(f"'{symbol}'" for symbol in sorted(symbols))
    path.write_text(
        f"--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '{install_name}'\ncurrent-version: {versions[1]}\n"
        f"compatibility-version: {versions[0]}\nexports:\n  - targets: [ arm64-ios ]\n    symbols: [ {names} ]\n...\n",
        encoding="utf-8",
    )


def prepare_cxx_headers(llvm, target):
    shutil.copytree(llvm / "libcxx/include", target)
    for header in (llvm / "libcxxabi/include").glob("*.h"):
        shutil.copy(header, target)
    shutil.copy(llvm / "libcxx/vendor/llvm/default_assertion_handler.in", target / "__assertion_handler")
    (target / "__config_site").write_text(SITE, encoding="utf-8")


def generate_bridges(arguments, sources, work):
    includes = [ROOT / "core/libs", ROOT / "core/recompiler/include"]
    probe = work / "probe.rsp"
    probe.write_text("\n".join(["-std=c++20", "--target=x86_64-unknown-linux-gnu", *(f'"-I{path}"' for path in includes), '"-DAPS5_ENABLE_TIMING_LOG=0"', '"-DAPS5_RX_GUEST"']) + "\n")
    listing = work / "sources.txt"
    listing.write_text("\n".join([str(ROOT / "core/libs/prx" / arguments.library), *sources]) + "\n")
    result = work / "Bridges.cpp"
    run([sys.executable, ROOT / "tools/rx_bridges.py", "--library", ROOT / "core/libs/prx" / arguments.library, "--include-root", ROOT / "core/libs",
         "--probe-command", f'"{arguments.cxx}" @{probe}', "--work", work, "--sources", listing, "--output", result, "--report", work / "report.json"])
    return result


def build(arguments, work):
    frameworks = work / "frameworks"
    with zipfile.ZipFile(arguments.player) as player:
        for name in player.namelist():
            if name.startswith(FRAMEWORKS) and name.endswith((".prx", ".dylib")):
                frameworks.mkdir(exist_ok=True)
                (frameworks / Path(name).name).write_bytes(player.read(name))
    shipped = frameworks / f"{arguments.library}.prx"
    headers = work / "cxx"
    prepare_cxx_headers(arguments.llvm, headers)
    resources = output([arguments.cxx, "-print-resource-dir"]).strip()
    flags = ["--target=arm64-apple-ios18.0", "-nostdlibinc", "-nostdinc++", "-isystem", headers, "-isystem", f"{resources}/include",
             "-isystem", arguments.zig / "lib/libc/include/any-darwin-any", "-DAPS5_ENABLE_TIMING_LOG=0", "-DAPS5_RX_GUEST", f"-D{arguments.library}_EXPORTS",
             f"-I{ROOT / 'core/libs'}", f"-I{ROOT / 'core/recompiler/include'}", "-O3", "-DNDEBUG", "-std=gnu++20", "-fPIC", "-fstack-protector",
             f"-fmacro-prefix-map={ROOT}/=", "-ffp-contract=off", "-w", "-D__STDC_WANT_LIB_EXT1__=0"]
    sources = [ROOT / "core/libs/prx" / arguments.library / source for source in arguments.source]
    objects = []
    for index, source in enumerate([*sources, generate_bridges(arguments, arguments.source, work)]):
        objects.append(work / f"{index}.o")
        run([arguments.cxx, *flags, "-c", source, "-o", objects[-1]])
    stubs = []
    versions = dependency_versions(arguments.otool, shipped)
    for name, file in GUEST_LIBRARIES.items():
        stubs.append(work / f"{name}.tbd")
        write_stub(stubs[-1], f"@rpath/{file}", defined_symbols(arguments.nm, frameworks / file), versions.get(f"@rpath/{file}", ("0", "0")))
    for name, symbols in imported_symbols(arguments.nm, sorted(frameworks.iterdir())).items():
        stubs.append(work / f"{name}.tbd")
        write_stub(stubs[-1], SYSTEM_LIBRARIES[name], symbols, versions.get(SYSTEM_LIBRARIES[name], ("1", "1")))
    exports = work / "exports.txt"
    exports.write_text("\n".join(defined_symbols(arguments.nm, shipped)) + "\n")
    suffix = "_nid_postfix"
    kept = work / "libc.exports"
    names = {symbol[1:].removesuffix(suffix) for symbol in defined_symbols(arguments.nm, frameworks / "libc.prx")} - {""}
    kept.write_text("\n".join(sorted(names)) + "\n")
    linked = work / f"{arguments.library}.prx"
    run([arguments.ld, "-dylib", "-arch", "arm64", "-platform_version", "ios", "18.0", inspect(shipped.read_bytes())[0]["sdk_version"], "-no_adhoc_codesign", "-fixup_chains",
         "-init_offsets", "-install_name", f"@rpath/{arguments.library}.prx", "-rpath", "@loader_path", "-exported_symbols_list", exports, "-o", linked, *objects, *stubs])
    patcher = work / "nid_patcher"
    run([arguments.cxx, "-std=c++20", "-O2", f"-I{ROOT / 'core/libs/nid/include'}", *sorted((ROOT / "core/libs/nid/src").glob("*.cpp")), "-o", patcher])
    run([patcher, arguments.library, "--preserve-export-list", kept, linked])
    if dependency_versions(arguments.otool, linked) != versions:
        raise SystemExit("dependency versions differ from the library in the player")
    return shipped.read_bytes(), linked.read_bytes()


def main():
    parser = argparse.ArgumentParser(description="Build one game library for iOS on Linux, without an Apple SDK, against the libraries of a player IPA")
    parser.add_argument("--library", required=True)
    parser.add_argument("--source", action="append", required=True, help="source file of the library, relative to its directory")
    parser.add_argument("--player", type=Path, required=True, help="IPA whose libraries the result has to fit")
    parser.add_argument("--zig", type=Path, required=True, help="Zig checkout with lib/libc/include/any-darwin-any")
    parser.add_argument("--llvm", type=Path, required=True, help="llvm-project 18.1.3 checkout with libcxx and libcxxabi")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cxx", default="clang++-18")
    parser.add_argument("--ld", default="ld64.lld-18")
    parser.add_argument("--nm", default="llvm-nm-18")
    parser.add_argument("--otool", default="llvm-otool-18")
    arguments = parser.parse_args()
    with tempfile.TemporaryDirectory() as directory:
        shipped, built = build(arguments, Path(directory))
    before, after = inspect(shipped)[0], inspect(built)[0]
    for field in ("architecture", "platform", "minimum_os", "sdk_version", "install_name", "dependencies", "exports"):
        if before[field] != after[field]:
            raise SystemExit(f"{field} differs from the library in the player")
    arguments.out.mkdir(parents=True, exist_ok=True)
    target = arguments.out / f"{arguments.library}.prx"
    target.write_bytes(built)
    print(f"{hashlib.sha256(built).hexdigest()}  {target}")


if __name__ == "__main__":
    main()
