import json
import plistlib
import subprocess
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

import verify_artifacts


SOURCE_REVISION = "0123456789abcdef0123456789abcdef01234567"
DEPENDENCIES = (
    "/System/Library/Frameworks/UIKit.framework/UIKit",
    "/System/Library/Frameworks/Foundation.framework/Foundation",
    "/System/Library/Frameworks/UniformTypeIdentifiers.framework/UniformTypeIdentifiers",
    "/System/Library/Frameworks/CoreGraphics.framework/CoreGraphics",
    "/usr/lib/libz.1.dylib",
    "/usr/lib/libobjc.A.dylib",
)


def make_macho(file_type, commands):
    encoded = b"".join(commands)
    header = struct.pack("<IiiIIIII", 0xFEEDFACF, 0x0100000C, 0, file_type,
                         len(commands), len(encoded), 0, 0)
    return header + encoded


def command(command_type, body):
    size = 8 + len(body)
    size = (size + 7) & ~7
    return struct.pack("<II", command_type, size) + body + bytes(size - 8 - len(body))


def build_version():
    return command(0x32, struct.pack("<IIII", 2, 18 << 16, (26 << 16) | (5 << 8), 0))


def rpath(path):
    raw = path.encode() + b"\0"
    return command(0x8000001C, struct.pack("<I", 12) + raw)


def dylib_command(command_type, path):
    raw = path.encode() + b"\0"
    return command(command_type, struct.pack("<IIII", 24, 0, 0, 0) + raw)


def make_fixture(root):
    app = root / "RxProbe.app"
    framework = app / "Frameworks/RxReference.framework"
    framework.mkdir(parents=True, exist_ok=True)
    info = {
        "CFBundleIdentifier": "com.recompilex.RxProbe",
        "CFBundleExecutable": "RxProbe",
        "CFBundlePackageType": "APPL",
        "CFBundleSupportedPlatforms": ["iPhoneOS"],
        "MinimumOSVersion": "18.0",
        "UIApplicationSceneManifest": {},
    }
    (app / "Info.plist").write_bytes(plistlib.dumps(info))
    (app / "Info.plist").chmod(0o644)
    reference_info = {
        "CFBundleIdentifier": "com.recompilex.RxProbe.RxReference",
        "CFBundleExecutable": "RxReference",
        "CFBundlePackageType": "FMWK",
    }
    (framework / "Info.plist").write_bytes(plistlib.dumps(reference_info))
    (framework / "Info.plist").chmod(0o644)
    fixture = app / "RecompileX-Plaintext-CNT-self-test.cnt"
    for path in (fixture, fixture.with_name(fixture.name + ".sha256"),
                 fixture.with_name(fixture.name + ".selftest-manifest")):
        path.unlink(missing_ok=True)
    subprocess.run((sys.executable, str(Path(verify_artifacts.__file__).with_name("create-synthetic-cnt-fixture.py")),
                    str(fixture)), check=True, capture_output=True, text=True)
    fixture.with_name(fixture.name + ".sha256").unlink()
    main_commands = [build_version(), rpath("@executable_path/Frameworks")]
    main_commands.extend(dylib_command(0x0C, path) for path in DEPENDENCIES)
    main = make_macho(2, main_commands)
    reference = make_macho(6, [dylib_command(0x0D, "@rpath/RxReference.framework/RxReference"), build_version()])
    executable = app / "RxProbe"
    executable.write_bytes(main)
    executable.chmod(0o755)
    reference_executable = framework / "RxReference"
    reference_executable.write_bytes(reference)
    reference_executable.chmod(0o755)
    ipa = root / "RxProbe-unsigned.ipa"
    wrapper = root / "RxProbe-unsigned.zip"
    refresh_archives(root, app, ipa, wrapper)
    return app, ipa, wrapper


