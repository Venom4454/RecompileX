import argparse
import hashlib
import json
import os
import plistlib
import re
import stat
import struct
import sys
import zipfile
from pathlib import Path

SELF_TEST_FIXTURE = "Resources/RecompileX-Plaintext-CNT-self-test.cnt"
SELF_TEST_MANIFEST = SELF_TEST_FIXTURE + ".selftest-manifest"
SELF_TEST_FIXTURE_SHA256 = "978485529ae58b6c9753a46b371b0b9e8e653efaf8c9b1d4b894548c9e5c70ba"
SELF_TEST_MANIFEST_SHA256 = "3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def normalize_version(value):
    if not re.fullmatch(r"\d+(?:\.\d+){1,2}", str(value)):
        raise ValueError(f"invalid version value: {value}")
    parts = [int(component) for component in str(value).split(".")]
    while len(parts) > 2 and parts[-1] == 0:
        parts.pop()
    return tuple(parts)


def safe_member(name):
    if not name or name.startswith("/") or "\\" in name or "\0" in name or ":" in name:
        return False
    path = name[:-1] if name.endswith("/") else name
    parts = path.split("/")
    return bool(path) and all(part not in ("", ".", "..") for part in parts)


def archive_entries(path):
    path = Path(path)
    metadata = path.lstat()
    if not stat.S_ISREG(metadata.st_mode) or path.is_symlink():
        raise ValueError(f"artifact archive is not a regular file: {path.name}")
    if metadata.st_size > 512 * 1024 * 1024:
        raise ValueError(f"artifact archive exceeds the compressed size bound: {path.name}")
    with zipfile.ZipFile(path) as archive:
        infos = archive.infolist()
        if not infos or len(infos) > 65535:
            raise ValueError(f"invalid ZIP entry count in {path.name}")
        names = set()
        expanded = 0
        contents = {}
        for info in infos:
            if not safe_member(info.filename) or info.filename in names:
                raise ValueError(f"unsafe or duplicate ZIP member: {info.filename}")
            names.add(info.filename)
            kind = stat.S_IFMT(info.external_attr >> 16)
            if kind not in (0, stat.S_IFREG, stat.S_IFDIR):
                raise ValueError(f"ZIP member is a symlink or special file: {info.filename}")
            if info.file_size > 512 * 1024 * 1024 or expanded > 1024 * 1024 * 1024 - info.file_size:
                raise ValueError("ZIP expanded data exceeds the RxProbe artifact bound")
            expanded += info.file_size
        corrupt = archive.testzip()
        if corrupt is not None:
            raise ValueError(f"ZIP CRC validation failed for {corrupt}")
        for info in infos:
            if not info.is_dir():
                contents[info.filename] = archive.read(info)
        return infos, contents


def code_signature_state(data, data_offset, data_size, label):
    if data_size == 0:
        return "empty"
    if data_offset > len(data) or data_size > len(data) - data_offset:
        raise ValueError(f"{label} has an out-of-bounds LC_CODE_SIGNATURE range")
    signature = data[data_offset:data_offset + data_size]
    if len(signature) < 12:
        raise ValueError(f"{label} has a truncated embedded code signature")
    magic, length, count = struct.unpack_from(">III", signature)
    if magic != 0xFADE0CC0 or length < 12 or length > len(signature) or count > 65535 or 12 + count * 8 > length:
        raise ValueError(f"{label} has a malformed embedded code signature superblob")
    code_directories = []
    cms_signature = False
    seen_slots = set()
    for index in range(count):
        slot, offset = struct.unpack_from(">II", signature, 12 + index * 8)
        if slot in seen_slots or offset < 12 + count * 8 or offset + 8 > length:
            raise ValueError(f"{label} has an invalid embedded code signature index")
        seen_slots.add(slot)
        blob_magic, blob_length = struct.unpack_from(">II", signature, offset)
        if blob_length < 8 or blob_length > length - offset:
            raise ValueError(f"{label} has an invalid embedded code signature blob")
        if slot == 0x10000:
            cms_signature = True
        if slot == 0 or 0x1000 <= slot <= 0x1005:
            if blob_magic != 0xFADE0C02 or blob_length < 16:
                raise ValueError(f"{label} has a malformed CodeDirectory")
            code_directories.append(struct.unpack_from(">I", signature, offset + 12)[0])
    if cms_signature:
        return "identity-signed"
    if not code_directories:
        raise ValueError(f"{label} code signature has no CodeDirectory or CMS signature")
    if all(flags & 0x2 for flags in code_directories):
        return "ad-hoc-signed"
    return "identity-signed"


