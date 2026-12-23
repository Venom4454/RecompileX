import hashlib
import io
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
import zlib
from pathlib import Path

HOST = None
APP = "Payload/RxPlayer.app/"
GAME = APP + "Frameworks/Game.dylib"
FRAMEWORKS = ["libkernel.prx", "libc.prx", "librx_runtime.dylib", "libMoltenVK.dylib", "libSceAgc.prx"]


def command(command_type, body):
    size = (8 + len(body) + 7) & ~7
    return struct.pack("<II", command_type, size) + body + bytes(size - 8 - len(body))


def build_version(minimum=18 << 16):
    return command(0x32, struct.pack("<IIII", 2, minimum, (26 << 16) | (5 << 8), 0))


def dylib_command(command_type, path):
    return command(command_type, struct.pack("<IIII", 24, 0, 0, 0) + path.encode() + b"\0")


def uleb(value):
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        out.append(byte | (0x80 if value else 0))
        if not value:
            return bytes(out)


def export_trie(symbols):
    root_size = 2 + sum(len(name) + 1 + 1 for name in symbols)
    nodes = []
    offset = root_size
    for _ in symbols:
        nodes.append(offset)
        offset += 4
    root = bytearray(b"\0" + bytes([len(symbols)]))
    for name, node in zip(symbols, nodes):
        root += name.encode() + b"\0" + uleb(node)
    assert len(root) == root_size
    trie = bytes(root)
    for _ in symbols:
        trie += b"\x02\x00\x10\x00"
    return trie


def make_macho(file_type, commands, cpu=0x0100000C, trailer=b""):
    encoded = b"".join(commands)
    header = struct.pack("<IiiIIIII", 0xFEEDFACF, cpu, 0, file_type, len(commands), len(encoded), 0, 0)
    return header + encoded + trailer


def make_game(dependencies=None, install="@rpath/Game.dylib", symbols=("_rx_module_base", "_rx_guest_entry"),
              cpu=0x0100000C, minimum=18 << 16, extra=()):
    dependencies = ["@rpath/libkernel.prx", "@rpath/librx_runtime.dylib", "/usr/lib/libSystem.B.dylib"] if dependencies is None else dependencies
    trie = export_trie(list(symbols))
    commands = [build_version(minimum), dylib_command(0x0D, install), *[dylib_command(0x0C, path) for path in dependencies], *extra]
    commands_size = sum(len(item) for item in commands) + 16
    trie_offset = 32 + commands_size + 64
    commands.append(command(0x80000033, struct.pack("<II", trie_offset, len(trie))))
    body = make_macho(6, commands, cpu)
    return body + bytes(trie_offset - len(body)) + trie + bytes(4096)


def make_executable(signed=False):
    commands = [build_version()]
    if signed:
        commands.append(command(0x1D, struct.pack("<II", 0, 0)))
    return make_macho(2, commands) + bytes(1024)


