#!/usr/bin/env python3
import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import zipfile

REPO = pathlib.Path(__file__).resolve().parents[2]
TARGET = "arm64-apple-ios18.0"


def log(message):
    print(f"convert: {message}", flush=True)


def run(command, **options):
    result = subprocess.run([str(part) for part in command], **options)
    if result.returncode != 0:
        sys.exit(f"convert: failed ({result.returncode}): {' '.join(str(part) for part in command)}")
    return result


def tool(*names):
    for name in names:
        found = shutil.which(name)
        if found:
            return found
    sys.exit(f"convert: none of {', '.join(names)} is installed")


def build_tools(build, jobs):
    relinker = build / "relinker" / "core" / "relinker" / "relinker"
    rx = build / "rx" / "rx"
    image = build / "rx" / "rx_image"
    if not relinker.exists():
        log("building the relinker")
        run(["cmake", "-S", REPO, "-B", build / "relinker", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DANYPS5_RELINKER_ONLY=ON"], stdout=subprocess.DEVNULL)
        run(["cmake", "--build", build / "relinker", "--target", "relinker", "-j", jobs], stdout=subprocess.DEVNULL)
    if not rx.exists() or not image.exists():
        if not (REPO / "3rdparty" / "zydis" / "CMakeLists.txt").exists():
            sys.exit("convert: 3rdparty/zydis is empty; run git submodule update --init --recursive 3rdparty/zydis")
        log("building the recompiler")
        run(["cmake", "-S", REPO / "core" / "recompiler", "-B", build / "rx", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF"], stdout=subprocess.DEVNULL)
        run(["cmake", "--build", build / "rx", "--target", "rx", "rx_image", "-j", jobs], stdout=subprocess.DEVNULL)
    return relinker, rx, image


def elf_entry_and_low(path):
    data = path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 2:
        sys.exit(f"convert: {path} is not a 64-bit ELF")
    entry = struct.unpack_from("<Q", data, 24)[0]
    program, size, count = struct.unpack_from("<Q", data, 32)[0], struct.unpack_from("<H", data, 54)[0], struct.unpack_from("<H", data, 56)[0]
    low = None
    for index in range(count):
        kind, _, _, address = struct.unpack_from("<IIQQ", data, program + index * size)
        if kind == 1 and (low is None or address < low):
            low = address
    return entry, low or 0


def find_artifact(libs):
    prx = sorted({path.parent for path in libs.rglob("libkernel.prx")})
    if not prx:
        sys.exit(f"convert: no libkernel.prx under {libs}; unzip the ios-libs artifact there")
    runtime = next(iter(libs.rglob("librx_runtime.dylib")), None)
    if runtime is None:
        sys.exit(f"convert: no librx_runtime.dylib under {libs}")
    player = next(iter(libs.rglob("RxPlayer-unsigned.ipa")), None)
    return prx[0], runtime, player


RX_HEADERS = REPO / "core" / "recompiler" / "include"


def compile_all(clang, flags, sources, objects, jobs):
    objects.mkdir(parents=True, exist_ok=True)
    headers = sorted((RX_HEADERS / "rx").glob("*.hpp"))
    signature = " ".join(str(flag) for flag in flags) + "".join(path.read_text() for path in headers)

    def one(source):
        target = objects / (source.stem + ".o")
        stamp = objects / (source.stem + ".sha256")
        digest = hashlib.sha256(signature.encode() + source.read_bytes()).hexdigest()
        if target.exists() and stamp.exists() and stamp.read_text() == digest:
            return source.name, False
        result = subprocess.run([clang, *flags, "-c", source, "-o", target], capture_output=True, text=True)
        if result.returncode != 0:
            return source.name, result.stderr[-4000:]
        stamp.write_text(digest)
        return source.name, True

    done = 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
        for name, outcome in pool.map(one, sources):
            done += 1
            if isinstance(outcome, str):
                sys.exit(f"convert: compiling {name} failed:\n{outcome}")
            log(f"compiled {done}/{len(sources)} {name}" + ("" if outcome else " (unchanged)"))


def exports(objdump, library):
    text = subprocess.run([objdump, "--macho", "--exports-trie", library], capture_output=True, text=True, check=True).stdout
    return {match.group(1) for match in re.finditer(r"^\s*(?:0x[0-9A-Fa-f]+|\[re-export\])\s+(\S+)", text, re.M)}


def symbols(nm, objects):
    defined, undefined = set(), set()
    for line in subprocess.run([nm, "-g", "--no-sort", *objects], capture_output=True, text=True, check=True).stdout.splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0] in ("U", "w"):
            undefined.add(parts[1])
        elif len(parts) == 3 and parts[1] != "U":
            defined.add(parts[2])
    return undefined - defined


def needed_libraries(elf):
    text = subprocess.run([tool("llvm-readelf-18", "llvm-readelf"), "-d", elf], capture_output=True, text=True, check=True).stdout
    return re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", text)


def link(work, prx, runtime, app):
    objdump, nm, ld = tool("llvm-objdump-18", "llvm-objdump"), tool("llvm-nm-18", "llvm-nm"), tool("ld64.lld-18", "ld64.lld")
    objects = sorted((work / "objects").glob("*.o"))
    needed = symbols(nm, objects)
    order = [name for name in needed_libraries(app) if (prx / name).exists()]
    order += sorted(path.name for path in prx.glob("*.prx") if path.name not in order)
    chosen, left = [], set(needed) - exports(objdump, runtime)
    for name in order:
        if not left:
            break
        provided = exports(objdump, prx / name) & left
        if provided:
            chosen.append(name)
            left -= provided
    system = sorted(left)
    unexpected = [name for name in system if name.startswith("__ZN2rx") or name.endswith("_nid_no_patch") or name.endswith("_nid_postfix")]
    if unexpected:
        sys.exit("convert: no library exports " + ", ".join(unexpected[:10]))
    tbd = work / "libSystem.tbd"
    tbd.write_text("--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\ncurrent-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n    symbols: [ "
                   + ", ".join(f"'{name}'" for name in ["dyld_stub_binder", *system]) + " ]\n...\n")
    log(f"linking against {len(chosen)} libraries; from the system: {', '.join(system) or 'nothing'}")
    output = work / "Game.dylib"
    run([ld, "-dylib", "-arch", "arm64", "-platform_version", "ios", "18.0", "18.0", "-install_name", "@rpath/Game.dylib", "-rpath", "@loader_path", "-rpath", "@executable_path/Frameworks",
         "-o", output, *objects, *[prx / name for name in chosen], runtime, tbd])
    return output


def title_id(game):
    for name in ("param.json",):
        path = game / "sce_sys" / name
        if path.exists():
            try:
                value = json.loads(path.read_text(encoding="utf-8")).get("titleId")
                if value:
                    return value
            except (ValueError, OSError):
                pass
    return game.name


def title_name(game, fallback):
    try:
        data = json.loads((game / "sce_sys" / "param.json").read_text(encoding="utf-8"))
    except (ValueError, OSError):
        return fallback
    localized = data.get("localizedParameters") if isinstance(data, dict) else None
    if isinstance(localized, dict):
        default = localized.get(localized.get("defaultLanguage", ""))
        if isinstance(default, dict) and isinstance(default.get("titleName"), str) and default["titleName"]:
            return default["titleName"]
        for value in localized.values():
            if isinstance(value, dict) and isinstance(value.get("titleName"), str) and value["titleName"]:
                return value["titleName"]
    return fallback


def library_title_id(value):
    return re.fullmatch(r"[A-Z0-9]{1,16}", value) is not None


def package(player, library, out, name, title=None):
    staging = out / "ipa"
    shutil.rmtree(staging, ignore_errors=True)
    with zipfile.ZipFile(player) as archive:
        for member in archive.namelist():
            parts = pathlib.PurePosixPath(member).parts
            if member.startswith("/") or ".." in parts or not parts or parts[0] != "Payload":
                sys.exit(f"convert: {player} has an unsafe or unexpected member: {member}")
        archive.extractall(staging)
    apps = list((staging / "Payload").glob("*.app"))
    if len(apps) != 1:
        sys.exit(f"convert: {player} has no single app in Payload")
    app = apps[0]
    if not (app / "RxPlayer").is_file():
        sys.exit(f"convert: {player} is not a RecompileX player")
    (app / "RxPlayer").chmod(0o755)
    frameworks = app / "Frameworks"
    library_layout = (app / "RecompileXLibrary.json").is_file() and library_title_id(name)
    if library_layout:
        shutil.copy2(library, frameworks / f"Game-{name}.dylib")
        (frameworks / f"Game-{name}.dylib").chmod(0o755)
        metadata = {"titleId": name, "title": title or name, "library": f"Game-{name}.dylib"}
        (app / f"RxGame-{name}.json").write_text(json.dumps(metadata, ensure_ascii=False, separators=(",", ":")) + "\n", encoding="utf-8")
        games = sorted(path.name[len("Game-"):-len(".dylib")] for path in frameworks.glob("Game-*.dylib"))
        log(f"player library: {', '.join(games)}")
    else:
        shutil.copy2(library, frameworks / "Game.dylib")
        log("this player holds one game, in Game.dylib")
    target = out / ("RecompileX-Player.ipa" if library_layout else f"{name}.ipa")
    target.unlink(missing_ok=True)
    run(["zip", "-qry", target, "Payload"], cwd=staging)
    shutil.rmtree(staging, ignore_errors=True)
    return target


def main():
    parser = argparse.ArgumentParser(description="Convert a decrypted PS5 game into a library for the RecompileX iOS player, and package it with the player.")
    parser.add_argument("--game", required=True, type=pathlib.Path, help="the game's folder, holding eboot.bin (and sce_sys/param.json for its title ID)")
    parser.add_argument("--libs", required=True, type=pathlib.Path, help="the unzipped ios-libs artifact")
    parser.add_argument("--out", required=True, type=pathlib.Path, help="where the work and the IPA go")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 2)
    parser.add_argument("--parts", type=int, default=0, help="translation parts (default: four per job, at least 32)")
    parser.add_argument("--player", type=pathlib.Path, help="a RecompileX player IPA you made before, to add this game to its library (default: the artifact's RxPlayer-unsigned.ipa)")
    args = parser.parse_args()
    game, out = args.game.resolve(), args.out.resolve()
    work = out / "work"
    eboot = game / "eboot.bin"
    if not eboot.exists():
        sys.exit(f"convert: no eboot.bin in {game}")
    prx, runtime, player = find_artifact(args.libs.resolve())
    if args.player is not None:
        player = args.player.resolve()
        if not player.is_file():
            sys.exit(f"convert: no player IPA at {player}")
    relinker, rx, image_tool = build_tools(out / "tools", str(args.jobs))
    clang = tool("clang++-18", "clang++")

    source = work / "source"
    source.mkdir(parents=True, exist_ok=True)
    log("unwrapping eboot.bin")
    run([sys.executable, "-I", REPO / "tools" / "unwrap_self.py", eboot, source / "eboot.elf"])
    modules = source / "sce_module"
    shutil.rmtree(modules, ignore_errors=True)
    modules.mkdir()
    log("relinking")
    app = work / "app.elf"
    shutil.rmtree(work / "app0", ignore_errors=True)
    run([relinker, "--no-patches", source / "eboot.elf", app])

    log("recompiling x86-64 to C++")
    parts = args.parts or max(32, args.jobs * 4)
    translated = work / "translated"
    translated.mkdir(exist_ok=True)
    for stale in [*translated.glob("Part*.cpp"), *translated.glob("Entries*.cpp")]:
        stale.unlink()
    run([rx, app, "--output-dir", translated, "--parts", parts, "--application-area-end", "0x8400000000", "--report"])
    entry, _ = elf_entry_and_low(source / "eboot.elf")
    _, low = elf_entry_and_low(app)
    image = work / "image"
    run([image_tool, app, "-o", image, "--macho", "--entry", hex(low + entry)])

    flags = ["--target=" + TARGET, "-std=c++20", "-w", "-O1", "-ffp-contract=off", "-fPIC", "-mcpu=apple-a12",
             "-nostdinc", "-nostdinc++", "-DRX_FREESTANDING", "-I", RX_HEADERS]
    sources = sorted(translated.glob("*.cpp"), key=lambda path: -path.stat().st_size) + [image / "Image.cpp"]
    objects = work / "objects"
    for stale in [*objects.glob("Part*.o"), *objects.glob("Entries*.o")] if objects.exists() else []:
        if not (translated / (stale.stem + ".cpp")).exists():
            stale.unlink()
    log(f"compiling {len(sources)} files for iOS with {args.jobs} jobs; the largest can take a long time")
    compile_all(clang, [*flags, "-I", translated], sources, objects, args.jobs)
    run([tool("clang-18", "clang"), "--target=" + TARGET, "-c", "-I", image, image / "Image.s", "-o", objects / "Image_s.o"])

    library = link(work, prx, runtime, app)
    name = title_id(game)
    title = title_name(game, game.name)
    log(f"title {name} ({title})")
    shutil.copy2(library, out / f"{name}.dylib")
    log(f"game library: {out / (name + '.dylib')}")
    if player is None:
        log("the artifact has no RxPlayer-unsigned.ipa; add the library to the player's Frameworks folder as Game.dylib yourself")
        return
    log(f"ready to install: {package(player, library, out, name, title)}")


if __name__ == "__main__":
    main()