def refresh_archives(root, app, ipa, wrapper):
    executable = app / "RxProbe"
    reference_executable = app / "Frameworks/RxReference.framework/RxReference"
    with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr("Payload/", b"")
        archive.writestr("Payload/RxProbe.app/", b"")
        for path in sorted(app.rglob("*")):
            relative = path.relative_to(root).as_posix()
            if path.is_dir():
                archive.writestr("Payload/" + relative + "/", b"")
            else:
                member = "Payload/" + relative
                item = zipfile.ZipInfo(member)
                executable_mode = path in (executable, reference_executable)
                item.external_attr = ((0o100755 if executable_mode else 0o100644) << 16)
                archive.writestr(item, path.read_bytes(), compress_type=zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(wrapper, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.write(ipa, ipa.name)


def add_player_update(root, app, ipa, wrapper, image=None, extra=None, mode=0o100755, marker=b'{"format":1}\n'):
    commands = [build_version()]
    commands.extend(dylib_command(0x0C, path) for path in (
        "/System/Library/Frameworks/UIKit.framework/UIKit",
        "/System/Library/Frameworks/Foundation.framework/Foundation",
        "/System/Library/Frameworks/QuartzCore.framework/QuartzCore",
        "/usr/lib/libobjc.A.dylib"))
    entries = [("RxPlayer", image if image is not None else make_macho(2, commands), mode),
               ("RecompileXLibrary.json", marker, 0o100644)]
    if extra is not None:
        entries.append((extra, b"extra", 0o100644))
    update = app / "PlayerUpdate.zip"
    with zipfile.ZipFile(update, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data, entry_mode in entries:
            info = zipfile.ZipInfo(name)
            info.external_attr = entry_mode << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            archive.writestr(info, data)
    update.chmod(0o644)
    refresh_archives(root, app, ipa, wrapper)


def signature_image(state, file_type=2):
    commands = [build_version(), rpath("@executable_path/Frameworks")]
    commands.extend(dylib_command(0x0C, path) for path in DEPENDENCIES)
    signature = b""
    if state == "empty":
        commands.append(command(0x1D, struct.pack("<II", 0, 0)))
    else:
        code_directory = struct.pack(">IIII", 0xFADE0C02, 16, 0x20001, 0x2)
        blobs = [code_directory]
        slots = [0]
        if state == "identity-signed":
            slots.append(0x10000)
            blobs.append(struct.pack(">II", 0xFADE0B01, 8))
        blob_offset = 12 + len(slots) * 8
        indices = []
        for slot, blob in zip(slots, blobs):
            indices.append((slot, blob_offset))
            blob_offset += len(blob)
        superblob_size = blob_offset
        index_bytes = b"".join(struct.pack(">II", slot, offset) for slot, offset in indices)
        signature = struct.pack(">III", 0xFADE0CC0, superblob_size, len(indices)) + index_bytes + b"".join(blobs)
        signature_offset = 32 + sum(len(item) for item in commands) + 16
        commands.append(command(0x1D, struct.pack("<II", signature_offset, len(signature))))
    image = make_macho(file_type, commands) + signature
    return image


class RxProbeArtifactVerificationTests(unittest.TestCase):
    def test_accepts_actual_flat_ios_bundle_resource_layout(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            self.assertTrue((app / verify_artifacts.SELF_TEST_FIXTURE).is_file())
            self.assertTrue((app / verify_artifacts.SELF_TEST_MANIFEST).is_file())
            self.assertFalse((app / "Resources").exists())
            with zipfile.ZipFile(ipa) as archive:
                members = set(archive.namelist())
            self.assertIn("Payload/RxProbe.app/" + verify_artifacts.SELF_TEST_FIXTURE, members)
            self.assertIn("Payload/RxProbe.app/" + verify_artifacts.SELF_TEST_MANIFEST, members)
            verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_valid_artifact_records_binary_hashes_and_runtime_dependencies(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            manifest = verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            self.assertEqual(manifest["sourceRevision"], SOURCE_REVISION)
            self.assertEqual(manifest["bundle"]["main"]["architecture"], "arm64")
            self.assertEqual(manifest["bundle"]["main"]["codeSignatureState"], "absent")
            self.assertIn("@executable_path/Frameworks", manifest["bundle"]["main"]["runpaths"])
            self.assertEqual(manifest["bundle"]["reference"]["installName"], "@rpath/RxReference.framework/RxReference")
            self.assertEqual(manifest["bundle"]["plaintextSelfTest"][verify_artifacts.SELF_TEST_FIXTURE]["bytes"], 278880)
            self.assertEqual(manifest["bundle"]["plaintextSelfTest"][verify_artifacts.SELF_TEST_MANIFEST]["sha256"],
                             verify_artifacts.SELF_TEST_MANIFEST_SHA256)
            self.assertIn(verify_artifacts.SELF_TEST_FIXTURE, manifest["bundle"]["files"])
            self.assertIn(verify_artifacts.SELF_TEST_MANIFEST, manifest["bundle"]["files"])
            self.assertEqual(manifest["bundle"]["files"]["RxProbe"]["sha256"], verify_artifacts.digest((app / "RxProbe").read_bytes()))
            with zipfile.ZipFile(ipa) as archive:
                for resource in (verify_artifacts.SELF_TEST_FIXTURE, verify_artifacts.SELF_TEST_MANIFEST):
                    self.assertEqual(archive.read("Payload/RxProbe.app/" + resource), (app / resource).read_bytes())
            output = Path(directory) / "manifest.json"
            subprocess.run((sys.executable, str(Path(verify_artifacts.__file__).resolve()),
                            "--app", str(app), "--ipa", str(ipa), "--zip", str(wrapper),
                            "--source-revision", SOURCE_REVISION, "--xcode-version", "26.6",
                            "--xcode-build", "17F113", "--sdk-version", "26.5", "--output", str(output)),
                           check=True, capture_output=True)
            written = json.loads(output.read_text())
            self.assertEqual(written["ipa"]["sha256"], manifest["ipa"]["sha256"])
            self.assertEqual(written["toolchain"]["xcodeBuild"], "17F113")

    def test_requires_both_embedded_self_test_resources(self):
        for resource in (verify_artifacts.SELF_TEST_FIXTURE, verify_artifacts.SELF_TEST_MANIFEST):
            with self.subTest(resource=resource), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                app, ipa, wrapper = make_fixture(root)
                (app / resource).unlink()
                refresh_archives(root, app, ipa, wrapper)
                with self.assertRaisesRegex(ValueError, "embedded self-test resources"):
                    verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_changed_self_test_fixture_or_manifest(self):
        for relative in (verify_artifacts.SELF_TEST_FIXTURE, verify_artifacts.SELF_TEST_MANIFEST):
            with self.subTest(relative=relative), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                app, ipa, wrapper = make_fixture(root)
                path = app / relative
                path.write_bytes(path.read_bytes() + b"changed")
                refresh_archives(root, app, ipa, wrapper)
                with self.assertRaisesRegex(ValueError, "unexpected SHA-256"):
                    verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_flat_self_test_resource_permission_mismatch(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            app, ipa, wrapper = make_fixture(root)
            rewritten = root / "resource-mode.ipa"
            target = "Payload/RxProbe.app/" + verify_artifacts.SELF_TEST_FIXTURE
            with zipfile.ZipFile(ipa) as source, zipfile.ZipFile(rewritten, "w") as output:
                for info in source.infolist():
                    member = zipfile.ZipInfo(info.filename, info.date_time)
                    member.compress_type = info.compress_type
                    member.external_attr = info.external_attr
                    if info.filename == target:
                        member.external_attr = 0o100600 << 16
                    output.writestr(member, source.read(info.filename))
            rewritten.replace(ipa)
            with zipfile.ZipFile(wrapper, "w", zipfile.ZIP_DEFLATED) as archive:
                archive.write(ipa, ipa.name)
            with self.assertRaisesRegex(ValueError, "permissions differ"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_validates_embedded_player_update(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            app, ipa, wrapper = make_fixture(root)
            manifest = verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            self.assertIsNone(manifest["bundle"]["playerUpdate"])
            add_player_update(root, app, ipa, wrapper)
            manifest = verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            with zipfile.ZipFile(app / "PlayerUpdate.zip") as archive:
                player = archive.read("RxPlayer")
            self.assertEqual(manifest["bundle"]["playerUpdate"]["sha256"], verify_artifacts.digest(player))
            self.assertEqual(manifest["bundle"]["playerUpdate"]["codeSignatureState"], "absent")
            self.assertEqual(manifest["bundle"]["files"]["PlayerUpdate.zip"]["sha256"], manifest["bundle"]["playerUpdate"]["archiveSHA256"])

    def test_rejects_signed_or_unexpected_player_update(self):
        cases = (({"image": signature_image("ad-hoc-signed")}, "player update executable is signed"),
                 ({"extra": "Info.plist"}, "unexpected entries"),
                 ({"mode": 0o120777}, "a link or a special file"),
                 ({"mode": 0o100644}, "not marked executable"),
                 ({"marker": b'{"format":2}'}, "unsupported format"))
        for options, pattern in cases:
            with self.subTest(pattern=pattern), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                app, ipa, wrapper = make_fixture(root)
                add_player_update(root, app, ipa, wrapper, **options)
                with self.assertRaisesRegex(ValueError, pattern):
                    verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_normalizes_sdk_and_minimum_os_versions(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            info = plistlib.loads((app / "Info.plist").read_bytes())
            info["MinimumOSVersion"] = "18.0.0"
            (app / "Info.plist").write_bytes(plistlib.dumps(info))
            refresh_archives(Path(directory), app, ipa, wrapper)
            manifest = verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5.0")
            self.assertEqual(manifest["toolchain"]["sdk"], "26.5")

    def test_rejects_tampered_ipa_and_unsigned_signature_files(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            with zipfile.ZipFile(ipa) as archive:
                entries = [(item, archive.read(item)) for item in archive.infolist()]
            with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as archive:
                for item, data in entries:
                    archive.writestr(item, data + b"tampered" if item.filename.endswith("/RxProbe") else data,
                                      compress_type=zipfile.ZIP_DEFLATED)
            with self.assertRaisesRegex(ValueError, "IPA member differs from the validated app bundle: Payload/RxProbe.app/RxProbe"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as archive:
                for item, data in entries:
                    archive.writestr(item.filename, data, compress_type=zipfile.ZIP_DEFLATED)
            with self.assertRaisesRegex(ValueError, "IPA member permissions differ from the validated app bundle"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as archive:
                for item, data in entries:
                    archive.writestr(item, data, compress_type=zipfile.ZIP_DEFLATED)
                archive.writestr("Payload/RxProbe.app/_CodeSignature/CodeResources", b"signature")
            with self.assertRaisesRegex(ValueError, "file list differs"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_bad_provenance_sdk_and_runtime_path(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            with self.assertRaisesRegex(ValueError, "source revision"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, "main", "26.6", "17F113", "26.5")
            with self.assertRaisesRegex(ValueError, "SDK"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "27.0")
            (app / "RxProbe").write_bytes(make_macho(2, [build_version(), *[dylib_command(0x0C, path) for path in DEPENDENCIES]]))
            with self.assertRaisesRegex(ValueError, "embedded Frameworks"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            missing_graphics = make_macho(2, [build_version(), rpath("@executable_path/Frameworks"),
                                              *[dylib_command(0x0C, path) for path in DEPENDENCIES if "CoreGraphics" not in path]])
            (app / "RxProbe").write_bytes(missing_graphics)
            with self.assertRaisesRegex(ValueError, "CoreGraphics.framework/CoreGraphics"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_non_system_framework_and_library_install_names(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            fake_frameworks = tuple(
                path.replace("/System/Library/Frameworks/", "/private/Frameworks/")
                if "UIKit.framework" in path else path
                for path in DEPENDENCIES
            )
            (app / "RxProbe").write_bytes(make_macho(2, [build_version(), rpath("@executable_path/Frameworks"),
                                                          *[dylib_command(0x0C, path) for path in fake_frameworks]]))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "missing the linked framework dependency"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            bad_library = tuple("@rpath/evil.dylib" if path == "/usr/lib/libz.1.dylib" else path for path in DEPENDENCIES)
            (app / "RxProbe").write_bytes(make_macho(2, [build_version(), rpath("@executable_path/Frameworks"),
                                                          *[dylib_command(0x0C, path) for path in bad_library]]))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "unexpected dynamic dependency"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_unexpected_embedded_framework_layout(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            (app / "Frameworks/Unexpected.framework").mkdir()
            with self.assertRaisesRegex(ValueError, "embedded framework layout is unexpected"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_empty_code_signature_command_is_not_mistaken_for_signed_code(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            (app / "RxProbe").write_bytes(signature_image("empty"))
            refresh_archives(Path(directory), app, ipa, wrapper)
            manifest = verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            self.assertEqual(manifest["bundle"]["main"]["codeSignatureState"], "empty")

    def test_rejects_signed_macho_and_wrong_architecture(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            (app / "RxProbe").write_bytes(signature_image("ad-hoc-signed"))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "ad-hoc-signed"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            (app / "RxProbe").write_bytes(signature_image("identity-signed"))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "identity-signed"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            x86_header = struct.pack("<IiiIIIII", 0xFEEDFACF, 0x01000007, 3, 2, 0, 0, 0, 0)
            (app / "RxProbe").write_bytes(x86_header)
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "not an ARM64 Mach-O"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_malformed_signature_ranges(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            commands = [build_version(), rpath("@executable_path/Frameworks")]
            commands.extend(dylib_command(0x0C, path) for path in DEPENDENCIES)
            commands.append(command(0x1D, struct.pack("<II", 0xFFFFFFF0, 20)))
            (app / "RxProbe").write_bytes(make_macho(2, commands))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "out-of-bounds LC_CODE_SIGNATURE"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            commands = [build_version(), rpath("@executable_path/Frameworks")]
            commands.extend(dylib_command(0x0C, path) for path in DEPENDENCIES)
            signature_offset = 32 + sum(len(item) for item in commands) + 16
            commands.append(command(0x1D, struct.pack("<II", signature_offset, 12)))
            (app / "RxProbe").write_bytes(make_macho(2, commands) + bytes(12))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "malformed embedded code signature superblob"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            commands = [build_version(), rpath("@executable_path/Frameworks")]
            commands.extend(dylib_command(0x0C, path) for path in DEPENDENCIES)
            commands.extend((command(0x1D, struct.pack("<II", 0, 0)), command(0x1D, struct.pack("<II", 0, 0))))
            (app / "RxProbe").write_bytes(make_macho(2, commands))
            refresh_archives(Path(directory), app, ipa, wrapper)
            with self.assertRaisesRegex(ValueError, "duplicate LC_CODE_SIGNATURE"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")

    def test_rejects_unsafe_archive_and_nonmatching_wrapper(self):
        with tempfile.TemporaryDirectory() as directory:
            app, ipa, wrapper = make_fixture(Path(directory))
            with zipfile.ZipFile(ipa, "w") as archive:
                archive.writestr("../escape", b"bad")
            with self.assertRaisesRegex(ValueError, "unsafe or duplicate ZIP member"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")
            app, ipa, wrapper = make_fixture(Path(directory))
            with zipfile.ZipFile(wrapper, "w") as archive:
                archive.writestr(ipa.name, b"different")
            with self.assertRaisesRegex(ValueError, "byte-for-byte"):
                verify_artifacts.verify_artifacts(app, ipa, wrapper, SOURCE_REVISION, "26.6", "17F113", "26.5")


if __name__ == "__main__":
    unittest.main()
