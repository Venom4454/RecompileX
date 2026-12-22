import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HOST = None
REPOSITORY = Path(__file__).resolve().parents[3]
RX_INCLUDE = REPOSITORY / "core" / "recompiler" / "include"
TARGET = "arm64-apple-ios18.0"
SOURCE = """#include "rx/Std.hpp"
extern "C" int external_value;
extern "C" std::uint64_t mix(std::uint64_t left, double right) {
    std::uint64_t copy = 0;
    std::memcpy(&copy, &left, sizeof copy);
    return copy + static_cast<std::uint64_t>(std::sqrt(right)) + static_cast<std::uint64_t>(external_value) +
           std::numeric_limits<std::uint32_t>::max();
}
"""
ASSEMBLY = """    .section __DATA,__rx_image
    .p2align 3
    .globl _rx_guest_image
    .private_extern _rx_guest_image
_rx_guest_image:
    .incbin "Image.bin", 0x0, 0x10
    .quad _rx_guest_image+0x8
    .quad _external_value
"""
SYSTEM = ("--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\n"
          "current-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n"
          "    symbols: [ 'dyld_stub_binder', '___stack_chk_fail', '___stack_chk_guard' ]\n...\n")
LINK = ["-dylib", "-arch", "arm64", "-platform_version", "ios", "18.0", "18.0", "-install_name", "@rpath/Game.dylib", "-rpath", "@loader_path", "-rpath", "@executable_path/Frameworks"]
COMPILE = [f"--target={TARGET}", "-std=c++20", "-w", "-O1", "-ffp-contract=off", "-fPIC", "-mcpu=apple-a12", "-nostdinc", "-nostdinc++", "-DRX_FREESTANDING"]


def tool(*names):
    return next((found for name in names if (found := shutil.which(name))), None)


def host(*arguments):
    result = subprocess.run([HOST, *map(str, arguments)], capture_output=True, text=True)
    report = json.loads(result.stdout) if result.stdout.strip().startswith("{") else None
    return result, report


class ToolchainTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.root = Path(self.directory.name)
        self.generated = self.root / "generated"
        self.generated.mkdir()
        self.image = self.root / "image"
        self.image.mkdir()
        (self.generated / "Part0000.cpp").write_text(SOURCE)
        (self.generated / "Module.cpp").write_text('#include "rx/Std.hpp"\nextern "C" int external_value = 7;\n')
        (self.image / "Image.cpp").write_text('#include "rx/Std.hpp"\nextern "C" const std::uint64_t rx_guest_image_low = 0x400000ull;\n')
        (self.image / "Image.s").write_text(ASSEMBLY)
        (self.image / "Image.bin").write_bytes(bytes(range(16)))
        (self.root / "libSystem.tbd").write_text(SYSTEM)

    def tearDown(self):
        self.directory.cleanup()

    def test_compiles_from_in_memory_headers(self):
        self.assertFalse(Path("/recompilex").exists())
        result, report = host("compile", RX_INCLUDE, self.generated, self.generated / "Part0000.cpp", self.root / "part.o")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertEqual(report, {"success": True, "canRunAgain": True, "diagnostics": ""})
        self.assertEqual((self.root / "part.o").read_bytes()[:4], b"\xcf\xfa\xed\xfe")
        clang = tool("clang++-18", "clang++")
        if clang:
            subprocess.run([clang, *COMPILE, "-I", RX_INCLUDE, "-I", self.generated, "-c", self.generated / "Part0000.cpp",
                            "-o", self.root / "cli.o"], check=True)
            self.assertEqual((self.root / "part.o").read_bytes(), (self.root / "cli.o").read_bytes())

    def test_reports_compile_errors(self):
        (self.generated / "Broken.cpp").write_text('#include "rx/Std.hpp"\nint broken( {\n')
        result, report = host("compile", RX_INCLUDE, self.generated, self.generated / "Broken.cpp", self.root / "broken.o")
        self.assertEqual(result.returncode, 1)
        self.assertFalse(report["success"])
        self.assertIn("Broken.cpp:2", report["diagnostics"])
        self.assertIn("error:", report["diagnostics"])
        self.assertFalse((self.root / "broken.o").exists())
        (self.generated / "Missing.cpp").write_text('#include "rx/Missing.hpp"\n')
        result, report = host("compile", RX_INCLUDE, self.generated, self.generated / "Missing.cpp", self.root / "missing.o")
        self.assertFalse(report["success"])
        self.assertIn("'rx/Missing.hpp' file not found", report["diagnostics"])

    def test_assembles_with_preprocessing_and_incbin(self):
        result, report = host("assemble", self.image, self.image / "Image.s", self.root / "image.o")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertTrue(report["success"])
        self.assertEqual(sorted(path.name for path in self.root.iterdir()), ["generated", "image", "image.o", "libSystem.tbd"])
        clang = tool("clang-18", "clang")
        if clang:
            subprocess.run([clang, f"--target={TARGET}", "-c", "-I", self.image, self.image / "Image.s", "-o", self.root / "cli.o"], check=True)
            self.assertEqual((self.root / "image.o").read_bytes(), (self.root / "cli.o").read_bytes())
        result, report = host("assemble", self.root, self.image / "Image.s", self.root / "missing.o")
        self.assertFalse(report["success"] if report else False)
        self.assertFalse((self.root / "missing.o").exists())

    def test_links_twice_in_one_process_and_reports_failures(self):
        objects = []
        for name in ("Module", "Part0000"):
            result, _ = host("compile", RX_INCLUDE, self.generated, self.generated / f"{name}.cpp", self.root / f"{name}.o")
            self.assertEqual(result.returncode, 0, result.stdout)
            objects.append(self.root / f"{name}.o")
        output = self.root / "out" / "Game.dylib"
        output.parent.mkdir()
        result, report = host("link", "ld64.lld", *LINK, "-o", output, *objects, self.root / "libSystem.tbd")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertEqual(report, {"success": True, "canRunAgain": True, "diagnostics": ""})
        built = output.read_bytes()
        lld = tool("ld64.lld-18", "ld64.lld")
        if lld:
            output.unlink()
            subprocess.run([lld, *LINK, "-o", output, *objects, self.root / "libSystem.tbd"], check=True)
            self.assertEqual(built, output.read_bytes())
        result, report = host("link", "ld64.lld", *LINK, "-o", self.root / "bad.dylib", objects[1], self.root / "libSystem.tbd")
        self.assertEqual(result.returncode, 1)
        self.assertFalse(report["success"])
        self.assertTrue(report["canRunAgain"])
        self.assertIn("undefined symbol: _external_value", report["diagnostics"])

    def test_game_pipeline_matches_command_line_tools(self):
        objects = self.root / "objects"
        output = self.root / "out" / "Game.dylib"
        output.parent.mkdir()
        result, report = host("game", RX_INCLUDE, self.generated, self.image, objects, output, 2, self.root / "libSystem.tbd")
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertTrue(report["success"])
        self.assertEqual(report["compiled"], 4)
        self.assertIn("compiler boundaries frontend=3 optimizer=3 released=3", result.stderr)
        self.assertEqual(sorted(path.name for path in objects.iterdir()), ["Image.o", "Image_s.o", "Module.o", "Part0000.o"])
        clang, clang_cpp, lld = tool("clang-18", "clang"), tool("clang++-18", "clang++"), tool("ld64.lld-18", "ld64.lld")
        if not (clang and clang_cpp and lld):
            self.skipTest("clang and ld64.lld are needed to compare with the command-line tools")
        reference = self.root / "reference"
        reference.mkdir()
        for source in [self.generated / "Part0000.cpp", self.generated / "Module.cpp", self.image / "Image.cpp"]:
            subprocess.run([clang_cpp, *COMPILE, "-I", RX_INCLUDE, "-I", self.generated, "-c", source, "-o", reference / (source.stem + ".o")], check=True)
        subprocess.run([clang, f"--target={TARGET}", "-c", "-I", self.image, self.image / "Image.s", "-o", reference / "Image_s.o"], check=True)
        for path in objects.iterdir():
            self.assertEqual(path.read_bytes(), (reference / path.name).read_bytes(), path.name)
        built = output.read_bytes()
        output.unlink()
        subprocess.run([lld, *LINK, "-o", output, *sorted(reference.iterdir()), self.root / "libSystem.tbd"], check=True)
        self.assertEqual(built, output.read_bytes())

    def test_builds_compile_and_link_challenge(self):
        directory = self.root / "challenge"
        result = subprocess.run([HOST, "challenge", RX_INCLUDE, directory, "4321"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        report = json.loads(result.stdout)
        self.assertEqual((report["compiled"], report["linked"], report["expected"]), (True, True, 4321))
        library = Path(report["library"])
        self.assertEqual(library.name, "RxProbeChallenge.dylib")
        self.assertEqual(library.read_bytes()[:4], b"\xcf\xfa\xed\xfe")
        objdump = tool("llvm-objdump-18", "llvm-objdump")
        if objdump:
            text = subprocess.run([objdump, "--macho", "-d", "--exports-trie", "--private-headers", library], capture_output=True, text=True, check=True).stdout
            self.assertIn("_rx_probe", text)
            self.assertIn("bl\t_rx_challenge_part", text)
            self.assertIn(f"mov\tw0, #{hex(4321 - 4321 // 2)}", text)
            self.assertIn("name @rpath/RxProbeChallenge.dylib", text)
        result = subprocess.run([HOST, "challenge", RX_INCLUDE, directory, "4321"], capture_output=True, text=True)
        self.assertIn("challenge directory already exists", result.stderr)
        result = subprocess.run([HOST, "challenge", RX_INCLUDE, self.root / "zero", "0"], capture_output=True, text=True)
        self.assertIn("must not be zero", result.stderr)

    def test_embedded_headers_match_the_repository(self):
        result = subprocess.run([HOST, "headers", RX_INCLUDE], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        report = json.loads(result.stdout)
        self.assertTrue(report["identical"])
        self.assertEqual(report["headers"], len(list((RX_INCLUDE / "rx").glob("*.hpp"))))

    def test_compiles_a_copied_part_with_its_module_header(self):
        downloads = self.root / "downloads"
        downloads.mkdir()
        (downloads / "Module.hpp").write_text('#include "rx/Std.hpp"\nextern "C" std::uint64_t mix(std::uint64_t left, double right);\n')
        (downloads / "Part0007.cpp").write_text('#include "Module.hpp"\nextern "C" std::uint64_t twice(std::uint64_t value) { return mix(value, 4.0) * 2; }\n')
        result = subprocess.run([HOST, "part", RX_INCLUDE, downloads / "Part0007.cpp", downloads / "Module.hpp", self.root / "part"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        report = json.loads(result.stdout)
        self.assertTrue(report["success"])
        self.assertEqual(Path(report["object"]).name, "Part0007.o")
        self.assertEqual(sorted(path.name for path in (self.root / "part").iterdir()), ["Module.hpp", "Part0007.cpp", "Part0007.o"])
        clang = tool("clang++-18", "clang++")
        if clang:
            subprocess.run([clang, *COMPILE, "-I", RX_INCLUDE, "-I", downloads, "-c", downloads / "Part0007.cpp", "-o", self.root / "cli.o"], check=True)
            self.assertEqual(Path(report["object"]).read_bytes(), (self.root / "cli.o").read_bytes())
        result = subprocess.run([HOST, "part", RX_INCLUDE, downloads / "Module.hpp", downloads / "Part0007.cpp", self.root / "other"], capture_output=True, text=True)
        self.assertIn("must be a .cpp file", result.stderr)

    def test_game_refuses_existing_objects_directory(self):
        (self.root / "objects").mkdir()
        result, _ = host("game", RX_INCLUDE, self.generated, self.image, self.root / "objects", self.root / "Game.dylib", 1, self.root / "libSystem.tbd")
        self.assertEqual(result.returncode, 1)
        self.assertIn("objects directory already exists", result.stderr)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: test_toolchain.py <toolchain_host>")
    HOST = sys.argv.pop(1)
    unittest.main(verbosity=1)