def validate_system_dependencies(dependencies, label):
    for dependency in dependencies:
        if dependency.startswith("/System/Library/Frameworks/"):
            if not re.fullmatch(r"/System/Library/Frameworks/[^/]+\.framework/[^/]+", dependency):
                raise ValueError(f"{label} has a malformed system framework install name: {dependency}")
        elif dependency.startswith("/usr/lib/"):
            continue
        elif dependency == "@rpath/RxReference.framework/RxReference":
            continue
        else:
            raise ValueError(f"{label} has a non-system or unexpected dynamic dependency: {dependency}")


def macho_metadata(data, expected_file_type, label):
    if len(data) < 32 or data[:4] != b"\xcf\xfa\xed\xfe":
        raise ValueError(f"{label} is not a thin little-endian 64-bit Mach-O")
    cpu, subtype, file_type, command_count, commands_size, flags, reserved = struct.unpack_from("<IIIIIII", data, 4)
    if cpu != 0x0100000C or subtype & 0x00FFFFFF not in (0, 1):
        raise ValueError(f"{label} is not an ARM64 Mach-O")
    if file_type != expected_file_type:
        raise ValueError(f"{label} has Mach-O file type {file_type}, expected {expected_file_type}")
    if reserved or command_count > 65535 or commands_size > len(data) - 32:
        raise ValueError(f"{label} has an invalid Mach-O load-command table")
    cursor = 32
    end = cursor + commands_size
    build = None
    install_name = None
    dependencies = []
    runpaths = []
    signature_state = "absent"
    for _ in range(command_count):
        if cursor + 8 > end:
            raise ValueError(f"{label} has a truncated Mach-O load command")
        command, size = struct.unpack_from("<II", data, cursor)
        if size < 8 or size % 8 or size > end - cursor:
            raise ValueError(f"{label} has an invalid Mach-O load-command size")
        if command == 0x32:
            if size < 24 or (size - 24) % 8:
                raise ValueError(f"{label} has a malformed LC_BUILD_VERSION")
            platform, minimum, sdk, tools = struct.unpack_from("<IIII", data, cursor + 8)
            if size != 24 + tools * 8 or build is not None:
                raise ValueError(f"{label} has invalid or duplicate LC_BUILD_VERSION commands")
            build = (platform, minimum, sdk)
        elif command in (0x24, 0x25, 0x2F, 0x30):
            raise ValueError(f"{label} contains a conflicting legacy platform-version command")
        elif command in (0x0D, 0x0C, 0x80000018, 0x8000001F, 0x80000023):
            if size < 24 or (command == 0x0D and install_name is not None):
                raise ValueError(f"{label} has a malformed or duplicate dylib load command")
            name_offset = struct.unpack_from("<I", data, cursor + 8)[0]
            string_start = cursor + name_offset
            string_end = data.find(b"\0", string_start, cursor + size)
            if name_offset < 24 or string_end < 0:
                raise ValueError(f"{label} has an invalid dylib install name")
            name = data[string_start:string_end].decode("utf-8")
            if command == 0x0D:
                install_name = name
            else:
                dependencies.append(name)
        elif command == 0x8000001C:
            if size < 12:
                raise ValueError(f"{label} has a malformed LC_RPATH")
            name_offset = struct.unpack_from("<I", data, cursor + 8)[0]
            string_start = cursor + name_offset
            string_end = data.find(b"\0", string_start, cursor + size)
            if name_offset < 12 or string_end < 0:
                raise ValueError(f"{label} has an invalid LC_RPATH string")
            runpaths.append(data[string_start:string_end].decode("utf-8"))
        elif command == 0x1D:
            if signature_state != "absent" or size != 16:
                raise ValueError(f"{label} has a malformed or duplicate LC_CODE_SIGNATURE")
            data_offset, data_size = struct.unpack_from("<II", data, cursor + 8)
            signature_state = code_signature_state(data, data_offset, data_size, label)
        cursor += size
    if cursor != end or build is None or build[0] != 2:
        raise ValueError(f"{label} lacks a valid iPhoneOS LC_BUILD_VERSION")
    if build[1] > (18 << 16):
        raise ValueError(f"{label} requires an iOS version newer than 18.0")
    return {
        "architecture": "arm64",
        "cpuSubtype": subtype & 0x00FFFFFF,
        "fileType": "MH_EXECUTE" if file_type == 2 else "MH_DYLIB",
        "platform": "iPhoneOS",
        "minimumOS": f"{build[1] >> 16}.{(build[1] >> 8) & 255}.{build[1] & 255}",
        "sdk": f"{build[2] >> 16}.{(build[2] >> 8) & 255}.{build[2] & 255}",
        "installName": install_name,
        "dependencies": dependencies,
        "runpaths": runpaths,
        "hasCodeSignature": signature_state != "absent",
        "codeSignatureState": signature_state,
        "loadCommandCount": command_count,
    }


