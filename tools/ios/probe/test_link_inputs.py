import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_game_package import APP, build_version, command, dylib_command, make_base, make_macho, uleb

HOST = None
REGULAR, WEAK, THREAD_LOCAL, REEXPORT, RESOLVER = 0x00, 0x04, 0x01, 0x08, 0x10


def padded(value):
    assert value < 1 << 21
    return bytes([(value & 0x7F) | 0x80, ((value >> 7) & 0x7F) | 0x80, value >> 14])


def terminal(flags=REGULAR, address=0x10, ordinal=1, imported="", resolver=0x20):
    body = uleb(flags)
    if flags & REEXPORT:
        body += uleb(ordinal) + imported.encode() + b"\0"
    else:
        body += uleb(address)
        if flags & RESOLVER:
            body += uleb(resolver)
    return body


class Node:
    def __init__(self, data=None, children=()):
        self.data = data
        self.children = list(children)

    def size(self):
        head = uleb(len(self.data)) + self.data if self.data else b"\0"
        return len(head) + 1 + sum(len(edge) + 1 + 3 for edge, _ in self.children)


def serialize(root):
    order, offsets, position = [], {}, 0
    queue = [root]
    while queue:
        node = queue.pop(0)
        offsets[id(node)] = position
        position += node.size()
        order.append(node)
        queue.extend(child for _, child in node.children)
    out = bytearray()
    for node in order:
        out += uleb(len(node.data)) + node.data if node.data else b"\0"
        out.append(len(node.children))
        for edge, child in node.children:
            out += edge.encode() + b"\0" + padded(offsets[id(child)])
    return bytes(out)


def flat_trie(names, flags=REGULAR):
    return serialize(Node(children=[(name, Node(terminal(flags))) for name in names]))


def make_dylib(install, trie, dependencies=(), extra=(), cpu=0x0100000C, file_type=6, platform=2, info_only=False, flags=0x00100085):
    commands = [command(0x32, struct.pack("<IIII", platform, 18 << 16, (26 << 16) | (5 << 8), 0))]
    if install is not None:
        commands.append(dylib_command(0x0D, install))
    commands += [dylib_command(0x0C, path) for path in dependencies]
    commands.append(command(0x1B, bytes(16)))
    commands += list(extra)
    size = sum(len(item) for item in commands) + (48 if info_only else 16)
    offset = 32 + size + 40
    if info_only:
        commands.append(command(0x80000022, struct.pack("<10I", 0, 0, 0, 0, 0, 0, 0, 0, offset, len(trie))))
    else:
        commands.append(command(0x80000033, struct.pack("<II", offset, len(trie))))
    encoded = b"".join(commands)
    header = struct.pack("<IiiIIIII", 0xFEEDFACF, cpu, 0, file_type, len(commands), len(encoded), flags, 0)
    body = header + encoded
    return body + bytes(offset - len(body)) + trie + bytes(64)


def make_object(symbols):
    strings = bytearray(b"\0")
    entries = bytearray()
    for name, n_type, n_desc, value in symbols:
        entries += struct.pack("<IBBHQ", len(strings), n_type, 1 if n_type & 0x0E == 0x0E else 0, n_desc, value)
        strings += name.encode() + b"\0"
    symtab_offset = 32 + 24
    string_offset = symtab_offset + len(entries)
    symtab = command(0x02, struct.pack("<IIII", symtab_offset, len(symbols), string_offset, len(strings)))
    return make_macho(1, [symtab]) + bytes(entries) + bytes(strings)