def make_base(path, frameworks=FRAMEWORKS, extra=(), executable=None, streamed=False, game=None):
    members = [("Payload/", None, 0o40755), (APP, None, 0o40755), (APP + "Frameworks/", None, 0o40755),
               (APP + "Info.plist", b"<plist>RxPlayer</plist>", 0o100644),
               (APP + "RxPlayer", executable if executable is not None else make_executable(), 0o100755)]
    members += [(APP + "Frameworks/" + name, name.encode() * 64, 0o100644) for name in frameworks]
    if game is not None:
        members.append((GAME, game, 0o100755))
    members += list(extra)
    target = io.BytesIO() if streamed else open(path, "wb")
    if streamed:
        class NonSeekable(io.BytesIO):
            def seekable(self):
                return False

            def seek(self, *args):
                raise io.UnsupportedOperation("not seekable")
        target = NonSeekable()
    with zipfile.ZipFile(target, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data, mode in members:
            info = zipfile.ZipInfo(name)
            info.external_attr = mode << 16
            info.compress_type = zipfile.ZIP_STORED if data is None else zipfile.ZIP_DEFLATED
            archive.writestr(info, data or b"")
    if streamed:
        Path(path).write_bytes(target.getvalue())
    else:
        target.close()


def make_sparse_base_with_large_game_library(path, library_size):
    small = Path(path).with_suffix(".small.ipa")
    make_base(small)
    raw = small.read_bytes()
    eocd = raw.rfind(b"PK\x05\x06")
    if eocd < 0:
        raise AssertionError("synthetic base ZIP has no EOCD")
    entry_count = struct.unpack_from("<H", raw, eocd + 10)[0]
    central_size, central_offset = struct.unpack_from("<II", raw, eocd + 12)
    central = raw[central_offset:central_offset + central_size]
    checksum = 0
    zeros = bytes(1 << 20)
    remaining = library_size
    while remaining:
        size = min(remaining, len(zeros))
        checksum = zlib.crc32(zeros[:size], checksum)
        remaining -= size
    name = GAME.encode()
    local_offset = central_offset
    local = struct.pack("<IHHHHHIIIHH", 0x04034B50, 20, 0, 0, 0, 0, checksum, library_size, library_size, len(name), 0) + name
    central_record = struct.pack("<IHHHHHHIIIHHHHHII", 0x02014B50, 20, 20, 0, 0, 0, 0, checksum,
        library_size, library_size, len(name), 0, 0, 0, 0, 0o100755 << 16, local_offset) + name
    new_central_offset = local_offset + len(local) + library_size
    eocd_record = struct.pack("<IHHHHIIH", 0x06054B50, 0, 0, entry_count + 1, entry_count + 1,
        central_size + len(central_record), new_central_offset, 0)
    with open(path, "wb") as output:
        output.write(raw[:central_offset])
        output.write(local)
        output.seek(library_size, os.SEEK_CUR)
        output.write(central)
        output.write(central_record)
        output.write(eocd_record)
    small.unlink()


def make_sparse_game(path, library_size):
    path.write_bytes(make_game())
    with open(path, "r+b") as library:
        library.truncate(library_size)


def hash_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as source:
        while chunk := source.read(1 << 20):
            digest.update(chunk)
    return digest.hexdigest()


def run(*arguments):
    return subprocess.run([HOST, *map(str, arguments)], capture_output=True, text=True)


class GamePackageTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.base = self.root / "base.ipa"
        self.game = self.root / "Game.dylib"
        self.output = self.root / "out.ipa"

    def tearDown(self):
        self.directory.cleanup()

    def package(self):
        return run("package", self.base, self.game, self.output, "RxPlayer")

    def test_game_artifact_limits_raise_only_member_ceiling_within_zip32(self):
        result = run("limits")
        self.assertEqual(result.returncode, 0, result.stderr)
        limits = json.loads(result.stdout)
        self.assertEqual(limits["libraryMemberBytes"], 3 * 1024**3)
        self.assertEqual(limits["expandedArchiveBytes"], 3 * 1024**3)
        self.assertEqual(limits["archiveBytes"], 0xfffffffe)
        self.assertEqual(limits["zip32MemberBytes"], 0xfffffffe)

    def test_oversized_game_artifact_reports_actual_size_and_safe_limits(self):
        expected = 3 * 1024**3 + 1
        try:
            with self.game.open("wb") as library:
                library.truncate(expected)
        except OSError as error:
            self.skipTest(f"sparse large-file fixture is unavailable: {error}")
        result = run("inspect-large", self.game)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(f"game library size {expected} bytes", result.stderr)
        self.assertIn(f"configured member limit of {3 * 1024**3} bytes", result.stderr)
        self.assertIn("ZIP32 member maximum 4294967294 bytes", result.stderr)
        wrapped = run("wrap", self.game, "large.ipa", self.output)
        self.assertNotEqual(wrapped.returncode, 0)
        self.assertIn(f"file size {expected} bytes", wrapped.stderr)
        self.assertIn(f"configured ZIP32 wrapper member limit of {3 * 1024**3} bytes", wrapped.stderr)
        self.assertFalse(self.output.exists())

    def test_existing_game_ipa_with_large_library_is_inspected_with_profile_limits(self):
        library_size = (1 << 30) + 1
        make_sparse_base_with_large_game_library(self.base, library_size)
        result = run("inspect-base", self.base)
        self.assertEqual(result.returncode, 0, result.stderr)
        base = json.loads(result.stdout)
        self.assertTrue(base["hasGameLibrary"])
        self.assertGreater(base["expandedBytes"], library_size)

    def test_linked_game_recovery_is_validated_and_never_overwrites(self):
        self.game.write_bytes(make_game())
        make_base(self.base)
        frameworks = FRAMEWORKS
        result = run("persist-linked", self.root, "attempt-1", self.game, self.base, "RxPlayer", "PPSA02929", "Synthetic Game", *frameworks)
        self.assertEqual(result.returncode, 0, result.stderr)
        saved = json.loads(result.stdout)
        library = Path(saved["library"])
        manifest = Path(saved["manifest"])
        self.assertTrue(library.is_file())
        self.assertTrue(manifest.is_file())
        self.assertEqual(saved["sha256"], hashlib.sha256(library.read_bytes()).hexdigest())
        self.assertEqual(saved["bytes"], library.stat().st_size)
        self.assertIn("state=linked-library-validated", manifest.read_text())
        self.assertIn('titleId="PPSA02929"', manifest.read_text())
        self.assertIn("baseIPASHA256=" + hashlib.sha256(self.base.read_bytes()).hexdigest(), manifest.read_text())
        retry = self.root / "package-retry.ipa"
        package = run("package", self.base, library, retry, "RxPlayer")
        self.assertEqual(package.returncode, 0, package.stderr)
        with zipfile.ZipFile(retry) as archive:
            self.assertEqual(archive.read(GAME), self.game.read_bytes())
        self.assertEqual(saved["sha256"], hashlib.sha256(library.read_bytes()).hexdigest())
        rejected = run("persist-linked", self.root, "attempt-1", self.game, self.base, "RxPlayer", "PPSA02929", "Synthetic Game", *frameworks)
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("already exists", rejected.stderr)
        self.assertEqual(saved["sha256"], hashlib.sha256(library.read_bytes()).hexdigest())

    def test_gigabyte_library_copy_checkpoint_interruption_and_retry_are_bounded(self):
        library_size = (1 << 30) + 1
        make_sparse_game(self.game, library_size)
        make_base(self.base)
        interrupted = run("persist-linked-interrupt", self.root, "interrupted", self.game, self.base,
                          "RxPlayer", "PPSA02929", "Synthetic Game", *FRAMEWORKS)
        self.assertNotEqual(interrupted.returncode, 0)
        self.assertIn(f"linked recovery source size={library_size} bytes", interrupted.stderr)
        self.assertIn(f"linked recovery copy progress: {256 * 1024**2} of {library_size} bytes", interrupted.stderr)
        partial = self.root / "RecompileX-Linked" / "interrupted" / ".Game.dylib.part"
        self.assertTrue(partial.is_file())
        self.assertFalse((partial.parent / "Game.dylib").exists())
        retry = run("persist-linked", self.root, "retry", self.game, self.base,
                    "RxPlayer", "PPSA02929", "Synthetic Game", *FRAMEWORKS)
        self.assertEqual(retry.returncode, 0, retry.stderr)
        saved = json.loads(retry.stdout)
        library = Path(saved["library"])
        self.assertEqual(saved["bytes"], library_size)
        self.assertEqual(library.stat().st_size, library_size)
        self.assertEqual(saved["sha256"], hash_file(library))
        manifest = Path(saved["manifest"]).read_text()
        self.assertIn(f"libraryBytes={library_size}", manifest)
        self.assertIn("state=linked-library-validated", manifest)

    def assertRejected(self, pattern):
        result = self.package()
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertRegex(result.stderr, pattern)
        self.assertFalse(self.output.exists())
        self.assertEqual([path.name for path in self.root.iterdir() if path.name.startswith(".recompilex-tmp-")], [])

    def test_packages_game_library_and_preserves_base(self):
        make_base(self.base)
        game = make_game()
        self.game.write_bytes(game)
        result = self.package()
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        with zipfile.ZipFile(self.base) as base, zipfile.ZipFile(self.output) as output:
            self.assertIsNone(output.testzip())
            self.assertEqual(output.namelist(), base.namelist() + [GAME])
            for info in base.infolist():
                self.assertEqual(base.read(info), output.read(info.filename))
                self.assertEqual(info.external_attr >> 16, output.getinfo(info.filename).external_attr >> 16)
            self.assertEqual(output.read(GAME), game)
            self.assertEqual(output.getinfo(GAME).external_attr >> 16, 0o100755)
        self.assertEqual(report["ipaSHA256"], hashlib.sha256(self.output.read_bytes()).hexdigest())
        self.assertEqual(report["library"]["sha256"], hashlib.sha256(game).hexdigest())
        self.assertFalse(report["replaced"])
        self.assertEqual(report["ipaEntries"], report["baseEntries"] + 1)

    def test_replaces_existing_game_library_in_place(self):
        make_base(self.base, game=b"old")
        game = make_game()
        self.game.write_bytes(game)
        result = self.package()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(json.loads(result.stdout)["replaced"])
        with zipfile.ZipFile(self.base) as base, zipfile.ZipFile(self.output) as output:
            self.assertEqual(output.namelist(), base.namelist())
            self.assertEqual(output.read(GAME), game)

    def library(self, title_id="PPSA02929", title="Dreaming Sarah", update=None):
        arguments = ["library", self.base, self.game, self.output, "RxPlayer", title_id, title]
        if update is not None:
            arguments.append(update)
        return run(*arguments)

    def player_update(self, executable=None, entries=None):
        update = self.root / "PlayerUpdate.zip"
        update.unlink(missing_ok=True)
        if entries is None:
            entries = [("RxPlayer", executable if executable is not None else make_executable() + b"new player", 0o100755),
                       ("RecompileXLibrary.json", b'{"format":1}\n', 0o100644)]
        with zipfile.ZipFile(update, "w", zipfile.ZIP_DEFLATED) as archive:
            for name, data, mode in entries:
                info = zipfile.ZipInfo(name)
                info.external_attr = mode << 16
                info.compress_type = zipfile.ZIP_DEFLATED
                archive.writestr(info, data)
        return update

    def test_library_player_receives_named_game_and_metadata(self):
        make_base(self.base, extra=[(APP + "RecompileXLibrary.json", b'{"format":1}\n', 0o100644),
                                    (APP + "Frameworks/Game-CUSA00001.dylib", b"other game", 0o100755)])
        game = make_game()
        self.game.write_bytes(game)
        result = self.library(title='Dreaming "Sarah"')
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertTrue(report["libraryLayout"])
        self.assertFalse(report["playerUpdated"])
        self.assertEqual(report["games"], ["CUSA00001", "PPSA02929"])
        with zipfile.ZipFile(self.output) as output:
            self.assertIsNone(output.testzip())
            self.assertEqual(output.read(APP + "Frameworks/Game-PPSA02929.dylib"), game)
            self.assertEqual(output.read(APP + "Frameworks/Game-CUSA00001.dylib"), b"other game")
            self.assertNotIn(GAME, output.namelist())
            metadata = json.loads(output.read(APP + "RxGame-PPSA02929.json"))
            self.assertEqual(metadata, {"titleId": "PPSA02929", "title": 'Dreaming "Sarah"', "library": "Game-PPSA02929.dylib"})

    def test_library_player_replaces_same_title_and_keeps_legacy_game(self):
        make_base(self.base, game=b"legacy", extra=[(APP + "RecompileXLibrary.json", b"{}", 0o100644),
                                                    (APP + "Frameworks/Game-PPSA02929.dylib", b"old build", 0o100755)])
        game = make_game()
        self.game.write_bytes(game)
        result = self.library()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["games"], ["PPSA02929"])
        with zipfile.ZipFile(self.output) as output:
            names = output.namelist()
            self.assertEqual(names.count(APP + "Frameworks/Game-PPSA02929.dylib"), 1)
            self.assertEqual(output.read(APP + "Frameworks/Game-PPSA02929.dylib"), game)
            self.assertEqual(output.read(GAME), b"legacy")

    def test_player_update_turns_a_legacy_player_into_a_library(self):
        make_base(self.base, game=b"legacy")
        game = make_game()
        self.game.write_bytes(game)
        update = self.player_update()
        result = self.library(update=update)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertTrue(report["libraryLayout"])
        self.assertTrue(report["playerUpdated"])
        with zipfile.ZipFile(self.output) as output, zipfile.ZipFile(update) as sealed:
            self.assertIsNone(output.testzip())
            self.assertEqual(output.read(APP + "RxPlayer"), sealed.read("RxPlayer"))
            self.assertEqual(output.getinfo(APP + "RxPlayer").external_attr >> 16, 0o100755)
            self.assertEqual(output.read(APP + "Info.plist"), b"<plist>RxPlayer</plist>")
            self.assertEqual(output.read(APP + "RecompileXLibrary.json"), b'{"format":1}\n')
            self.assertEqual(output.read(APP + "Frameworks/Game-PPSA02929.dylib"), game)
            self.assertEqual(output.read(GAME), b"legacy")
            for name in FRAMEWORKS:
                self.assertEqual(output.read(APP + "Frameworks/" + name), name.encode() * 64)

    def test_legacy_player_without_update_keeps_single_game_layout(self):
        make_base(self.base, game=b"old")
        game = make_game()
        self.game.write_bytes(game)
        result = self.library()
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertFalse(report["libraryLayout"])
        self.assertEqual(report["gameMember"], GAME)
        with zipfile.ZipFile(self.base) as base, zipfile.ZipFile(self.output) as output:
            self.assertEqual(output.namelist(), base.namelist())
            self.assertEqual(output.read(GAME), game)

    def test_unusable_title_id_falls_back_to_single_game_layout(self):
        make_base(self.base, extra=[(APP + "RecompileXLibrary.json", b"{}", 0o100644)])
        self.game.write_bytes(make_game())
        result = self.library(title_id="Dreaming Sarah")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(json.loads(result.stdout)["libraryLayout"])

    def test_rejects_signed_or_incomplete_player_update(self):
        make_base(self.base)
        self.game.write_bytes(make_game())
        update = self.player_update(make_executable(signed=True))
        result = self.library(update=update)
        self.assertNotEqual(result.returncode, 0)
        self.assertRegex(result.stderr, "player update is signed")
        self.assertFalse(self.output.exists())
        update = self.player_update(entries=[("RxPlayer", make_executable(), 0o100755)])
        result = self.library(update=update)
        self.assertNotEqual(result.returncode, 0)
        self.assertRegex(result.stderr, "player update must hold RxPlayer and RecompileXLibrary.json")
        update = self.player_update(entries=[("RxPlayer", make_executable(), 0o100755),
                                             ("RecompileXLibrary.json", b"{}", 0o100644),
                                             ("Info.plist", b"<plist/>", 0o100644)])
        result = self.library(update=update)
        self.assertRegex(result.stderr, "player update has an unexpected entry: Info.plist")
        update = self.player_update(entries=[("RxPlayer", make_executable(), 0o120777),
                                             ("RecompileXLibrary.json", b"{}", 0o100644)])
        result = self.library(update=update)
        self.assertRegex(result.stderr, "symlinks and special files are rejected")
        result = self.library(update=self.root)
        self.assertRegex(result.stderr, "player update is not a regular file")
        self.assertFalse(self.output.exists())
        self.assertEqual([path.name for path in self.output.parent.iterdir() if path.name.startswith(".recompilex-tmp-")], [])

    def test_accepts_streamed_base_with_data_descriptors(self):
        make_base(self.base, streamed=True)
        self.game.write_bytes(make_game())
        result = self.package()
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output) as output:
            self.assertIsNone(output.testzip())
            self.assertTrue(all(not info.flag_bits & 8 for info in output.infolist()))

    def test_output_is_deterministic(self):
        make_base(self.base)
        self.game.write_bytes(make_game())
        first = self.package()
        self.assertEqual(first.returncode, 0, first.stderr)
        digest = hashlib.sha256(self.output.read_bytes()).hexdigest()
        self.output.unlink()
        second = self.package()
        self.assertEqual(second.returncode, 0, second.stderr)
        self.assertEqual(hashlib.sha256(self.output.read_bytes()).hexdigest(), digest)

    def test_refuses_existing_output(self):
        make_base(self.base)
        self.game.write_bytes(make_game())
        self.output.write_bytes(b"keep")
        result = self.package()
        self.assertNotEqual(result.returncode, 0)
        self.assertRegex(result.stderr, "refusing to overwrite")
        self.assertEqual(self.output.read_bytes(), b"keep")

    def test_rejects_missing_dependency(self):
        make_base(self.base)
        self.game.write_bytes(make_game(["@rpath/libSceMissing.prx"]))
        self.assertRejected("libSceMissing.prx, which the base IPA does not provide")

    def test_rejects_unsupported_dependency_path(self):
        make_base(self.base)
        self.game.write_bytes(make_game(["/var/mobile/evil.dylib"]))
        self.assertRejected("unsupported dependency path")

    def test_rejects_wrong_install_name(self):
        make_base(self.base)
        self.game.write_bytes(make_game(install="@rpath/Other.dylib"))
        self.assertRejected("install name must be @rpath/Game.dylib")

    def test_rejects_non_arm64_library(self):
        make_base(self.base)
        self.game.write_bytes(make_game(cpu=0x01000007))
        self.assertRejected("not a thin ARM64 Mach-O")

    def test_rejects_missing_guest_entry_export(self):
        make_base(self.base)
        self.game.write_bytes(make_game(symbols=("_rx_module_base",)))
        self.assertRejected("does not export _rx_guest_entry")

    def test_rejects_newer_minimum_os(self):
        make_base(self.base)
        self.game.write_bytes(make_game(minimum=19 << 16))
        self.assertRejected("newer iOS than 18.0")

    def test_rejects_encrypted_library(self):
        make_base(self.base)
        self.game.write_bytes(make_game(extra=[command(0x2C, struct.pack("<IIII", 0, 0, 1, 0))]))
        self.assertRejected("encrypted")

    def test_rejects_symlinked_library(self):
        make_base(self.base)
        target = self.root / "real.dylib"
        target.write_bytes(make_game())
        os.symlink(target, self.game)
        self.assertRejected("regular file")

    def test_rejects_signed_base(self):
        make_base(self.base, extra=[(APP + "_CodeSignature/CodeResources", b"sig", 0o100644)])
        self.game.write_bytes(make_game())
        self.assertRejected("signed or provisioned")

    def test_rejects_signed_base_executable(self):
        make_base(self.base, executable=make_executable(signed=True))
        self.game.write_bytes(make_game())
        self.assertRejected("base executable is signed")

    def test_rejects_base_without_required_runtime(self):
        make_base(self.base, frameworks=[name for name in FRAMEWORKS if name != "libMoltenVK.dylib"])
        self.game.write_bytes(make_game())
        self.assertRejected("lacks Frameworks/libMoltenVK.dylib")

    def test_rejects_member_outside_payload(self):
        make_base(self.base, extra=[("iTunesMetadata.plist", b"x", 0o100644)])
        self.game.write_bytes(make_game())
        self.assertRejected("outside Payload")

    def test_rejects_traversal_and_case_collisions(self):
        make_base(self.base, extra=[(APP + "Frameworks/../../evil", b"x", 0o100644)])
        self.game.write_bytes(make_game())
        self.assertRejected("unsafe")
        make_base(self.base, extra=[(APP + "frameworks/libc.prx", b"x", 0o100644)])
        self.assertRejected("case-insensitive")

    def test_rejects_corrupted_base_member(self):
        make_base(self.base)
        with zipfile.ZipFile(self.base) as archive:
            info = archive.getinfo(APP + "Frameworks/libSceAgc.prx")
        data = bytearray(self.base.read_bytes())
        name_length, extra_length = struct.unpack_from("<HH", data, info.header_offset + 26)
        data[info.header_offset + 30 + name_length + extra_length + info.compress_size // 2] ^= 0xFF
        self.base.write_bytes(bytes(data))
        self.game.write_bytes(make_game())
        self.assertRejected("CRC mismatch|deflate|size mismatch")

    def test_player_update_alone_keeps_every_game(self):
        make_base(self.base, game=b"legacy", extra=[(APP + "RecompileXLibrary.json", b"{}", 0o100644),
                                                    (APP + "Frameworks/Game-PPSA28068.dylib", b"mortal kombat", 0o100755),
                                                    (APP + "RxGame-PPSA28068.json", b'{"titleId":"PPSA28068"}', 0o100644)])
        update = self.player_update()
        result = run("update", self.base, self.output, "RxPlayer", update)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertTrue(report["playerUpdated"])
        self.assertEqual(report["gameMember"], "")
        self.assertEqual(report["games"], ["PPSA28068"])
        with zipfile.ZipFile(self.base) as base, zipfile.ZipFile(self.output) as output, zipfile.ZipFile(update) as sealed:
            self.assertIsNone(output.testzip())
            self.assertEqual(sorted(output.namelist()), sorted(base.namelist()))
            self.assertEqual(output.read(APP + "RxPlayer"), sealed.read("RxPlayer"))
            self.assertEqual(output.read(APP + "RecompileXLibrary.json"), b'{"format":1}\n')
            for name in base.namelist():
                if name not in (APP + "RxPlayer", APP + "RecompileXLibrary.json"):
                    self.assertEqual(output.read(name), base.read(name), name)

    def test_player_update_alone_turns_legacy_player_into_library(self):
        make_base(self.base, game=b"legacy")
        update = self.player_update()
        result = run("update", self.base, self.output, "RxPlayer", update)
        self.assertEqual(result.returncode, 0, result.stderr)
        with zipfile.ZipFile(self.output) as output:
            self.assertEqual(output.read(GAME), b"legacy")
            self.assertEqual(output.read(APP + "RecompileXLibrary.json"), b'{"format":1}\n')

    def test_player_update_alone_rejects_a_bad_update(self):
        make_base(self.base)
        update = self.player_update(entries=[("RxPlayer", make_executable(), 0o100755)])
        result = run("update", self.base, self.output, "RxPlayer", update)
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.output.exists())

    def install(self, title_id="PPSA28068", title="Mortal Kombat: Legacy Kollection", frameworks=FRAMEWORKS):
        self.tweaks = self.root / "Tweaks"
        self.tweaks.mkdir(exist_ok=True)
        return run("install", self.game, title_id, title, self.tweaks, *frameworks)

    def test_installs_game_as_disabled_tweak_with_metadata(self):
        game = make_game()
        self.game.write_bytes(game)
        result = self.install()
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["library"], "RecompileX-Game-PPSA28068.dylib.disabled")
        self.assertEqual(report["metadata"], "RecompileX-Game-PPSA28068.json")
        self.assertEqual(report["sha256"], hashlib.sha256(game).hexdigest())
        self.assertEqual((self.tweaks / report["library"]).read_bytes(), game)
        self.assertEqual(json.loads((self.tweaks / report["metadata"]).read_text()),
                         {"titleId": "PPSA28068", "title": "Mortal Kombat: Legacy Kollection", "library": "Game-PPSA28068.dylib"})
        self.assertEqual(sorted(path.name for path in self.tweaks.iterdir()), [report["library"], report["metadata"]])

    def test_install_replaces_the_same_game(self):
        self.game.write_bytes(make_game())
        self.assertEqual(self.install().returncode, 0)
        newer = make_game(symbols=("_rx_module_base", "_rx_guest_entry", "_newer"))
        self.game.write_bytes(newer)
        result = self.install(title="Newer")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.tweaks / "RecompileX-Game-PPSA28068.dylib.disabled").read_bytes(), newer)
        self.assertEqual(len(list(self.tweaks.iterdir())), 2)

    def test_install_rejects_bad_title_libraries_and_missing_folder(self):
        self.game.write_bytes(make_game())
        result = self.install(title_id="../evil")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("title ID is not usable", result.stderr)
        self.game.write_bytes(make_game(["@rpath/libSceMissing.prx"]))
        result = self.install()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("libSceMissing.prx", result.stderr)
        self.assertEqual(list(self.tweaks.iterdir()), [])
        result = run("install", self.game, "PPSA28068", "Title", self.root / "absent", *FRAMEWORKS)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("does not exist", result.stderr)

    def test_wraps_ipa_in_stored_zip(self):
        payload = os.urandom(300000)
        source = self.root / "game.ipa"
        source.write_bytes(payload)
        archive = self.root / "game.ipa.zip"
        result = run("wrap", source, "game.ipa", archive)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        with zipfile.ZipFile(archive) as wrapped:
            self.assertEqual(wrapped.namelist(), ["game.ipa"])
            self.assertEqual(wrapped.getinfo("game.ipa").compress_type, zipfile.ZIP_STORED)
            self.assertEqual(wrapped.read("game.ipa"), payload)
        self.assertEqual(report["innerSHA256"], hashlib.sha256(payload).hexdigest())
        self.assertEqual(report["sha256"], hashlib.sha256(archive.read_bytes()).hexdigest())

    def test_sha256_matches_hashlib(self):
        for size in (0, 1, 55, 56, 63, 64, 65, 119, 120, 1048579):
            path = self.root / f"data-{size}"
            data = os.urandom(size)
            path.write_bytes(data)
            result = run("sha256", path)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.strip(), hashlib.sha256(data).hexdigest(), size)


if __name__ == "__main__":
    HOST = sys.argv.pop(1)
    unittest.main()