def verify_player_update(path, expected_sdk):
    if not path.exists() and not path.is_symlink():
        return None
    if path.is_symlink() or not path.is_file():
        raise ValueError("RxProbe player update is not a regular file")
    try:
        with zipfile.ZipFile(path) as archive:
            infos = archive.infolist()
            names = sorted(info.filename for info in infos)
            if names != ["RecompileXLibrary.json", "RxPlayer"]:
                raise ValueError(f"RxProbe player update has unexpected entries: {names}")
            for info in infos:
                if info.flag_bits & 0x1 or not stat.S_ISREG(info.external_attr >> 16):
                    raise ValueError(f"RxProbe player update entry is encrypted, a link or a special file: {info.filename}")
            if stat.S_IMODE(archive.getinfo("RxPlayer").external_attr >> 16) & 0o111 != 0o111:
                raise ValueError("RxProbe player update executable is not marked executable")
            image = archive.read("RxPlayer")
            marker_bytes = archive.read("RecompileXLibrary.json")
    except zipfile.BadZipFile as error:
        raise ValueError("RxProbe player update is not a valid ZIP archive") from error
    metadata = macho_metadata(image, 2, "player update executable")
    if metadata["codeSignatureState"] not in ("absent", "empty"):
        raise ValueError(f"player update executable is signed ({metadata['codeSignatureState']})")
    validate_system_dependencies(metadata["dependencies"], "player update executable")
    for dependency in ("/System/Library/Frameworks/UIKit.framework/UIKit",
                       "/System/Library/Frameworks/Foundation.framework/Foundation",
                       "/System/Library/Frameworks/QuartzCore.framework/QuartzCore"):
        if dependency not in metadata["dependencies"]:
            raise ValueError(f"player update executable is missing the linked framework dependency {dependency}")
    if normalize_version(metadata["sdk"]) != expected_sdk:
        raise ValueError(f"player update executable was linked with SDK {metadata['sdk']}")
    if normalize_version(metadata["minimumOS"]) != (18, 0):
        raise ValueError(f"player update minimum iOS version is {metadata['minimumOS']}, expected 18.0")
    try:
        marker = json.loads(marker_bytes.decode("utf-8"))
    except (UnicodeDecodeError, json.JSONDecodeError) as error:
        raise ValueError("player update library marker is not JSON") from error
    if not isinstance(marker, dict) or marker.get("format") != 1:
        raise ValueError("player update library marker has an unsupported format")
    return {**metadata, "bytes": len(image), "sha256": digest(image), "archiveSHA256": digest(path.read_bytes())}


def verify_plaintext_self_test_resources(app):
    results = {}
    for relative, expected, maximum in ((SELF_TEST_FIXTURE, SELF_TEST_FIXTURE_SHA256, 1024 * 1024),
                                        (SELF_TEST_MANIFEST, SELF_TEST_MANIFEST_SHA256, 4096)):
        path = app / relative
        if path.is_symlink() or not path.is_file():
            raise ValueError(f"RxProbe app is missing its regular embedded self-test resource: {relative}")
        size = path.stat().st_size
        if size > maximum:
            raise ValueError(f"embedded plaintext self-test resource exceeds its size bound: {relative}")
        actual = digest(path.read_bytes())
        if actual != expected:
            raise ValueError(f"embedded plaintext self-test resource has an unexpected SHA-256: {relative}")
        results[relative] = {"bytes": size, "sha256": actual}
    lines = (app / SELF_TEST_MANIFEST).read_text(encoding="ascii").splitlines()
    if len(lines) != 6 or lines[0] != "recompilex-plaintext-cnt-self-test-v1" or lines[1] != f"source {SELF_TEST_FIXTURE_SHA256}":
        raise ValueError("embedded plaintext self-test manifest does not bind the expected fixture")
    return results