def make_elf(needed, strtab_inside=True):
    strings = bytearray(b"\0")
    offsets = []
    for name in needed:
        offsets.append(len(strings))
        strings += name.encode() + b"\0"
    header_size, phdr_size = 64, 56
    strtab_offset = header_size + 2 * phdr_size
    dynamic_offset = strtab_offset + len(strings) + (-len(strings) % 8)
    dynamic = b"".join(struct.pack("<qQ", 1, value) for value in offsets)
    address = 0x400000 + strtab_offset if strtab_inside else 0x900000
    dynamic += struct.pack("<qQ", 5, address) + struct.pack("<qQ", 10, len(strings)) + struct.pack("<qQ", 0, 0)
    total = dynamic_offset + len(dynamic)
    ident = b"\x7fELF" + bytes([2, 1, 1]) + bytes(9)
    header = ident + struct.pack("<HHIQQQIHHHHHH", 3, 62, 1, 0, header_size, 0, 0, header_size, phdr_size, 2, 64, 0, 0)
    load = struct.pack("<IIQQQQQQ", 1, 5, 0, 0x400000, 0x400000, total, total, 0x1000)
    dyn = struct.pack("<IIQQQQQQ", 2, 6, dynamic_offset, 0x400000 + dynamic_offset, 0x400000 + dynamic_offset, len(dynamic), len(dynamic), 8)
    body = header + load + dyn + bytes(strings)
    return body + bytes(dynamic_offset - len(body)) + dynamic


def parse_commands(data):
    count, size = struct.unpack_from("<II", data, 16)
    offset, commands = 32, []
    for _ in range(count):
        kind, length = struct.unpack_from("<II", data, offset)
        commands.append((kind, data[offset:offset + length]))
        offset += length
    return commands


def run(*arguments):
    return subprocess.run([HOST, *map(str, arguments)], capture_output=True, text=True)


class LinkInputsTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)

    def tearDown(self):
        self.directory.cleanup()

    def write(self, name, data):
        path = self.root / name
        path.write_bytes(data)
        return path

    def stub(self, data):
        library = self.write("library.prx", data)
        output = self.root / "stub.prx"
        if output.exists():
            output.unlink()
        return run("stub", library, output), output

    def assertStubRejected(self, data, pattern):
        result, output = self.stub(data)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertRegex(result.stderr, pattern)
        self.assertFalse(output.exists())

    def test_stub_keeps_identity_dependencies_and_exact_trie(self):
        root = Node(children=[
            ("_a", Node(children=[("lpha", Node(terminal(WEAK))), ("pple", Node(terminal(THREAD_LOCAL)))])),
            ("_both", Node(terminal(WEAK | THREAD_LOCAL))),
            ("_moved", Node(terminal(REEXPORT, ordinal=1, imported="_original"))),
            ("_same", Node(terminal(REEXPORT, ordinal=1))),
            ("_resolved", Node(terminal(RESOLVER))),
            ("_plain", Node(terminal())),
        ])
        trie = serialize(root)
        data = make_dylib("@rpath/libsample.prx", trie, dependencies=["@rpath/libc.prx"])
        result, output = self.stub(data)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["installName"], "@rpath/libsample.prx")
        self.assertEqual(report["exports"], sorted(["_alpha", "_apple", "_both", "_moved", "_same", "_resolved", "_plain"]))
        stub = output.read_bytes()
        self.assertEqual(report["stubBytes"], len(stub))
        self.assertEqual(stub[:16], data[:16])
        self.assertEqual(stub[24:28], data[24:28])
        commands = parse_commands(stub)
        self.assertEqual([kind for kind, _ in commands], [0x32, 0x0D, 0x0C, 0x80000033])
        original = dict((kind, body) for kind, body in parse_commands(data))
        for kind in (0x32, 0x0D, 0x0C):
            self.assertEqual(dict(commands)[kind], original[kind])
        offset, size = struct.unpack_from("<II", dict(commands)[0x80000033], 8)
        self.assertEqual(offset % 8, 0)
        self.assertEqual(stub[offset:offset + size], trie)
        self.assertEqual(len(stub), offset + size)

    def test_reads_dyld_info_export_trie(self):
        result, _ = self.stub(make_dylib("@rpath/liblegacy.prx", flat_trie(["_x", "_y"]), info_only=True))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["exports"], ["_x", "_y"])

    def test_library_without_exports_gets_empty_trie(self):
        result, output = self.stub(make_dylib("@rpath/libempty.prx", b""))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["exports"], [])
        commands = dict(parse_commands(output.read_bytes()))
        self.assertEqual(struct.unpack_from("<I", commands[0x80000033], 12)[0], 0)

    def test_rejects_unsupported_libraries(self):
        trie = flat_trie(["_x"])
        self.assertStubRejected(make_dylib("@rpath/l.prx", trie, cpu=0x01000007), "not a thin ARM64")
        self.assertStubRejected(make_dylib("@rpath/l.prx", trie, file_type=2), "not an MH_DYLIB")
        self.assertStubRejected(make_dylib(None, trie), "no install name")
        self.assertStubRejected(make_dylib("@rpath/l.prx", trie, platform=1), "not built for iPhoneOS")
        self.assertStubRejected(make_dylib("@rpath/l.prx", trie, extra=[dylib_command(0x8000001F, "@rpath/libc.prx")]), "re-exports another library")
        self.assertStubRejected(make_dylib("@rpath/l.prx", trie, extra=[command(0x80000033, struct.pack("<II", 0, 0))]), "more than one export trie")
        data = bytearray(make_dylib("@rpath/l.prx", trie))
        struct.pack_into("<I", data, 20, len(data))
        self.assertStubRejected(bytes(data), "load commands exceed")

    def test_rejects_malformed_tries(self):
        def library(trie):
            return make_dylib("@rpath/l.prx", trie)
        self.assertStubRejected(library(b"\0\x01_x"), "unterminated export trie edge")
        self.assertStubRejected(library(b"\0\x01\0" + padded(0)), "empty export trie edge")
        self.assertStubRejected(library(b"\0\x01_x\0" + padded(0)), "revisits a node")
        self.assertStubRejected(library(b"\0\x01_x\0" + padded(900)), "child is out of range")
        self.assertStubRejected(library(serialize(Node(children=[("_x", Node(uleb(0x40) + uleb(0x10)))]))), "unsupported export flags")
        self.assertStubRejected(library(serialize(Node(children=[("_x", Node(terminal() + b"\0"))]))), "unexpected export trie terminal data")
        self.assertStubRejected(library(serialize(Node(terminal()))), "unnamed symbol")
        data = bytearray(library(flat_trie(["_x"])))
        commands = parse_commands(bytes(data))
        offset = 32 + sum(len(body) for _, body in commands[:-1])
        struct.pack_into("<I", data, offset + 12, len(data))
        self.assertStubRejected(bytes(data), "export trie exceeds the file")

    def test_object_symbols(self):
        data = make_object([
            ("_needed", 0x01, 0, 0),
            ("_weak_needed", 0x01, 0x40, 0),
            ("_defined", 0x0F, 0, 0x10),
            ("_hidden", 0x1F, 0, 0x20),
            ("_common", 0x01, 0, 16),
            ("_absolute", 0x03, 0, 0x30),
            ("_local", 0x0E, 0, 0x40),
            ("_stab", 0x24, 0, 0x50),
            ("_needed", 0x01, 0, 0),
        ])
        result = run("symbols", self.write("part.o", data))
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["undefined"], ["_needed", "_weak_needed"])
        self.assertEqual(report["defined"], ["_absolute", "_common", "_defined", "_hidden"])

    def test_rejects_malformed_objects(self):
        result = run("symbols", self.write("bad.o", make_dylib("@rpath/l.prx", b"")))
        self.assertRegex(result.stderr, "not an MH_OBJECT")
        data = bytearray(make_object([("_x", 0x01, 0, 0)]))
        struct.pack_into("<I", data, 32 + 12, 1 << 20)
        result = run("symbols", self.write("bad.o", bytes(data)))
        self.assertRegex(result.stderr, "symbol table exceeds")
        data = bytearray(make_object([("_x", 0x01, 0, 0)]))
        struct.pack_into("<I", data, 56, 999)
        result = run("symbols", self.write("bad.o", bytes(data)))
        self.assertRegex(result.stderr, "outside its string table")

    def test_needed_libraries(self):
        result = run("needed", self.write("app.elf", make_elf(["libSceAgc.prx", "libkernel.prx", "libc.prx"])))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout), ["libSceAgc.prx", "libkernel.prx", "libc.prx"])
        result = run("needed", self.write("app.elf", make_elf(["libc.prx"], strtab_inside=False)))
        self.assertRegex(result.stderr, "outside its loaded segments")
        result = run("needed", self.write("app.elf", b"\x7fELF" + bytes([1, 1]) + bytes(58)))
        self.assertRegex(result.stderr, "64-bit little-endian ELF")

    def make_inputs(self, libraries, needed, objects, runtime=("_rx_runtime_call",)):
        frameworks = {"libMoltenVK.dylib": b"not read"}
        for name, symbols in libraries.items():
            frameworks[name] = make_dylib("@rpath/" + name, flat_trie(symbols))
        frameworks["librx_runtime.dylib"] = make_dylib("@rpath/librx_runtime.dylib", flat_trie(list(runtime)))
        frameworks.setdefault("libkernel.prx", make_dylib("@rpath/libkernel.prx", flat_trie(["_kernel_unused"])))
        frameworks.setdefault("libc.prx", make_dylib("@rpath/libc.prx", flat_trie(["_c_unused"])))
        extra = [(APP + "Frameworks/" + name, data, 0o100644) for name, data in frameworks.items()]
        base = self.root / "base.ipa"
        make_base(base, frameworks=[], extra=extra, game=b"previous game library")
        application = self.write("app.elf", make_elf(needed))
        paths = []
        for index, symbols in enumerate(objects):
            paths.append(self.write(f"Part{index:04}.o", make_object(symbols)))
        return base, application, paths

    def test_write_plans_like_the_converter(self):
        base, application, objects = self.make_inputs(
            {"libSceAgc.prx": ["_agc", "_shared"], "libSceZed.prx": ["_zed", "_shared"], "libSceAlpha.prx": ["_alpha", "_zed"],
             "libkernel.prx": ["_kernel", "_shared"], "libc.prx": ["_memcpy_guest"]},
            ["libkernel.prx", "libSceMissing.prx", "libkernel.prx"],
            [[("_shared", 0x01, 0, 0), ("_agc", 0x01, 0, 0), ("_zed", 0x01, 0, 0), ("_local_part", 0x0F, 0, 0x10)],
             [("_local_part", 0x01, 0, 0), ("_rx_runtime_call", 0x01, 0, 0), ("___stack_chk_fail", 0x01, 0, 0),
              ("_alpha", 0x01, 0x40, 0), ("_it's", 0x01, 0, 0)]])
        output = self.root / "inputs"
        result = run("write", base, "RxPlayer", application, output, *objects)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["libraries"], ["libkernel.prx", "libSceAgc.prx", "libSceAlpha.prx"])
        self.assertEqual(report["system"], ["___stack_chk_fail", "_it's"])
        self.assertEqual(report["files"], ["libkernel.prx", "libSceAgc.prx", "libSceAlpha.prx", "librx_runtime.dylib", "libSystem.tbd"])
        self.assertEqual(report["objects"], 2)
        self.assertEqual(report["neededSymbols"], 7)
        self.assertEqual(report["librariesRead"], 6)
        self.assertEqual(sorted(path.name for path in output.iterdir()), sorted(report["files"]))
        self.assertEqual(sum(path.stat().st_size for path in output.iterdir()), report["stubBytes"])
        self.assertEqual((output / "libSystem.tbd").read_text(),
                         "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\n"
                         "current-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n"
                         "    symbols: [ 'dyld_stub_binder', '___stack_chk_fail', '_it''s' ]\n...\n")
        self.assertEqual(json.loads(run("stub", output / "libSceAgc.prx", self.root / "again.prx").stdout)["exports"], ["_agc", "_shared"])
        repeat = self.root / "repeat"
        self.assertEqual(run("write", base, "RxPlayer", application, repeat, *objects).returncode, 0)
        for name in report["files"]:
            self.assertEqual((output / name).read_bytes(), (repeat / name).read_bytes())

    def test_write_reads_a_base_that_holds_a_game_over_one_gibibyte(self):
        base, application, objects = self.make_inputs(
            {"libSceAgc.prx": ["_agc"]}, ["libSceAgc.prx"], [[("_agc", 0x01, 0, 0), ("_rx_runtime_call", 0x01, 0, 0)]])
        small = self.root / "small"
        self.assertEqual(run("write", base, "RxPlayer", application, small, *objects).returncode, 0)
        info = zipfile.ZipInfo(APP + "Frameworks/Game-PPSA00001.dylib")
        info.external_attr = 0o100755 << 16
        info.compress_type = zipfile.ZIP_DEFLATED
        info.file_size = (1 << 30) + 1
        block = bytes(1 << 24)
        with zipfile.ZipFile(base, "a", compresslevel=1) as archive, archive.open(info, "w") as member:
            for _ in range(64):
                member.write(block)
            member.write(b"\0")
        large = self.root / "large"
        result = run("write", base, "RxPlayer", application, large, *objects)
        self.assertEqual(result.returncode, 0, result.stderr)
        for name in json.loads(result.stdout)["files"]:
            self.assertEqual((small / name).read_bytes(), (large / name).read_bytes())

    def test_write_stubs_imports_the_system_lacks(self):
        base, application, objects = self.make_inputs(
            {"libSceAgc.prx": ["_agc"], "libc.prx": ["_NotImplemented_nid_no_patch", "_memcpy_guest"]},
            ["libSceAgc.prx"],
            [[("_agc", 0x01, 0, 0), ("___stack_chk_fail", 0x01, 0, 0), ("_otIKRcJlh1A", 0x01, 0, 0), ("_a+b-c", 0x01, 0, 0)]])
        output = self.root / "inputs"
        result = run("write-system", "___stack_chk_fail", base, "RxPlayer", application, output, *objects)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["libraries"], ["libSceAgc.prx", "libc.prx"])
        self.assertEqual(report["system"], ["___stack_chk_fail"])
        self.assertEqual(report["missing"], ["_a+b-c", "_otIKRcJlh1A"])
        self.assertEqual(report["missingSource"], "MissingImports.s")
        self.assertNotIn("MissingImports.s", report["files"])
        source = (output / "MissingImports.s").read_text()
        self.assertIn('.globl "_otIKRcJlh1A"\n"_otIKRcJlh1A":\n', source)
        self.assertIn('.globl "_a+b-c"\n', source)
        self.assertEqual(source.count("    b _NotImplemented_nid_no_patch\n"), 2)
        self.assertIn('.asciz "otIKRcJlh1A"', source)
        stub = (output / "libSystem.tbd").read_text()
        self.assertNotIn("otIKRcJlh1A", stub)

    def test_write_without_lookup_keeps_every_leftover_as_system(self):
        base, application, objects = self.make_inputs({"libc.prx": ["_c"]}, [], [[("_otIKRcJlh1A", 0x01, 0, 0)]])
        result = run("write", base, "RxPlayer", application, self.root / "inputs", *objects)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["system"], ["_otIKRcJlh1A"])
        self.assertEqual(report["missing"], [])
        self.assertEqual(report["missingSource"], "")

    def test_write_needs_a_handler_for_missing_imports(self):
        base, application, objects = self.make_inputs({"libc.prx": ["_c"]}, [], [[("_otIKRcJlh1A", 0x01, 0, 0)]])
        output = self.root / "inputs"
        result = run("write-system", "", base, "RxPlayer", application, output, *objects)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no library exports _NotImplemented_nid_no_patch", result.stderr)
        self.assertFalse(output.exists())

    def test_write_rejects_unprovided_runtime_symbols(self):
        base, application, objects = self.make_inputs({}, [], [[("__ZN2rx7MissingEv", 0x01, 0, 0), ("_Open_nid_no_patch", 0x01, 0, 0)]])
        output = self.root / "inputs"
        result = run("write", base, "RxPlayer", application, output, *objects)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no library exports _Open_nid_no_patch, __ZN2rx7MissingEv", result.stderr)
        self.assertFalse(output.exists())

    def test_write_refuses_existing_output_and_cleans_up_on_failure(self):
        base, application, objects = self.make_inputs({"libSceAgc.prx": ["_agc"]}, [], [[("_agc", 0x01, 0, 0)]])
        output = self.root / "inputs"
        output.mkdir()
        result = run("write", base, "RxPlayer", application, output, *objects)
        self.assertRegex(result.stderr, "refusing to overwrite")
        output.rmdir()
        broken = self.write("broken.o", b"not an object")
        result = run("write", base, "RxPlayer", application, output, *objects, broken)
        self.assertRegex(result.stderr, "broken.o is not a thin ARM64")
        self.assertFalse(output.exists())

    def test_write_rejects_bad_base_library(self):
        base, application, objects = self.make_inputs({"libSceAgc.prx": ["_agc"]}, [], [[("_agc", 0x01, 0, 0)]])
        broken = self.root / "broken.ipa"
        make_base(broken, frameworks=[], extra=[(APP + "Frameworks/libkernel.prx", b"x" * 64, 0o100644),
                                                 (APP + "Frameworks/libc.prx", b"x" * 64, 0o100644),
                                                 (APP + "Frameworks/librx_runtime.dylib", b"x" * 64, 0o100644),
                                                 (APP + "Frameworks/libMoltenVK.dylib", b"x" * 64, 0o100644)])
        result = run("write", broken, "RxPlayer", application, self.root / "inputs", *objects)
        self.assertRegex(result.stderr, "library lib(c|kernel).prx is not a thin ARM64")
        self.assertFalse((self.root / "inputs").exists())


