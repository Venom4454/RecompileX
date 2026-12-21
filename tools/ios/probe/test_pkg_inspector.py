import errno
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HOST = None
TITLE_ID = "PPSA02530"
CONTENT_ID = "UP0102-PPSA02530_00-PRAGMATA00000000"
sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "tools" / "tests"))
import test_unwrap_self as unwrap_fixtures


def be32(value):
    return struct.pack(">I", value)


def be64(value):
    return struct.pack(">Q", value)


def le32(value):
    return struct.pack("<I", value)


def le64(value):
    return struct.pack("<Q", value)


def build_cnt(files=None, content_type=0x20, content_flags=0, encrypted=False, content_id=CONTENT_ID,
              metas_descriptors=0, table_offset=0x5A0, prefix_system_records=0):
    files = files or {"sce_sys/param.json": b'{"titleId":"PPSA02530","contentVersion":"01.02"}'}
    names = bytearray(b"\0")
    records = []
    for name in files:
        records.append((name, len(names)))
        names.extend(name.encode("utf-8") + b"\0")
    system_ids = (0x0001, 0x0010, 0x0020, 0x0080)
    if prefix_system_records < 0 or prefix_system_records > len(system_ids):
        raise ValueError("unsupported synthetic system record count")
    count = len(files) + 1 + metas_descriptors + prefix_system_records
    table_bytes = count * 0x20
    payload_offset = table_offset + table_bytes
    file_offsets = {}
    names_offset = payload_offset
    payload_offset += len(names)
    payload = bytearray(names)
    for name, data in files.items():
        file_offsets[name] = payload_offset
        payload.extend(data)
        payload_offset += len(data)
    header = bytearray(0x5A0)
    header[:4] = b"\x7fCNT"
    header[0x10:0x14] = be32(count)
    header[0x18:0x1c] = be32(table_offset)
    body_offset = 0x2000 if metas_descriptors else table_offset + table_bytes
    header[0x20:0x28] = be64(body_offset)
    header[0x28:0x30] = be64(payload_offset - body_offset)
    header[0x40:0x40 + len(content_id)] = content_id.encode("ascii")
    header[0x70:0x74] = be32(0)
    header[0x74:0x78] = be32(content_type)
    header[0x78:0x7c] = be32(content_flags)
    table = bytearray()
    for entry_id in system_ids[:prefix_system_records]:
        table += be32(entry_id) + bytes(28)
    for _ in range(metas_descriptors):
        table += be32(0x0100) + be32(0) + be32(0x60000000) + be32(0)
        table += be32(table_offset) + be32(table_bytes) + bytes(8)
    table += be32(0x0200) + be32(0) + be32(0) + be32(0) + be32(names_offset) + be32(len(names)) + bytes(8)
    for name, name_offset in records:
        data = files[name]
        table += be32(0x1000 + len(table) // 0x20) + be32(name_offset)
        table += be32(0x80000000 if encrypted else 0) + be32(0)
        table += be32(file_offsets[name]) + be32(len(data)) + bytes(8)
    return bytes(header + bytes(table_offset - 0x5A0) + table + payload)


def build_fih(cnt, signed=0, pfs_size=0x1000, cnt_offset=None):
    cnt_offset = 0x11000 if cnt_offset is None else cnt_offset
    header = bytearray(0x10000)
    header[:4] = b"\x7fFIH"
    header[5] = signed
    header[6:8] = b"\x01\x00"
    header[0x10:0x18] = le64(0x10000)
    header[0x18:0x20] = le64(pfs_size)
    header[0x58:0x60] = le64(cnt_offset)
    return bytes(header), cnt


def write_pkg(path, cnt=None, signed=0, content_type=0x20, content_flags=0, pfs_size=0x1000, cnt_offset=None):
    container = build_cnt(content_type=content_type, content_flags=content_flags) if cnt is None else cnt
    header, _ = build_fih(container, signed, pfs_size, cnt_offset)
    offset = 0x11000 if cnt_offset is None else cnt_offset
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("wb") as target:
        target.write(header)
        target.truncate(offset)
        target.seek(offset)
        target.write(container)
    return container


def write_lih(path, cnt):
    fih_offset = 0x1000
    fih_size = 0x10000
    cnt_offset = fih_offset + fih_size + 0x1000
    data = bytearray(cnt_offset + len(cnt))
    data[:4] = b"\x7fLIH"
    data[16:20] = le32(fih_offset)
    data[32:40] = le64(0x1000)
    data[40:48] = le64(fih_size)
    data[48:56] = le64(cnt_offset)
    data[56:64] = le64(len(cnt))
    data[64:72] = le64(cnt_offset + len(cnt))
    inner = bytearray(fih_size)
    inner[:4] = b"\x7fFIH"
    inner[5] = 0x80
    inner[0x10:0x18] = le64(fih_offset + fih_size)
    inner[0x18:0x20] = le64(0x1000)
    data[fih_offset:fih_offset + fih_size] = inner
    data[cnt_offset:] = cnt
    path.write_bytes(data)


def run(*args):
    return subprocess.run([HOST, *map(str, args)], capture_output=True, text=True)


def supported_self():
    return unwrap_fixtures.build_container(unwrap_fixtures.default_segments(),
                                           unwrap_fixtures.default_records(),
                                           unwrap_fixtures.default_payloads())


def generate_self_test_fixture(path):
    generator = Path(__file__).with_name("create-synthetic-cnt-fixture.py")
    result = subprocess.run([sys.executable, str(generator), str(path)], capture_output=True, text=True)
    if result.returncode != 0:
        raise RuntimeError(result.stderr)
    return json.loads(result.stdout)


class PkgInspectorTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.source = self.root / "no-extension"
        self.output = self.root / "metadata-out"

    def tearDown(self):
        self.temp.cleanup()

    def test_embedded_fixture_generator_is_deterministic_and_refuses_overwrite(self):
        first = self.root / "first.cnt"
        second = self.root / "second.cnt"
        first_info = generate_self_test_fixture(first)
        second_info = generate_self_test_fixture(second)
        self.assertEqual(first.read_bytes(), second.read_bytes())
        self.assertEqual(first.with_name(first.name + ".selftest-manifest").read_bytes(),
                         second.with_name(second.name + ".selftest-manifest").read_bytes())
        self.assertEqual(first_info["fixtureSha256"], hashlib.sha256(first.read_bytes()).hexdigest())
        self.assertEqual(first_info["selfTestManifestSha256"],
                         hashlib.sha256(first.with_name(first.name + ".selftest-manifest").read_bytes()).hexdigest())
        refused = subprocess.run([sys.executable, str(Path(__file__).with_name("create-synthetic-cnt-fixture.py")), str(first)],
                                 capture_output=True, text=True)
        self.assertNotEqual(refused.returncode, 0)
        self.assertEqual(first.read_bytes(), second.read_bytes())

    def test_fixture_generator_regenerates_existing_build_outputs_explicitly(self):
        first = self.root / "first.cnt"
        reference = self.root / "reference.cnt"
        generate_self_test_fixture(first)
        generate_self_test_fixture(reference)
        sidecars = (first.with_name(first.name + ".sha256"),
                    first.with_name(first.name + ".selftest-manifest"))
        first.write_bytes(b"stale fixture")
        sidecars[0].write_bytes(b"stale member manifest")
        sidecars[1].write_bytes(b"stale self-test manifest")
        result = subprocess.run([sys.executable, str(Path(__file__).with_name("create-synthetic-cnt-fixture.py")),
                                 "--replace-existing", str(first)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(first.read_bytes(), reference.read_bytes())
        for sidecar in sidecars:
            reference_sidecar = reference.with_name(reference.name + sidecar.name[len(first.name):])
            self.assertEqual(sidecar.read_bytes(), reference_sidecar.read_bytes())

    def test_offline_plaintext_self_test_passes_repeatedly_and_cleans_private_output(self):
        fixture = self.root / "self-test.cnt"
        generated = generate_self_test_fixture(fixture)
        manifest = fixture.with_name(fixture.name + ".selftest-manifest")
        for _ in range(2):
            result = run("self-test", fixture, manifest, self.root)
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(result.stdout)
            self.assertTrue(report["passed"])
            self.assertTrue(report["manifestIntegrity"])
            self.assertTrue(report["sourceIntegrity"])
            self.assertEqual(report["declaredEntryCount"], 6)
            self.assertEqual(report["parsedEntryCount"], 6)
            self.assertEqual(report["parsedProtectedEntryCount"], 0)
            self.assertEqual(report["extractedFileCount"], 4)
            self.assertEqual(len(report["files"]), 4)
            self.assertTrue(all(item["verified"] and item["expectedSHA256"] == item["actualSHA256"]
                                for item in report["files"]))
            self.assertTrue(report["directoryStructureValid"])
            self.assertTrue(report["preliminaryExecutableCandidate"])
            self.assertTrue(report["gameInputEligible"])
            self.assertTrue(report["eligibilityConsistent"])
            self.assertFalse(report["fullConversionReady"])
            self.assertEqual(report["executableCompatibility"], "candidate")
            self.assertIn("directory structure and bounded SELF/x86-64 ELF header checks pass",
                          report["directoryValidationDiagnostic"])
            self.assertTrue(report["cleanupSucceeded"])
            self.assertEqual(report["actualSourceSHA256"], generated["fixtureSha256"])
            self.assertEqual({item["path"] for item in report["files"]}, {
                "eboot.bin", "fixture/chunked.bin", "fixture/readme.txt", "sce_sys/param.json"
            })
            self.assertFalse(any(self.root.glob("RecompileX-Plaintext-CNT-SelfTest-*")))

    def test_self_test_verifies_every_file_when_title_eligibility_assertion_fails(self):
        fixture = self.root / "self-test.cnt"
        generated = generate_self_test_fixture(fixture)
        manifest = fixture.with_name(fixture.name + ".selftest-manifest")
        result = run("self-test-title-mismatch", fixture, manifest, self.root)
        self.assertEqual(result.returncode, 1, result.stderr)
        report = json.loads(result.stdout)
        self.assertFalse(report["passed"])
        self.assertTrue(report["sourceIntegrity"])
        self.assertTrue(report["manifestIntegrity"])
        self.assertEqual(report["declaredEntryCount"], 6)
        self.assertEqual(report["parsedEntryCount"], 6)
        self.assertEqual(report["extractedFileCount"], 4)
        self.assertTrue(report["directoryStructureValid"])
        self.assertFalse(report["preliminaryExecutableCandidate"])
        self.assertFalse(report["gameInputEligible"])
        self.assertTrue(report["eligibilityConsistent"])
        self.assertFalse(report["fullConversionReady"])
        self.assertEqual(report["executableCompatibility"], "not-checked")
        self.assertIn("game title ID does not match", report["directoryValidationDiagnostic"])
        self.assertTrue(all(item["verified"] and item["expectedSHA256"] == item["actualSHA256"]
                            for item in report["files"]))
        self.assertEqual({item["path"] for item in report["files"]}, set(generated["members"]))
        self.assertIn("folder-input eligibility", report["diagnostic"])
        self.assertTrue(report["cleanupSucceeded"])
        self.assertFalse(any(self.root.glob("RecompileX-Plaintext-CNT-SelfTest-*")))

    def test_self_test_scratch_replacement_is_preserved_and_cleanup_is_not_claimed(self):
        fixture = self.root / "self-test.cnt"
        generate_self_test_fixture(fixture)
        manifest = fixture.with_name(fixture.name + ".selftest-manifest")
        result = run("self-test-scratch-replacement", fixture, manifest, self.root)
        self.assertEqual(result.returncode, 1, result.stderr)
        report = json.loads(result.stdout)
        self.assertFalse(report["passed"])
        self.assertFalse(report["cleanupSucceeded"])
        self.assertIn("private scratch directory identity changed", report["diagnostic"])
        replacements = list(self.root.glob("RecompileX-Plaintext-CNT-SelfTest-*/replacement.txt"))
        self.assertEqual(len(replacements), 1)
        self.assertEqual(replacements[0].read_text(), "preserve")
        moved = list(self.root.glob("RecompileX-Plaintext-CNT-SelfTest-*.moved"))
        self.assertEqual(len(moved), 1)
        shutil.rmtree(replacements[0].parent)
        shutil.rmtree(moved[0])

    def test_descriptor_anchored_extraction_supports_temporary_and_documents_roots_repeatedly(self):
        generate_self_test_fixture(self.source)
        roots = (self.root / "temporary-root", self.root / "Documents")
        for root in roots:
            root.mkdir()
            for iteration in range(2):
                name = f"extraction-{iteration}"
                result = run("extract-anchor", self.source, root, name)
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                self.assertEqual(report["files"], 4)
                self.assertTrue(report["directoryStructureValid"])
                self.assertFalse(report["fullConversionReady"])
                self.assertEqual(report["output"], str(root / name))
                self.assertEqual(report["descriptorCountBefore"], report["descriptorCountAfter"])
                self.assertTrue((root / name / "sce_sys/param.json").is_file())

    def test_descriptor_anchor_succeeds_when_strict_ancestor_walk_rejects_alias(self):
        self.source.write_bytes(build_cnt(files={"sce_sys/param.json": b'{"titleId":"PPSA02530"}', "payload.txt": b"safe"}))
        managed = self.root / "managed"
        managed.mkdir()
        alias = self.root / "trusted-system-alias"
        alias.symlink_to(self.root, target_is_directory=True)
        aliased_root = alias / "managed"
        strict = run("extract", self.source, aliased_root / "strict-output")
        self.assertNotEqual(strict.returncode, 0)
        self.assertIn("symbolic-link component", strict.stderr)
        anchored = run("extract-anchor", self.source, aliased_root, "anchored-output")
        self.assertEqual(anchored.returncode, 0, anchored.stderr)
        self.assertEqual((managed / "anchored-output/payload.txt").read_bytes(), b"safe")

    def test_descriptor_anchor_rejects_untrusted_symlink_and_identity_mismatch(self):
        self.source.write_bytes(build_cnt(files={"data.bin": b"safe"}))
        first = self.root / "first-root"
        second = self.root / "second-root"
        first.mkdir()
        second.mkdir()
        linked = self.root / "linked-root"
        linked.symlink_to(first, target_is_directory=True)
        symlink = run("extract-anchor", self.source, first, "out", "mismatch", linked)
        self.assertNotEqual(symlink.returncode, 0)
        self.assertIn("open OS-provided application directory directly", symlink.stderr)
        self.assertIn("trusted application anchor established=no", symlink.stderr)
        mismatch = run("extract-anchor", self.source, first, "out", "mismatch", second)
        self.assertNotEqual(mismatch.returncode, 0)
        self.assertIn("identity does not match", mismatch.stderr)
        self.assertIn("trusted application anchor established=no", mismatch.stderr)
        self.assertFalse((first / "out").exists())
        self.assertFalse((second / "out").exists())

    def test_descriptor_anchor_replacement_aborts_and_cleans_only_pinned_directory(self):
        self.source.write_bytes(build_cnt(files={"large.bin": bytes(20000)}))
        root = self.root / "Documents"
        root.mkdir()
        result = run("extract-anchor", self.source, root, "new-output", "replace")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("extraction stage source and output identity verification", result.stderr)
        self.assertIn("application directory no longer names the retained directory", result.stderr)
        self.assertIn("trusted application anchor established=yes", result.stderr)
        self.assertFalse((root / "new-output").exists())
        backup = self.root / "Documents.original"
        self.assertTrue(backup.is_dir())
        self.assertEqual(list(backup.glob("*.rxpkg-stage-*")), [])
        self.assertEqual(list(root.iterdir()), [])

    def test_descriptor_anchor_preserves_racing_destination_and_cleans_stage(self):
        self.source.write_bytes(build_cnt(files={"large.bin": bytes(20000)}))
        root = self.root / "Documents"
        root.mkdir()
        result = run("extract-anchor", self.source, root, "raced-output", "destination")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("without replacing", result.stderr)
        self.assertEqual((root / "raced-output/preserve.txt").read_text(), "preserve")
        self.assertEqual(list(root.glob("*.rxpkg-stage-*")), [])

    def test_descriptor_anchor_cancellation_cleans_stage(self):
        self.source.write_bytes(build_cnt(files={"large.bin": bytes(20000)}))
        root = self.root / "temporary"
        root.mkdir()
        result = run("extract-anchor", self.source, root, "cancelled", "cancel")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("cancel", result.stderr)
        self.assertFalse((root / "cancelled").exists())
        self.assertEqual(list(root.glob("*.rxpkg-stage-*")), [])

    def test_offline_plaintext_self_test_rejects_corrupted_source_and_cleans_output(self):
        fixture = self.root / "self-test.cnt"
        generate_self_test_fixture(fixture)
        manifest = fixture.with_name(fixture.name + ".selftest-manifest")
        corrupted = self.root / "corrupted.cnt"
        data = bytearray(fixture.read_bytes())
        data[-1] ^= 0x80
        corrupted.write_bytes(data)
        result = run("self-test", corrupted, manifest, self.root)
        self.assertNotEqual(result.returncode, 0)
        report = json.loads(result.stdout)
        self.assertFalse(report["passed"])
        self.assertTrue(report["manifestIntegrity"])
        self.assertFalse(report["sourceIntegrity"])
        self.assertIn("source fixture SHA-256 mismatch", report["diagnostic"])
        self.assertTrue(report["cleanupSucceeded"])
        self.assertFalse(any(self.root.glob("RecompileX-Plaintext-CNT-SelfTest-*")))

    def test_offline_plaintext_self_test_rejects_manifest_digest_mismatch(self):
        fixture = self.root / "self-test.cnt"
        generate_self_test_fixture(fixture)
        manifest = fixture.with_name(fixture.name + ".selftest-manifest")
        manifest.write_bytes(manifest.read_bytes() + b"\n")
        result = run("self-test", fixture, manifest, self.root)
        self.assertNotEqual(result.returncode, 0)
        report = json.loads(result.stdout)
        self.assertFalse(report["passed"])
        self.assertFalse(report["manifestIntegrity"])
        self.assertIn("manifest SHA-256 mismatch", report["diagnostic"])
        self.assertTrue(report["cleanupSucceeded"])

    def test_offline_plaintext_self_test_cancels_and_cleans_private_output(self):
        fixture = self.root / "self-test.cnt"
        generate_self_test_fixture(fixture)
        manifest = fixture.with_name(fixture.name + ".selftest-manifest")
        result = run("self-test-cancel", fixture, manifest, self.root)
        self.assertEqual(result.returncode, 4, result.stderr)
        report = json.loads(result.stdout)
        self.assertFalse(report["passed"])
        self.assertTrue(report["cancelled"])
        self.assertTrue(report["cleanupSucceeded"])
        self.assertIn("cancel", report["diagnostic"])
        self.assertFalse(any(self.root.glob("RecompileX-Plaintext-CNT-SelfTest-*")))

    def test_trusted_system_alias_resolution_accepts_relative_and_absolute_ios_targets(self):
        canonical_root = self.root / "canonical-private"
        cases = (
            ("/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/tmp", "private/var"),
            ("/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/tmp", "/private/var"),
            ("/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/Documents", "/private/var"),
            ("/tmp/RxProbe", "private/tmp"),
            ("/tmp/RxProbe", "/private/tmp"),
            ("/tmp/RxProbe", "private/var/tmp"),
            ("/tmp/RxProbe", "/private/var/tmp"),
        )
        for alias_path, target in cases:
            with self.subTest(alias_path=alias_path, target=target):
                result = json.loads(run("resolve-sandbox-alias", alias_path, target, canonical_root).stdout)
                expected = canonical_root / Path(alias_path).relative_to("/")
                if alias_path.startswith("/tmp/") and target.endswith("var/tmp"):
                    expected = canonical_root / "var" / "tmp" / Path(alias_path).relative_to("/tmp")
                self.assertTrue(result["trustedAliasResolved"])
                self.assertEqual(Path(result["path"]), expected)

    def test_canonical_application_temporary_and_documents_roots_need_no_alias(self):
        canonical_root = self.root / "canonical-private"
        for path in (
            "/private/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/tmp",
            "/private/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/Documents",
        ):
            with self.subTest(path=path):
                result = json.loads(run("resolve-sandbox-alias", path, "", canonical_root).stdout)
                self.assertFalse(result["trustedAliasResolved"])
                self.assertEqual(Path(result["path"]), Path(path))

    def test_untrusted_system_alias_targets_are_not_resolved(self):
        canonical_root = self.root / "canonical-private"
        for target in ("../../private/var", "/external/var", "private/var/../tmp", "private/various"):
            with self.subTest(target=target):
                result = json.loads(run("resolve-sandbox-alias", "/var/mobile/Containers", target, canonical_root).stdout)
                self.assertFalse(result["trustedAliasResolved"])
                self.assertEqual(result["path"], "/var/mobile/Containers")

    def test_extraction_after_safe_alias_resolution_preserves_file_digests(self):
        payload = bytes(range(251)) * 32
        self.source.write_bytes(build_cnt(files={"fixture.bin": payload}))
        canonical_root = self.root / "canonical-private"
        parent_suffix = Path("var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/tmp")
        (canonical_root / parent_suffix).mkdir(parents=True)
        alias_parent = "/var/mobile/Containers/Data/Application/00000000-0000-0000-0000-000000000001/tmp"
        for index, target in enumerate(("private/var", "/private/var")):
            with self.subTest(target=target):
                output_name = f"extracted-{index}"
                result = run("extract-sandbox-alias", self.source, alias_parent, target, canonical_root, output_name)
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                self.assertTrue(report["trustedAliasResolved"])
                output = Path(report["output"])
                self.assertEqual(hashlib.sha256((output / "fixture.bin").read_bytes()).digest(),
                                 hashlib.sha256(payload).digest())
                self.assertEqual(list(output.parent.glob(output.name + ".rxpkg-stage-*")), [])

    def test_output_parent_diagnostics_classify_missing_and_non_directory_components(self):
        self.source.write_bytes(build_cnt(files={"data.bin": b"payload"}))
        missing = self.root / "missing-parent" / "child" / "metadata-out"
        missing_result = run("extract", self.source, missing)
        self.assertNotEqual(missing_result.returncode, 0)
        self.assertIn("missing directory", missing_result.stderr)
        self.assertIn("missing-parent", missing_result.stderr)
        self.assertIn("errno " + str(errno.ENOENT), missing_result.stderr)
        self.assertRegex(missing_result.stderr, r"trusted sandbox alias resolved=(?:yes|no)")
        not_directory = self.root / "not-a-directory"
        not_directory.write_text("file")
        invalid_result = run("extract", self.source, not_directory / "child" / "metadata-out")
        self.assertNotEqual(invalid_result.returncode, 0)
        self.assertIn("non-directory component", invalid_result.stderr)
        self.assertIn("not-a-directory", invalid_result.stderr)
        self.assertIn("errno " + str(errno.ENOTDIR), invalid_result.stderr)
        for alias_resolved in ("0", "1"):
            permission_result = run("format-path-error", errno.EACCES, "0",
                                    "00000000-0000-0000-0000-000000000001", alias_resolved)
            self.assertIn("permission failure", permission_result.stdout)
            expected_alias = "yes" if alias_resolved == "1" else "no"
            self.assertIn(f"trusted sandbox alias resolved={expected_alias}", permission_result.stdout)
            self.assertNotIn("00000000-0000-0000-0000-000000000001", permission_result.stdout)

    def inspect(self):
        result = run("inspect", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_inspects_fih_metadata_without_calling_payload_convertible(self):
        write_pkg(self.source)
        result = self.inspect()
        self.assertEqual(result["format"], "PS5 finalized PKG")
        self.assertEqual(result["metadata"], "accessible")
        self.assertEqual(result["payload"], "unsupported")
        self.assertEqual(result["titleId"], TITLE_ID)
        self.assertEqual(result["contentId"], CONTENT_ID)
        self.assertEqual(result["version"], "01.02")
        self.assertEqual(result["contentClass"], "base-game")
        self.assertEqual(result["declaredEntryCount"], 2)
        self.assertEqual(result["parsedEntryCount"], 2)
        self.assertTrue(result["publicHeaderMetadataReadable"])
        self.assertTrue(result["entryTableValidated"])
        self.assertEqual(result["parsedProtectedEntryCount"], 0)
        self.assertIsNone(result["entryDiagnostic"])

    def test_valid_names_table_record_is_outside_the_entry_table(self):
        write_pkg(self.source)
        result = self.inspect()
        self.assertEqual(result["metadata"], "accessible")
        self.assertEqual(result["declaredEntryCount"], result["parsedEntryCount"])
        self.assertEqual(result["entries"], 2)

    def test_inspects_metadata_only_container(self):
        self.source.write_bytes(build_cnt())
        result = self.inspect()
        self.assertEqual(result["format"], "PS5 CNT metadata container")
        self.assertEqual(result["payload"], "not-present")
        self.assertIn("metadata-only", result["diagnostic"])

    def test_recognizes_ps4_by_content_metadata(self):
        self.source.write_bytes(build_cnt(content_type=0x1A))
        result = self.inspect()
        self.assertEqual(result["format"], "PS4 PKG")
        self.assertEqual(result["state"], "unsupported")

    def test_classifies_update_and_dlc_from_reviewed_metadata(self):
        self.source.write_bytes(build_cnt(content_type=0x20, content_flags=0x00100000))
        self.assertEqual(self.inspect()["contentClass"], "update")
        self.source.write_bytes(build_cnt(content_type=0x21))
        self.assertEqual(self.inspect()["contentClass"], "dlc")

    def test_signature_mode_does_not_claim_payload_encryption(self):
        write_pkg(self.source, signed=0x80)
        result = self.inspect()
        self.assertEqual(result["metadata"], "accessible")
        self.assertEqual(result["payload"], "unsupported")
        self.assertTrue(result["publicHeaderMetadataReadable"])
        self.assertTrue(result["entryTableValidated"])
        self.assertEqual(result["signatureMode"], 0x80)
        self.assertIn("does not prove PFS encryption", result["diagnostic"])
        self.source.write_bytes(build_cnt(encrypted=True))
        result = self.inspect()
        self.assertEqual(result["metadata"], "protected")
        self.assertEqual(result["payload"], "not-present")
        self.assertTrue(result["publicHeaderMetadataReadable"])
        self.assertTrue(result["entryTableValidated"])
        self.assertEqual(result["parsedProtectedEntryCount"], 1)

    def test_public_metadata_and_validated_table_remain_visible_with_protected_entries(self):
        files = {"sce_sys/param.json": b'{"titleId":"PPSA02530","contentVersion":"01.200.000"}',
                 "secure.bin": b"0123456789abcdef"}
        container = bytearray(build_cnt(files=files, metas_descriptors=1, table_offset=0x3560))
        protected_record = 0x3560 + 3 * 0x20
        container[protected_record + 8:protected_record + 12] = be32(0x80000000)
        write_pkg(self.source, cnt=container)
        info = self.inspect()
        self.assertEqual(info["state"], "protected")
        self.assertEqual(info["metadata"], "protected")
        self.assertEqual(info["payload"], "unsupported")
        self.assertTrue(info["publicHeaderMetadataReadable"])
        self.assertTrue(info["entryTableValidated"])
        self.assertEqual(info["parsedProtectedEntryCount"], 1)
        self.assertEqual(info["declaredEntryCount"], 4)
        self.assertEqual(info["parsedEntryCount"], 4)
        self.assertEqual(info["titleId"], TITLE_ID)
        self.assertEqual(info["contentId"], CONTENT_ID)
        self.assertEqual(info["version"], "01.200.000")
        self.assertIn("public header metadata is readable", info["diagnostic"])
        self.assertIn("1 parsed entry is marked protected", info["diagnostic"])
        self.source.write_bytes(container)
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("only an accessible PS5 CNT metadata container", result.stderr)
        self.assertFalse(self.output.exists())

    def test_recognizes_patch_image(self):
        write_lih(self.source, build_cnt(content_type=0x20, content_flags=0x00200000))
        result = self.inspect()
        self.assertEqual(result["format"], "PS5 patch PKG")
        self.assertEqual(result["contentClass"], "update")
        self.assertEqual(result["payload"], "unsupported")

    def test_ordinary_and_unknown_formats(self):
        for signature in (b"PK\x03\x04", b"7z\xbc\xaf\x27\x1c", b"\x1f\x8b",
                          b"Rar!\x1a\x07\x00", b"\xfd7zXZ\x00", b"\x28\xb5\x2f\xfd", b"BZh9"):
            with self.subTest(signature=signature):
                self.source.write_bytes(signature + bytes(300))
                self.assertEqual(self.inspect()["format"], "ordinary archive")
        tar = bytearray(512)
        tar[257:262] = b"ustar"
        self.source.write_bytes(tar)
        self.assertEqual(self.inspect()["format"], "ordinary archive")
        self.source.write_bytes(b"unknown-data")
        self.assertEqual(self.inspect()["format"], "unknown")
        self.assertEqual(self.inspect()["state"], "unsupported")

    def test_truncated_fih_and_cnt_are_incomplete_or_malformed(self):
        self.source.write_bytes(b"\x7fFIH" + bytes(40))
        self.assertEqual(self.inspect()["state"], "incomplete")
        self.source.write_bytes(b"\x7fCNT" + bytes(20))
        self.assertEqual(self.inspect()["state"], "incomplete")
        truncated = bytearray(0x5A0)
        truncated[:4] = b"\x7fCNT"
        truncated[0x10:0x14] = be32(1)
        truncated[0x18:0x1C] = be32(0x5A0)
        truncated[0x40:0x40 + len(CONTENT_ID)] = CONTENT_ID.encode("ascii")
        self.source.write_bytes(truncated)
        info = self.inspect()
        self.assertEqual(info["state"], "incomplete")
        self.assertEqual(info["declaredEntryCount"], 1)
        self.assertEqual(info["parsedEntryCount"], 0)

    def test_declared_payload_out_of_bounds_and_overflow_are_rejected(self):
        header = bytearray(0x10000)
        header[:4] = b"\x7fFIH"
        header[5] = 0
        header[0x10:0x18] = le64((1 << 64) - 32)
        header[0x18:0x20] = le64(0x1000)
        self.source.write_bytes(header)
        self.assertEqual(self.inspect()["state"], "malformed")
        write_pkg(self.source, pfs_size=0x100000)
        self.assertEqual(self.inspect()["state"], "incomplete")
        container = bytearray(build_cnt())
        container[0x20:0x28] = be64((1 << 64) - 2)
        container[0x28:0x30] = be64(8)
        self.source.write_bytes(container)
        self.assertEqual(self.inspect()["state"], "malformed")

    def test_metadata_table_and_payload_segment_overlaps_are_rejected(self):
        container = bytearray(build_cnt())
        table = 0x5A0
        container[table + 0x20 + 16:table + 0x20 + 20] = be32(table)
        container[0x20:0x28] = be64(table)
        container[0x28:0x30] = be64(len(container) - table)
        write_pkg(self.source, cnt=container)
        info = self.inspect()
        self.assertEqual(info["state"], "unsupported")
        self.assertEqual(info["metadata"], "unsupported")
        self.assertTrue(info["publicHeaderMetadataReadable"])
        self.assertFalse(info["entryTableValidated"])
        self.assertIn("non-structural CNT entry data range intersects the CNT entry table", info["diagnostic"])
        self.assertEqual(info["entryDiagnostic"]["rule"],
                         "non-structural CNT entry data range intersects the CNT entry table")
        partial = bytearray(build_cnt(files={f"assets/{index}.bin": bytes([index]) for index in range(4)}))
        table_bytes = 5 * 0x20
        partial[0x20:0x28] = be64(0x5A0)
        partial[0x28:0x30] = be64(len(partial) - 0x5A0)
        partial_record = 0x5A0 + 0x20
        partial[partial_record + 16:partial_record + 20] = be32(0x5A0 + 0x10)
        partial[partial_record + 20:partial_record + 24] = be32(table_bytes // 2)
        write_pkg(self.source, cnt=partial)
        partial_info = self.inspect()
        self.assertEqual(partial_info["state"], "unsupported")
        self.assertIn("non-structural CNT entry data range intersects", partial_info["diagnostic"])
        self.source.write_bytes(container)
        metadata_only = self.inspect()
        self.assertEqual(metadata_only["format"], "PS5 CNT metadata container")
        self.assertEqual(metadata_only["state"], "unsupported")
        self.assertEqual(metadata_only["titleId"], TITLE_ID)
        self.assertEqual(metadata_only["contentId"], CONTENT_ID)
        write_pkg(self.source, pfs_size=0x1100)
        self.assertEqual(self.inspect()["state"], "malformed")
        write_lih(self.source, build_cnt())
        with self.source.open("r+b") as package:
            package.seek(0x1000 + 0x10)
            package.write(le64(0x10000))
        self.assertEqual(self.inspect()["state"], "malformed")
        write_lih(self.source, build_cnt())
        with self.source.open("r+b") as package:
            package.seek(56)
            package.write(le64(0x5A0))
        self.assertEqual(self.inspect()["state"], "malformed")
        write_lih(self.source, build_cnt())
        with self.source.open("r+b") as package:
            package.seek(64)
            package.write(le64(0x1000))
            package.write(le64(0x100))
        self.assertEqual(self.inspect()["state"], "malformed")

    def test_detailed_cnt_overlap_diagnostic_keeps_prior_metadata_and_counts(self):
        files = {f"assets/{index}.bin": bytes([index]) for index in range(4)}
        container = bytearray(build_cnt(files=files))
        table = 0x5A0
        failing_index = 4
        record = table + failing_index * 0x20
        container[record + 8:record + 12] = be32(0x1234)
        container[record + 12:record + 16] = be32(0x5678)
        container[record + 16:record + 20] = be32(table)
        container[0x20:0x28] = be64(table)
        container[0x28:0x30] = be64(len(container) - table)
        write_pkg(self.source, cnt=container)
        info = self.inspect()
        self.assertEqual(info["format"], "PS5 finalized PKG")
        self.assertEqual(info["state"], "unsupported")
        self.assertEqual(info["titleId"], TITLE_ID)
        self.assertEqual(info["contentId"], CONTENT_ID)
        self.assertEqual(info["contentClass"], "base-game")
        self.assertEqual(info["version"], "")
        self.assertEqual(info["declaredEntryCount"], 5)
        self.assertEqual(info["parsedEntryCount"], 4)
        self.assertEqual(info["entries"], 4)
        detail = info["entryDiagnostic"]
        self.assertEqual(detail["declaredCount"], 5)
        self.assertEqual(detail["parsedCount"], 4)
        self.assertEqual(detail["index"], failing_index)
        self.assertEqual(detail["id"], 0x1004)
        self.assertEqual(detail["flags1"], 0x1234)
        self.assertEqual(detail["flags2"], 0x5678)
        self.assertEqual(detail["entryOffset"], table)
        self.assertEqual(detail["cntOffset"], 0x11000)
        self.assertEqual(detail["tableStart"], 0x11000 + table)
        self.assertGreater(detail["tableEnd"], detail["tableStart"])
        self.assertEqual(detail["absoluteStart"], 0x11000 + table)
        self.assertIn("declared_body=[0x", info["diagnostic"])
        self.assertIn("declared_entries=5", info["diagnostic"])
        self.assertIn("successfully_parsed_entries=4", info["diagnostic"])
        self.assertIn("failing_index_0_based=4", info["diagnostic"])
        self.assertIn("entry_id=0x1004", info["diagnostic"])
        self.assertIn("flags1=0x1234", info["diagnostic"])
        self.assertIn("flags2=0x5678", info["diagnostic"])
        self.assertIn("non-structural CNT entry data range intersects", info["diagnostic"])

    def test_cnt_metas_record_must_describe_the_complete_table_and_is_never_extracted(self):
        cases = (
            ({"sce_sys/param.json": b'{"titleId":"PPSA02530","contentVersion":"01.02"}'}, 0x3560),
            ({f"assets/{index}.bin": bytes([index]) for index in range(7)}, 0x9000),
        )
        for case_index, (files, table_offset) in enumerate(cases):
            with self.subTest(files=len(files), table_offset=table_offset):
                output = self.root / f"metadata-out-{table_offset}"
                prefix = 4 if case_index == 0 else 0
                self.source.write_bytes(build_cnt(files=files, metas_descriptors=1, table_offset=table_offset,
                                                   prefix_system_records=prefix))
                info = self.inspect()
                self.assertEqual(info["metadata"], "accessible")
                self.assertEqual(info["state"], "accessible")
                self.assertEqual(info["declaredEntryCount"], len(files) + 2 + prefix)
                self.assertEqual(info["parsedEntryCount"], info["declaredEntryCount"])
                self.assertIsNone(info["entryDiagnostic"])
                if not prefix:
                    result = run("extract", self.source, output)
                    self.assertEqual(result.returncode, 0, result.stderr)
                    extracted = json.loads(result.stdout)
                    self.assertEqual(extracted["files"], len(files))
                    self.assertEqual({path.relative_to(output).as_posix() for path in output.rglob("*") if path.is_file()}, set(files))

    def test_cnt_metas_record_rejects_incorrect_offset_and_length(self):
        table_offset = 0x3560
        for field, value in ((16, table_offset + 0x20), (20, 3 * 0x20 - 0x20)):
            with self.subTest(field=field, value=value):
                container = bytearray(build_cnt(metas_descriptors=1, table_offset=table_offset,
                                                prefix_system_records=4))
                descriptor = table_offset + 4 * 0x20
                container[descriptor + field:descriptor + field + 4] = be32(value)
                write_pkg(self.source, cnt=container)
                info = self.inspect()
                self.assertEqual(info["state"], "malformed")
                self.assertEqual(info["entryDiagnostic"]["id"], 0x0100)
                self.assertEqual(info["entryDiagnostic"]["index"], 4)
                self.assertEqual(info["entryDiagnostic"]["parsedCount"], 4)
                self.assertEqual(info["titleId"], TITLE_ID)
                self.assertEqual(info["contentId"], CONTENT_ID)
                self.assertEqual(info["contentClass"], "base-game")
                self.assertEqual(info["entryDiagnostic"]["rule"],
                                 "CNT metadata-table descriptor must be unprotected and reference the complete entry table at the header-declared offset")
                self.assertIn("CNT metadata-table descriptor", info["entryDiagnostic"]["classification"])

    def test_cnt_metas_record_rejects_duplicate_and_partial_descriptors(self):
        self.source.write_bytes(build_cnt(metas_descriptors=2, table_offset=0x3560))
        duplicate = self.inspect()
        self.assertEqual(duplicate["state"], "malformed")
        self.assertEqual(duplicate["entryDiagnostic"]["id"], 0x0100)
        self.assertEqual(duplicate["entryDiagnostic"]["index"], 1)
        self.assertIn("duplicate CNT metadata-table descriptor", duplicate["diagnostic"])
        container = bytearray(build_cnt(metas_descriptors=1, table_offset=0x3560))
        container[0x3560 + 20:0x3560 + 24] = be32(0x20)
        write_pkg(self.source, cnt=container)
        partial = self.inspect()
        self.assertEqual(partial["state"], "malformed")
        self.assertEqual(partial["entryDiagnostic"]["id"], 0x0100)
        self.assertIn("complete entry table", partial["diagnostic"])

    def test_cnt_metas_descriptor_is_valid_above_thirty_two_gib(self):
        cnt = build_cnt(metas_descriptors=1, table_offset=0x3560)
        offset = (32 << 30) + 0x11000
        header = bytearray(0x10000)
        header[:4] = b"\x7fFIH"
        header[0x10:0x18] = le64(0x10000)
        header[0x18:0x20] = le64(0x1000)
        header[0x58:0x60] = le64(offset)
        with self.source.open("wb") as target:
            target.write(header)
            target.truncate(offset)
            target.seek(offset)
            target.write(cnt)
        info = self.inspect()
        self.assertEqual(info["metadata"], "accessible")
        self.assertEqual(info["declaredEntryCount"], info["parsedEntryCount"])

    def test_truncated_cnt_metadata_table_is_incomplete_before_descriptor_parse(self):
        container = build_cnt(metas_descriptors=1, table_offset=0x3560)
        header, _ = build_fih(container)
        self.source.write_bytes(header + bytes(0x11000 - len(header)) + container[:0x3560 + 0x20])
        info = self.inspect()
        self.assertEqual(info["state"], "incomplete")
        self.assertEqual(info["declaredEntryCount"], 3)
        self.assertEqual(info["parsedEntryCount"], 0)

    def test_cnt_entry_offset_must_be_relative_to_cnt_base(self):
        container = bytearray(build_cnt())
        table = 0x5A0
        original = int.from_bytes(container[table + 0x20 + 16:table + 0x20 + 20], "big")
        container[table + 0x20 + 16:table + 0x20 + 20] = be32(0x11000 + original)
        write_pkg(self.source, cnt=container)
        info = self.inspect()
        self.assertEqual(info["state"], "incomplete")
        self.assertEqual(info["declaredEntryCount"], 2)
        self.assertEqual(info["parsedEntryCount"], 1)
        self.assertEqual(info["entryDiagnostic"]["index"], 1)
        self.assertIn("extends beyond the selected package file", info["diagnostic"])

    def test_invalid_name_table_range_reports_the_failing_structural_record(self):
        container = bytearray(build_cnt())
        table = 0x5A0
        container[table + 16:table + 20] = be32(len(container) + 0x1000)
        write_pkg(self.source, cnt=container)
        info = self.inspect()
        self.assertEqual(info["state"], "incomplete")
        self.assertEqual(info["entryDiagnostic"]["index"], 0)
        self.assertEqual(info["entryDiagnostic"]["id"], 0x0200)
        self.assertIn("CNT entry-name table", info["entryDiagnostic"]["classification"])
        self.assertIn("computed entry range extends beyond", info["entryDiagnostic"]["rule"])

    def test_overlapping_metadata_payload_records_remain_malformed(self):
        container = bytearray(build_cnt(files={"a.bin": b"1234", "b.bin": b"56"}))
        table = 0x5A0
        first_offset = int.from_bytes(container[table + 0x20 + 16:table + 0x20 + 20], "big")
        container[table + 2 * 0x20 + 16:table + 2 * 0x20 + 20] = be32(first_offset + 1)
        write_pkg(self.source, cnt=container)
        info = self.inspect()
        self.assertEqual(info["state"], "malformed")
        self.assertEqual(info["parsedEntryCount"], 3)
        self.assertEqual(info["entryDiagnostic"]["index"], 2)
        self.assertEqual(info["entryDiagnostic"]["id"], 0x1002)
        self.assertIn("must not overlap one another", info["entryDiagnostic"]["rule"])

    def test_patch_segment_overflow_and_truncation_are_distinguished(self):
        header = bytearray(80)
        header[:4] = b"\x7fLIH"
        header[16:20] = le32(0x1000)
        header[40:48] = le64(0x10000)
        header[48:56] = le64((1 << 64) - 8)
        header[56:64] = le64(16)
        self.source.write_bytes(header)
        self.assertEqual(self.inspect()["state"], "malformed")
        header[48:56] = le64(0x20000)
        header[56:64] = le64(0x1000)
        self.source.write_bytes(header)
        self.assertEqual(self.inspect()["state"], "incomplete")

    def test_lih_declared_segment_overlap_is_rejected_even_when_bytes_do_not_overlap(self):
        cnt = build_cnt()
        write_lih(self.source, cnt)
        cnt_offset = 0x12000
        with self.source.open("r+b") as package:
            package.seek(56)
            package.write(le64(0x3000))
            package.seek(0x1000 + 0x10)
            package.write(le64(0x12800))
            package.write(le64(0x1000))
            package.truncate(0x15000)
        info = self.inspect()
        self.assertEqual(info["state"], "malformed")
        self.assertIn("declared metadata and PFS segments overlap", info["diagnostic"])
        self.assertLess(cnt_offset + len(cnt), 0x12800)

    def test_invalid_content_id_metadata_is_rejected(self):
        self.source.write_bytes(build_cnt(content_id="not-a-content-id"))
        self.assertEqual(self.inspect()["state"], "malformed")
        self.assertEqual(self.inspect()["titleId"], "")

    def test_malformed_param_json_is_rejected(self):
        self.source.write_bytes(build_cnt(files={"sce_sys/param.json": b'{"titleId":"PPSA02530"'}))
        info = self.inspect()
        self.assertEqual(info["state"], "malformed")
        game = self.root / "malformed-game"
        game.mkdir()
        (game / "eboot.bin").write_bytes(b"native")
        (game / "sce_sys").mkdir()
        (game / "sce_sys/param.json").write_text('{"titleId":"PPSA02530"')
        self.assertFalse(json.loads(run("validate-game", game).stdout)["directoryStructureValid"])

    def test_nested_string_text_does_not_supply_root_metadata_fields(self):
        content = b'{"note":"\\\"titleId\\\":\\\"PPSA02530\\\"","sce_sys":{"param.json":{"titleId":"PPSA02530"}}}'
        self.source.write_bytes(build_cnt(files={"sce_sys/param.json": content}))
        info = self.inspect()
        self.assertEqual(info["state"], "accessible")
        self.assertEqual(info["version"], "")

    def test_sparse_metadata_offsets_above_four_and_thirty_two_gib(self):
        cnt = build_cnt(metas_descriptors=1, table_offset=0x3560)
        for offset in ((1 << 32) + 0x11000, (32 << 30) + 0x11000):
            with self.subTest(offset=offset):
                header = bytearray(0x10000)
                header[:4] = b"\x7fFIH"
                header[5] = 0
                header[0x10:0x18] = le64(0x10000)
                header[0x18:0x20] = le64(0x1000)
                header[0x58:0x60] = le64(offset)
                with self.source.open("wb") as target:
                    target.write(header)
                    target.truncate(offset)
                    target.seek(offset)
                    target.write(cnt)
                info = self.inspect()
                self.assertEqual(info["metadata"], "accessible")
                self.assertEqual(info["titleId"], TITLE_ID)

    def test_missing_metadata_is_reported_as_incomplete_for_debug(self):
        header = bytearray(0x10000)
        header[:4] = b"\x7fFIH"
        header[5] = 0
        header[0x10:0x18] = le64(0x10000)
        header[0x18:0x20] = le64(0x1000)
        header[0x58:0x60] = le64(0x20000)
        self.source.write_bytes(header + bytes(0x1000))
        info = self.inspect()
        self.assertEqual(info["metadata"], "unavailable")
        self.assertEqual(info["state"], "incomplete")
        self.assertIn("incomplete or split", info["diagnostic"])

    def test_missing_retail_metadata_does_not_infer_payload_encryption(self):
        header = bytearray(0x10000)
        header[:4] = b"\x7fFIH"
        header[5] = 0x80
        header[0x10:0x18] = le64(0x10000)
        header[0x18:0x20] = le64(0x1000)
        header[0x58:0x60] = le64(0x20000)
        self.source.write_bytes(header + bytes(0x1000))
        info = self.inspect()
        self.assertEqual(info["state"], "incomplete")
        self.assertEqual(info["metadata"], "unavailable")
        self.assertEqual(info["payload"], "unsupported")
        self.assertIn("incomplete or split", info["diagnostic"])

    def test_extracts_only_plaintext_metadata_transactionally(self):
        data = {"sce_sys/param.json": b'{"titleId":"PPSA02530","contentVersion":"01.02"}',
                "sce_sys/icon0.png": b"synthetic-image"}
        self.source.write_bytes(build_cnt(files=data))
        before = hashlib.sha256(self.source.read_bytes()).hexdigest()
        result = run("extract", self.source, self.output)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["files"], 2)
        self.assertTrue(report["directoryStructureValid"])
        self.assertFalse(report["executableCompatible"])
        self.assertFalse(report["gameInputEligible"])
        self.assertFalse(report["fullConversionReady"])
        self.assertIn("validate the published directory separately", report["diagnostic"])
        self.assertIn("eboot.bin is missing", report["directoryValidationDiagnostic"])
        self.assertEqual((self.output / "sce_sys/param.json").read_bytes(), data["sce_sys/param.json"])
        self.assertEqual((self.output / "sce_sys/icon0.png").read_bytes(), data["sce_sys/icon0.png"])
        self.assertEqual(hashlib.sha256(self.source.read_bytes()).hexdigest(), before)

    def test_complete_plaintext_fixture_is_validated_before_conversion(self):
        generator = Path(__file__).with_name("create-synthetic-cnt-fixture.py")
        generated = subprocess.run([sys.executable, str(generator), str(self.source)], capture_output=True, text=True)
        self.assertEqual(generated.returncode, 0, generated.stderr)
        fixture = json.loads(generated.stdout)
        self.assertLess(fixture["fixtureBytes"], 512 << 10)
        manifest = self.source.with_name(self.source.name + ".sha256")
        package_hash = hashlib.sha256(self.source.read_bytes()).hexdigest()
        manifest_before = manifest.read_bytes()
        manifest_members = {}
        for line in manifest_before.decode("ascii").splitlines():
            digest, name = line.split("  ", 1)
            manifest_members[name] = digest
        self.assertEqual(manifest_members, fixture["members"])
        repeated = subprocess.run([sys.executable, str(generator), str(self.source)], capture_output=True, text=True)
        self.assertNotEqual(repeated.returncode, 0)
        self.assertEqual(hashlib.sha256(self.source.read_bytes()).hexdigest(), package_hash)
        self.assertEqual(manifest.read_bytes(), manifest_before)
        inspected = self.inspect()
        self.assertEqual(inspected["format"], "PS5 CNT metadata container")
        self.assertEqual(inspected["metadata"], "accessible")
        self.assertEqual(inspected["payload"], "not-present")
        self.assertTrue(inspected["entryTableValidated"])
        self.assertEqual(inspected["parsedProtectedEntryCount"], 0)
        self.assertEqual(inspected["declaredEntryCount"], inspected["parsedEntryCount"])
        self.assertEqual(inspected["titleId"], fixture["titleId"])
        self.assertEqual(inspected["contentId"], fixture["contentId"])
        self.assertEqual(inspected["version"], "00.001.000")
        result = run("extract-streaming", self.source, self.output)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["chunkBytes"], 4096)
        self.assertGreater(report["progressCalls"], 50)
        self.assertEqual(report["files"], len(fixture["members"]))
        self.assertEqual(report["bytes"], sum(path.stat().st_size for path in self.output.rglob("*") if path.is_file()))
        self.assertTrue(report["directoryStructureValid"])
        self.assertTrue(report["gameInputEligible"])
        self.assertEqual(report["executableCompatibility"], "candidate")
        self.assertTrue(report["preliminaryExecutableCandidate"])
        self.assertFalse(report["fullConversionReady"])
        for name, expected_hash in fixture["members"].items():
            extracted = self.output / name
            self.assertEqual(hashlib.sha256(extracted.read_bytes()).hexdigest(), expected_hash)
        self.assertEqual(hashlib.sha256(self.source.read_bytes()).hexdigest(), fixture["fixtureSha256"])
        validation = json.loads(run("validate-game", self.output, fixture["titleId"]).stdout)
        self.assertTrue(validation["directoryStructureValid"])
        self.assertEqual(validation["executable"], "candidate")
        self.assertTrue(validation["gameInputEligible"])
        self.assertEqual(report["executableCompatibility"], validation["executable"])
        self.assertEqual(report["gameInputEligible"], validation["gameInputEligible"])
        self.assertFalse(validation["fullConversionReady"])

    def test_refuses_encrypted_and_traversal_entries(self):
        self.source.write_bytes(build_cnt(encrypted=True))
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        malformed = bytearray(build_cnt(metas_descriptors=1, table_offset=0x3560, prefix_system_records=4))
        descriptor = 0x3560 + 4 * 0x20
        malformed[descriptor + 16:descriptor + 20] = be32(0x3580)
        self.source.write_bytes(malformed)
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        unsafe = build_cnt(files={"../escape": b"x"})
        self.source.write_bytes(unsafe)
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        self.assertFalse((self.root.parent / "escape").exists())

    def test_rejects_duplicate_and_conflicting_paths(self):
        self.source.write_bytes(build_cnt(files={"sce_sys": b"file", "sce_sys/param.json": b"nested"}))
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        duplicate = bytearray(build_cnt(files={"one": b"a", "two": b"b"}))
        table = 0x5A0
        duplicate[table + 2 * 0x20 + 4:table + 2 * 0x20 + 8] = duplicate[table + 1 * 0x20 + 4:table + 1 * 0x20 + 8]
        self.source.write_bytes(duplicate)
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        overlap = bytearray(build_cnt(files={"one": b"abcd", "two": b"efgh"}))
        overlap[table + 2 * 0x20 + 16:table + 2 * 0x20 + 20] = overlap[table + 1 * 0x20 + 16:table + 1 * 0x20 + 20]
        self.source.write_bytes(overlap)
        self.assertEqual(self.inspect()["state"], "malformed")

    def test_rejects_case_insensitive_collisions_and_directory_file_conflicts(self):
        variants = (
            {"sce_sys/param.json": b"a", "SCE_SYS/icon0.png": b"b"},
            {"sce_sys/param.json": b"a", "sce_sys/PARAM.JSON": b"b"},
            {"Folder": b"a", "folder/child": b"b"},
            {"folder/child": b"a", "FOLDER": b"b"},
        )
        for files in variants:
            with self.subTest(files=tuple(files)):
                self.source.write_bytes(build_cnt(files=files))
                result = run("extract", self.source, self.output)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(self.output.exists())
                self.assertEqual(list(self.root.glob("metadata-out.rxpkg-stage-*")), [])

    def test_rejects_unicode_paths_that_could_normalize_differently(self):
        for path in ("sce_sys/caf\u00e9", "sce_sys/cafe\u0301"):
            with self.subTest(path=path):
                self.source.write_bytes(build_cnt(files={path: b"x"}))
                result = run("extract", self.source, self.output)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("unsupported Unicode", result.stderr)
                self.assertFalse(self.output.exists())

    def test_cancellation_cleans_staging_directory(self):
        self.source.write_bytes(build_cnt(files={"large.bin": bytes(20000)}))
        result = run("extract-cancel", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())
        self.assertEqual(list(self.root.glob("*.rxpkg-stage*")), [])

    def test_inspection_cancellation_is_structured(self):
        write_pkg(self.source)
        result = run("inspect-cancel", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["state"], "cancelled")

    def test_package_source_moves_and_constructor_failures_close_descriptors(self):
        self.source.write_bytes(build_cnt())
        rejected = self.root / "not-a-regular-file"
        rejected.mkdir()
        result = run("source-ownership", self.source, rejected)
        self.assertEqual(result.returncode, 0, result.stderr)
        counts = json.loads(result.stdout)
        self.assertEqual(counts["baseline"], counts["afterMoves"])
        self.assertEqual(counts["baseline"], counts["afterConstructorFailures"])

    def test_existing_output_is_preserved(self):
        self.source.write_bytes(build_cnt())
        self.output.mkdir()
        (self.output / "keep").write_text("existing")
        result = run("extract", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual((self.output / "keep").read_text(), "existing")

    def test_storage_preflight_rejects_before_staging(self):
        self.source.write_bytes(build_cnt())
        result = run("extract-no-space", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("insufficient free storage", result.stderr)
        self.assertFalse(self.output.exists())
        self.assertEqual(list(self.root.glob("*.rxpkg-stage*")), [])

    def test_extraction_chunk_limit_is_hard_bounded(self):
        self.source.write_bytes(build_cnt())
        result = run("extract-large-chunk", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("between 1 byte and 4 MiB", result.stderr)
        self.assertFalse(self.output.exists())

    def test_destination_created_during_extraction_is_never_overwritten(self):
        self.source.write_bytes(build_cnt(files={"data.bin": bytes(20000)}))
        result = run("extract-destination-race", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("without replacing", result.stderr)
        self.assertEqual((self.output / "preserve.txt").read_text(), "created during extraction")
        self.assertEqual(list(self.root.glob("metadata-out.rxpkg-stage-*")), [])

    def test_source_replacement_during_extraction_aborts_and_cleans_stage(self):
        self.source.write_bytes(build_cnt(files={"data.bin": bytes(20000)}))
        result = run("extract-source-replace", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("changed or was replaced", result.stderr)
        self.assertEqual(self.source.read_bytes(), b"replacement source")
        self.assertTrue(self.source.with_name(self.source.name + ".original").exists())
        self.assertFalse(self.output.exists())
        self.assertEqual(list(self.root.glob("metadata-out.rxpkg-stage-*")), [])

    def test_source_modification_during_extraction_aborts_and_cleans_stage(self):
        self.source.write_bytes(build_cnt(files={"data.bin": bytes(20000)}))
        result = run("extract-source-modify", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("changed or was replaced", result.stderr)
        self.assertFalse(self.output.exists())
        self.assertEqual(list(self.root.glob("metadata-out.rxpkg-stage-*")), [])

    def test_stage_path_replacement_is_rejected_and_unrelated_directory_is_preserved(self):
        self.source.write_bytes(build_cnt(files={"data.bin": bytes(20000)}))
        result = run("extract-stage-replace", self.source, self.output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("staging directory changed", result.stderr)
        replacements = list(self.root.glob("metadata-out.rxpkg-stage-*/do-not-delete.txt"))
        self.assertEqual(len(replacements), 1)
        self.assertEqual(replacements[0].read_text(), "unrelated replacement directory")
        self.assertFalse(self.output.exists())

    def test_output_parent_replaced_by_symlink_during_extraction_aborts(self):
        parent = self.root / "parent"
        parent.mkdir()
        source = parent / "source.pkg"
        output = parent / "metadata-out"
        source.write_bytes(build_cnt(files={"data.bin": bytes(20000)}))
        result = run("extract-parent-symlink-race", source, output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("symbolic-link component", result.stderr)
        backup = self.root / "parent.original"
        self.assertTrue(parent.is_symlink())
        parent.unlink()
        backup.rename(parent)
        self.assertFalse(output.exists())
        self.assertEqual(list(parent.glob("metadata-out.rxpkg-stage-*")), [])

    def test_rejects_symlink_source_and_output_parent(self):
        self.source.write_bytes(build_cnt())
        real = self.root / "real.pkg"
        real.write_bytes(self.source.read_bytes())
        self.source.unlink()
        self.source.symlink_to(real)
        self.assertEqual(self.inspect()["state"], "malformed")
        self.source.unlink()
        self.source.write_bytes(real.read_bytes())
        target = self.root / "real-output"
        target.mkdir()
        parentLink = self.root / "linked-parent"
        parentLink.symlink_to(target, target_is_directory=True)
        output = parentLink / "metadata"
        result = run("extract", self.source, output)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("symbolic-link component", result.stderr)
        self.assertFalse((target / "metadata").exists())

    def test_directory_validation_distinguishes_structure_executable_and_title_id(self):
        game = self.root / "checked-game"
        game.mkdir()
        (game / "sce_sys").mkdir()
        (game / "sce_sys/param.json").write_text('{"titleId":"PPSA02530"}')
        missing = json.loads(run("validate-game", game).stdout)
        self.assertTrue(missing["directoryStructureValid"])
        self.assertEqual(missing["executable"], "missing")
        self.assertFalse(missing["gameInputEligible"])
        (game / "eboot.bin").write_bytes(b"truncated")
        invalid = json.loads(run("validate-game", game, TITLE_ID).stdout)
        self.assertTrue(invalid["directoryStructureValid"])
        self.assertEqual(invalid["executable"], "invalid")
        self.assertFalse(invalid["gameInputEligible"])
        (game / "eboot.bin").write_bytes(supported_self())
        compatible = json.loads(run("validate-game", game, TITLE_ID).stdout)
        self.assertEqual(compatible["executable"], "candidate")
        self.assertTrue(compatible["gameInputEligible"])
        self.assertFalse(compatible["fullConversionReady"])
        mismatch = json.loads(run("validate-game", game, "PPSA99999").stdout)
        self.assertTrue(mismatch["directoryStructureValid"])
        self.assertFalse(mismatch["gameInputEligible"])
        self.assertIn("does not match", mismatch["diagnostic"])
        (game / "eboot.bin").unlink()
        (game / "eboot.bin").symlink_to(game / "sce_sys/param.json")
        symlinked = json.loads(run("validate-game", game).stdout)
        self.assertTrue(symlinked["directoryStructureValid"])
        self.assertEqual(symlinked["executable"], "invalid")

    def test_directory_validation_rejects_unsupported_machine_and_truncated_self(self):
        game = self.root / "bad-game"
        game.mkdir()
        (game / "sce_sys").mkdir()
        (game / "sce_sys/param.json").write_text('{"titleId":"PPSA02530"}')
        (game / "eboot.bin").write_bytes(supported_self()[:64])
        self.assertEqual(json.loads(run("validate-game", game).stdout)["executable"], "invalid")
        unsupported = bytearray(supported_self())
        struct.pack_into("<H", unsupported, unwrap_fixtures.ELF_HEADER_OFFSET + 0x12, 183)
        (game / "eboot.bin").write_bytes(unsupported)
        validation = json.loads(run("validate-game", game).stdout)
        self.assertEqual(validation["executable"], "unsupported")
        self.assertIn("expected 62", validation["diagnostic"])

    def test_large_sparse_executable_is_not_allocated_or_misclassified_by_preflight(self):
        game = self.root / "large-game"
        game.mkdir()
        (game / "sce_sys").mkdir()
        (game / "sce_sys/param.json").write_text('{"titleId":"PPSA02530"}')
        executable = game / "eboot.bin"
        with executable.open("wb") as output:
            output.write(supported_self())
            output.truncate((512 << 20) + 1)
        validation = json.loads(run("validate-game", game).stdout)
        self.assertEqual(validation["executable"], "not-checked")
        self.assertIn("full conversion validator must decide", validation["diagnostic"])
        self.assertFalse(validation["gameInputEligible"])

    def test_game_directory_validation_requires_original_inputs(self):
        empty = self.root / "game"
        empty.mkdir()
        self.assertFalse(json.loads(run("validate-game", empty).stdout)["directoryStructureValid"])
        (empty / "sce_sys").mkdir()
        (empty / "sce_sys/param.json").write_text('{"titleId":"PPSA02530"}')
        (empty / "eboot.bin").write_bytes(supported_self())
        self.assertTrue(json.loads(run("validate-game", empty, TITLE_ID).stdout)["gameInputEligible"])
        self.assertFalse(json.loads(run("validate-game", empty, "PPSA00000").stdout)["gameInputEligible"])


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: test_pkg_inspector.py <pkg_inspector_host>")
    HOST = sys.argv.pop(1)
    unittest.main(verbosity=2)