def verify_artifacts(app_path, ipa_path, zip_path, source_revision, xcode_version, xcode_build, sdk_version):
    app = Path(app_path)
    ipa = Path(ipa_path)
    wrapper = Path(zip_path)
    if app.is_symlink() or not app.is_dir():
        raise ValueError("RxProbe app bundle is missing or is not a directory")
    if not re.fullmatch(r"[0-9a-f]{40}", source_revision):
        raise ValueError("source revision must be a full lowercase Git commit SHA")
    if not re.fullmatch(r"\d+(?:\.\d+){1,2}", xcode_version) or not re.fullmatch(r"[0-9A-Za-z.-]+", xcode_build):
        raise ValueError("Xcode version and build identifier must be present and well formed")
    if not re.fullmatch(r"\d+(?:\.\d+){1,2}", sdk_version):
        raise ValueError("iPhoneOS SDK version must be present and well formed")
    required_app_files = (app / "Info.plist", app / "RxProbe", app / "Frameworks/RxReference.framework/RxReference",
                          app / "Frameworks/RxReference.framework/Info.plist", app / SELF_TEST_FIXTURE,
                          app / SELF_TEST_MANIFEST)
    if not all(path.is_file() and not path.is_symlink() for path in required_app_files):
        raise ValueError("built RxProbe app, embedded self-test resources, or required RxReference framework files are missing")
    app_info_bytes = (app / "Info.plist").read_bytes()
    app_info = plistlib.loads(app_info_bytes)
    if not isinstance(app_info, dict):
        raise ValueError("built RxProbe Info.plist is not a dictionary")
    if (app_info.get("CFBundleIdentifier") != "com.recompilex.RxProbe" or
            app_info.get("CFBundleExecutable") != "RxProbe" or
            app_info.get("CFBundlePackageType") != "APPL" or
            not isinstance(app_info.get("UIApplicationSceneManifest"), dict) or
            not isinstance(app_info.get("CFBundleSupportedPlatforms"), list) or
            "iPhoneOS" not in app_info["CFBundleSupportedPlatforms"] or
            normalize_version(app_info.get("MinimumOSVersion", "")) != (18, 0)):
        raise ValueError("built app bundle metadata does not match the expected unsigned iOS RxProbe")
    main_image = (app / "RxProbe").read_bytes()
    reference_image = (app / "Frameworks/RxReference.framework/RxReference").read_bytes()
    main_metadata = macho_metadata(main_image, 2, "RxProbe executable")
    reference_metadata = macho_metadata(reference_image, 6, "RxReference framework")
    for label, metadata in (("RxProbe executable", main_metadata), ("RxReference framework", reference_metadata)):
        if metadata["codeSignatureState"] not in ("absent", "empty"):
            raise ValueError(f"unsigned RxProbe artifacts contain a signed Mach-O image: {label} ({metadata['codeSignatureState']})")
    if reference_metadata["installName"] != "@rpath/RxReference.framework/RxReference":
        raise ValueError("RxReference install name is incompatible with the embedded framework layout")
    if "@executable_path/Frameworks" not in main_metadata["runpaths"]:
        raise ValueError("RxProbe executable cannot resolve its embedded Frameworks directory at runtime")
    required_dependencies = ("/System/Library/Frameworks/UIKit.framework/UIKit",
                            "/System/Library/Frameworks/Foundation.framework/Foundation",
                            "/System/Library/Frameworks/UniformTypeIdentifiers.framework/UniformTypeIdentifiers",
                            "/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics")
    for dependency in required_dependencies:
        if dependency not in main_metadata["dependencies"]:
            raise ValueError(f"RxProbe Mach-O is missing the linked framework dependency {dependency}")
    validate_system_dependencies(main_metadata["dependencies"], "RxProbe executable")
    validate_system_dependencies(reference_metadata["dependencies"], "RxReference framework")
    if "/usr/lib/libz.1.dylib" not in main_metadata["dependencies"]:
        raise ValueError("RxProbe Mach-O is missing its system zlib dependency")
    if "/usr/lib/libobjc.A.dylib" not in main_metadata["dependencies"]:
        raise ValueError("RxProbe Mach-O is missing the Objective-C runtime dependency")
    expected_sdk = normalize_version(sdk_version)
    for label, metadata in (("RxProbe executable", main_metadata), ("RxReference framework", reference_metadata)):
        actual_sdk = normalize_version(metadata["sdk"])
        if actual_sdk != expected_sdk:
            raise ValueError(f"{label} was linked with SDK {metadata['sdk']}, expected {sdk_version}")
        if normalize_version(metadata["minimumOS"]) != (18, 0):
            raise ValueError(f"{label} minimum iOS version is {metadata['minimumOS']}, expected 18.0")
    framework_info_path = app / "Frameworks/RxReference.framework/Info.plist"
    if not framework_info_path.is_file():
        raise ValueError("RxReference framework Info.plist is missing")
    framework_info = plistlib.loads(framework_info_path.read_bytes())
    if (not isinstance(framework_info, dict) or
            framework_info.get("CFBundleExecutable") != "RxReference" or
            framework_info.get("CFBundlePackageType") != "FMWK" or
            framework_info.get("CFBundleIdentifier") != "com.recompilex.RxProbe.RxReference"):
        raise ValueError("RxReference framework bundle metadata is incompatible")
    self_test_resources = verify_plaintext_self_test_resources(app)
    player_update = verify_player_update(app / "PlayerUpdate.zip", expected_sdk)
    embedded_frameworks = set()
    for path in app.rglob("*.framework"):
        if path.is_symlink():
            raise ValueError("RxProbe app contains a symbolic-link framework bundle")
        if path.is_dir():
            embedded_frameworks.add(path.relative_to(app).as_posix())
    if embedded_frameworks != {"Frameworks/RxReference.framework"}:
        raise ValueError(f"RxProbe embedded framework layout is unexpected: {sorted(embedded_frameworks)}")
    ipa_infos, ipa_entries = archive_entries(ipa)
    ipa_info_by_name = {info.filename: info for info in ipa_infos}
    apps = [name[:-len("Info.plist")] for name in ipa_entries
            if name.startswith("Payload/") and name.endswith(".app/Info.plist")]
    if len(apps) != 1:
        raise ValueError("unsigned IPA must contain exactly one Payload application")
    app_root = apps[0]
    if app_root != "Payload/RxProbe.app/":
        raise ValueError("unsigned IPA application path must be Payload/RxProbe.app/")
    if any(not name.startswith(app_root) for name in ipa_entries):
        raise ValueError("unsigned IPA contains files outside its single Payload application")
    app_files = {}
    app_modes = {}
    app_bytes = 0
    app_directories = {app_root + path.relative_to(app).as_posix().rstrip("/") + "/"
                       for path in app.rglob("*") if path.is_dir()}
    for path in app.rglob("*"):
        if path.is_symlink():
            raise ValueError(f"app bundle contains an unsupported symbolic link: {path.relative_to(app)}")
        if not path.is_dir() and not path.is_file():
            raise ValueError(f"app bundle contains a special file: {path.relative_to(app)}")
        if path.is_file():
            if len(app_files) >= 65535:
                raise ValueError("built app bundle contains too many files")
            relative = path.relative_to(app).as_posix()
            size = path.stat().st_size
            if size > 512 * 1024 * 1024 or app_bytes > 1024 * 1024 * 1024 - size:
                raise ValueError("built app bundle exceeds the artifact verification size bound")
            app_bytes += size
            app_files[app_root + relative] = path.read_bytes()
            app_modes[app_root + relative] = stat.S_IMODE(path.stat().st_mode)
    bundled_files = {name: data for name, data in ipa_entries.items() if name.startswith(app_root) and not name.endswith("/")}
    if set(bundled_files) != set(app_files):
        missing = sorted(set(app_files) - set(bundled_files))
        unexpected = sorted(set(bundled_files) - set(app_files))
        raise ValueError(f"IPA app bundle file list differs from validated app: missing={missing[:3]} unexpected={unexpected[:3]}")
    expected_directories = app_directories | {"Payload/", app_root}
    actual_directories = {info.filename for info in ipa_infos if info.is_dir()}
    if actual_directories != expected_directories:
        missing = sorted(expected_directories - actual_directories)
        unexpected = sorted(actual_directories - expected_directories)
        raise ValueError(f"IPA app directory structure differs from the validated app: missing={missing[:3]} unexpected={unexpected[:3]}")
    for member, expected in app_files.items():
        actual = ipa_entries.get(member)
        if actual is None or digest(actual) != digest(expected):
            raise ValueError(f"IPA member differs from the validated app bundle: {member}")
        info = ipa_info_by_name.get(member)
        if info is None or stat.S_IMODE(info.external_attr >> 16) != app_modes[member]:
            raise ValueError(f"IPA member permissions differ from the validated app bundle: {member}")
    for name in ipa_entries:
        if name.startswith(app_root) and ("/_CodeSignature/" in name or name.endswith("/embedded.mobileprovision")):
            raise ValueError(f"unsigned IPA contains a signature or provisioning file: {name}")
    for path in app.rglob("*"):
        relative_parts = path.relative_to(app).parts
        if "_CodeSignature" in relative_parts or path.name in ("embedded.mobileprovision", "embedded.provisionprofile"):
            raise ValueError(f"unsigned app bundle contains signing or provisioning material: {path.relative_to(app)}")
    if not ((app / "RxProbe").stat().st_mode & 0o111):
        raise ValueError("built RxProbe executable is missing executable file permissions")
    if not ((app / "Frameworks/RxReference.framework/RxReference").stat().st_mode & 0o111):
        raise ValueError("built RxReference framework executable is missing executable file permissions")
    if not any(info.filename == app_root + "RxProbe" and (info.external_attr >> 16) & 0o111 for info in ipa_infos):
        raise ValueError("IPA executable is missing executable file permissions")
    if not any(info.filename == app_root + "Frameworks/RxReference.framework/RxReference" and
               (info.external_attr >> 16) & 0o111 for info in ipa_infos):
        raise ValueError("embedded RxReference framework is missing executable file permissions")
    wrapper_infos, wrapper_entries = archive_entries(wrapper)
    if len(wrapper_infos) != 1 or wrapper_infos[0].filename != ipa.name:
        raise ValueError("LiveContainer ZIP must contain exactly the matching IPA filename")
    wrapped_ipa = wrapper_entries.get(ipa.name)
    ipa_bytes = ipa.read_bytes()
    if wrapped_ipa is None or digest(wrapped_ipa) != digest(ipa_bytes):
        raise ValueError("LiveContainer ZIP does not preserve the IPA byte-for-byte")
    app_manifest = {
        name[len(app_root):]: {"bytes": len(data), "mode": app_modes[name], "sha256": digest(data)}
        for name, data in sorted(app_files.items())
    }
    return {
        "schemaVersion": 1,
        "sourceRevision": source_revision,
        "toolchain": {"xcode": xcode_version.strip(), "xcodeBuild": xcode_build.strip(), "sdk": ".".join(map(str, expected_sdk)),
                       "targetArchitecture": "arm64", "deploymentTarget": "18.0"},
        "bundle": {"identifier": app_info["CFBundleIdentifier"], "executable": app_info["CFBundleExecutable"],
                   "main": {**main_metadata, "bytes": len(main_image), "sha256": digest(main_image)},
                   "reference": {**reference_metadata, "bytes": len(reference_image), "sha256": digest(reference_image)},
                   "plaintextSelfTest": self_test_resources,
                   "playerUpdate": player_update,
                   "files": app_manifest},
        "ipa": {"filename": ipa.name, "bytes": len(ipa_bytes), "sha256": digest(ipa_bytes), "members": len(ipa_infos)},
        "liveContainerZip": {"filename": wrapper.name, "bytes": wrapper.stat().st_size,
                              "sha256": digest(wrapper.read_bytes()), "innerIpaSHA256": digest(wrapped_ipa)},
    }