def tool(*names):
    return next((found for name in names if (found := shutil.which(name))), None)


@unittest.skipUnless(tool("clang-18", "clang") and tool("ld64.lld-18", "ld64.lld"), "clang and ld64.lld are needed to link")
class StubLinkTests(unittest.TestCase):
    def test_stub_link_matches_real_library_link(self):
        clang, lld = tool("clang-18", "clang"), tool("ld64.lld-18", "ld64.lld")
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "lib.c").write_text("_Thread_local int plain_tlv = 3;\nint value = 4;\nint function(void) { return value; }\n"
                                        "__attribute__((weak)) int weak_value = 5;\n")
            (root / "client.c").write_text("extern _Thread_local int plain_tlv;\nextern int value, weak_value;\nint function(void);\n"
                                           "int use(void) { return plain_tlv + value + weak_value + function(); }\n")
            target = ["--target=arm64-apple-ios18.0", "-O1", "-fPIC", "-nostdinc", "-c"]
            for name in ("lib", "client"):
                subprocess.run([clang, *target, root / f"{name}.c", "-o", root / f"{name}.o"], check=True)
            (root / "system.tbd").write_text("--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\n"
                                             "current-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n"
                                             "    symbols: [ 'dyld_stub_binder', '__tlv_bootstrap' ]\n...\n")
            link = [lld, "-dylib", "-arch", "arm64", "-platform_version", "ios", "18.0", "18.0"]
            subprocess.run([*link, "-install_name", "@rpath/libT.prx", "-o", root / "libT.prx", root / "lib.o", root / "system.tbd"], check=True)
            result = run("stub", root / "libT.prx", root / "stub.prx")
            self.assertEqual(result.returncode, 0, result.stderr)
            outputs = []
            for name, library in (("real", root / "libT.prx"), ("stub", root / "stub.prx")):
                (root / name).mkdir()
                subprocess.run([*link, "-install_name", "@rpath/C.dylib", "-o", root / name / "C.dylib", root / "client.o", library, root / "system.tbd"], check=True)
                outputs.append((root / name / "C.dylib").read_bytes())
            self.assertNotEqual(outputs[0], b"")
            self.assertEqual(len(outputs[0]), len(outputs[1]))
            difference = [index for index, (left, right) in enumerate(zip(*outputs)) if left != right]
            uuid = outputs[0].find(struct.pack("<II", 0x1B, 24))
            self.assertTrue(all(uuid + 8 <= index < uuid + 24 for index in difference), difference[:8])


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: test_link_inputs.py <link_inputs_host>")
    HOST = sys.argv.pop(1)
    unittest.main(verbosity=1)