def main():
    parser = argparse.ArgumentParser(description="Validate the unsigned RxProbe IPA/ZIP and write build provenance")
    parser.add_argument("--app", required=True, type=Path)
    parser.add_argument("--ipa", required=True, type=Path)
    parser.add_argument("--zip", required=True, type=Path)
    parser.add_argument("--source-revision", required=True)
    parser.add_argument("--xcode-version", required=True)
    parser.add_argument("--xcode-build", required=True)
    parser.add_argument("--sdk-version", required=True)
    parser.add_argument("--output", required=True, type=Path)
    arguments = parser.parse_args()
    try:
        manifest = verify_artifacts(arguments.app, arguments.ipa, arguments.zip,
                                    arguments.source_revision, arguments.xcode_version,
                                    arguments.xcode_build, arguments.sdk_version)
        temporary = arguments.output.with_name(arguments.output.name + ".tmp")
        try:
            temporary.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n")
            os.replace(temporary, arguments.output)
        except OSError:
            temporary.unlink(missing_ok=True)
            raise
    except (OSError, ValueError, zipfile.BadZipFile, plistlib.InvalidFileException, UnicodeDecodeError, struct.error) as error:
        print(f"RxProbe artifact verification failed: {error}", file=sys.stderr)
        return 1
    print(f"Verified RxProbe IPA, LiveContainer ZIP and provenance manifest: {arguments.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
