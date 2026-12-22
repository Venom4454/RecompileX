import argparse
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time

from TranslationStreaming import inventory, write_fixture


INCLUDE = Path(__file__).resolve().parents[1] / "include"
MIB = 1024 * 1024
CONFIGS = {
    "O0": ["-O0"],
    "O1": ["-O1"],
    "Oz": ["-Oz"],
    "compact": ["-O1", "-DRX_COMPACT_ARITHMETIC"],
    "compact0": ["-O0", "-DRX_COMPACT_ARITHMETIC"],
}


def fixture(path, kib, count, branches):
    size = kib * 1024
    if size % count:
        raise ValueError("choose equal-sized functions")
    write_fixture(path, kib // 1024 + 2, kib, count)
    block = bytes.fromhex("4801f8 a801 7403 4831f0" if branches else "4801f8 4831f0")
    repeats = (size // count - 1) // len(block)
    code = (block * repeats).ljust(size // count - 1, b"\x90") + b"\xc3"
    with path.open("r+b") as output:
        output.seek(4096)
        for _ in range(count):
            output.write(code)
    return repeats


def driver(path, repeats, branches):
    path.write_text('''#include "rx/GuestContext.hpp"
#include <chrono>
#include <cstdio>
namespace rx_guest { void F_100000000(rx::GuestContext*); }
int main() {
    rx::GuestContext c{};
    c.gpr[7] = 0x123456789abcdef1ull;
    c.gpr[6] = 0x72322145689abcd2ull;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 1024; ++i) rx_guest::F_100000000(&c);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    std::uint64_t expected = 0;
    for (int i = 0; i < 1024 * REPEATS; ++i) {
        expected += c.gpr[7];
        if (CONDITION) expected ^= c.gpr[6];
    }
    if (c.gpr[0] != expected || c.gpr[4] != 8192) return 1;
    std::printf("%.9f", std::chrono::duration<double>(elapsed).count());
}
'''.replace("REPEATS", str(repeats)).replace("CONDITION", "expected & 1" if branches else "true"))


def compile_object(command):
    start = time.monotonic()
    with subprocess.Popen(command) as proc:
        _, status, usage = os.wait4(proc.pid, 0)
        proc.returncode = os.waitstatus_to_exitcode(status)
        if proc.returncode:
            raise subprocess.CalledProcessError(proc.returncode, command)
    return time.monotonic() - start, usage.ru_maxrss * (1 if sys.platform == "darwin" else 1024)


def translate(command):
    with tempfile.TemporaryFile() as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=False)
        log.flush()
        log.seek(0, 2)
        size = log.tell()
        log.seek(max(0, size - 64 * 1024))
        tail = log.read(64 * 1024).decode("utf-8", errors="replace")
    if result.returncode:
        if size > 64 * 1024:
            tail = "[earlier diagnostics omitted; retained tail follows]\n" + tail
        raise subprocess.CalledProcessError(result.returncode, command, output=tail)
    expected = ", 0 without a translation, 0 traps,"
    summary = next((line for line in reversed(tail.splitlines()) if expected in line), None)
    if summary is None:
        raise RuntimeError(f"translator summary was absent from its bounded diagnostic tail:\n{tail}")
    return summary


def cross_unit(root, rx, common):
    elf = root / "calls.elf"
    write_fixture(elf, 1, 64, 4096)
    with elf.open("r+b") as output:
        output.seek(4096)
        output.write((b"\xb8\x2a\0\0\0\xc3" + b"\x90" * 10) * 4096)
        output.seek(4096)
        output.write(b"\xe8" + struct.pack("<i", 4095 * 16 - 5) + b"\xc3")
    out = root / "calls"
    command = [rx, elf, "--output-dir", out, "--parts", "2", "--target-part-bytes", str(2 * MIB)]
    translate(command)
    first = inventory(out)
    translate(command)
    parts = sorted(out.glob("Part*.cpp"))
    if first != inventory(out) or len(parts) < 2:
        raise RuntimeError("non-deterministic or missing cross-unit output")
    harness = root / "calls.cpp"
    harness.write_text('''#include "Module.hpp"
namespace rx {
void RegisterGuestModule(GuestFunction (*)(std::uint64_t), const std::uint64_t*) {}
}
int main() {
    rx::GuestContext c{};
    std::uint64_t stack[4]{};
    auto initial = reinterpret_cast<std::uint64_t>(&stack[2]);
    c.gpr[4] = initial;
    auto first = rx_lookup(0x100000000ull);
    if (!first || !rx_lookup(0x10000fff0ull) || rx_lookup(1)) return 1;
    first(&c);
    return c.gpr[0] != 42 || c.gpr[4] != initial + 8 || stack[1] != 0x100000005ull;
}
''')
    for config in ("O1", "compact0"):
        subprocess.run(common + CONFIGS[config] + ["-I", out, harness, *parts, out / "Module.cpp", "-o", root / "cross"], check=True)
        subprocess.run([root / "cross"], check=True)
    print("Cross-unit lookup, return stack and deterministic output passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--rx", required=True)
    parser.add_argument("--cxx", default="clang++")
    parser.add_argument("--kib", type=int, default=8)
    parser.add_argument("--functions", type=int, default=1)
    parser.add_argument("--dense", action="store_true")
    parser.add_argument("--budgets", nargs="+", type=int, default=[8])
    parser.add_argument("--configs", nargs="+", choices=CONFIGS, default=list(CONFIGS))
    parser.add_argument("--arm64-object", action="store_true")
    parser.add_argument("--cross-unit", action="store_true")
    parser.add_argument("--trace", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary)
        elf = root / "input.elf"
        repeats = fixture(elf, args.kib, args.functions, not args.dense)
        main_cpp = root / "driver.cpp"
        driver(main_cpp, repeats, not args.dense)
        common = [args.cxx, "-std=c++20", "-I", str(INCLUDE)]
        if args.cross_unit:
            cross_unit(root, args.rx, common)
        for budget in args.budgets:
            out = root / "parts"
            summary = translate([args.rx, elf, "--output-dir", out, "--parts", "1",
                                 "--target-part-bytes", str(budget * MIB)])
            print(summary, flush=True)
            parts = sorted(out.glob("Part*.cpp"))
            for config in args.configs:
                elapsed = peak = total = 0
                objects = []
                phases = {}
                for part in parts:
                    obj = part.with_suffix(".o")
                    command = common + CONFIGS[config] + ["-ffp-contract=off", "-fPIC", "-DRX_FREESTANDING",
                                                          "-nostdinc", "-nostdinc++", "-c", part, "-o", obj]
                    if args.arm64_object:
                        command += ["--target=arm64-apple-ios18.0", "-mcpu=apple-a12"]
                    if args.trace:
                        command.extend(["-ftime-trace", "-ftime-trace-granularity=1000000"])
                    seconds, rss = compile_object(command)
                    if args.trace:
                        events = json.loads(obj.with_suffix(".json").read_text())["traceEvents"]
                        for event in events:
                            name = event["name"]
                            if name in ("Total Frontend", "Total CodeGen Function", "Total Optimizer", "Total CodeGenPasses"):
                                phases[name] = phases.get(name, 0) + event["dur"]
                    elapsed += seconds
                    peak = max(peak, rss)
                    total += obj.stat().st_size
                    objects.append(obj)
                runtime = None
                if not args.arm64_object:
                    subprocess.run(common + ["-O2", main_cpp, *objects, "-o", root / "run"], check=True)
                    runtime = float(subprocess.check_output([root / "run"]))
                print(json.dumps(dict(config=config, budget_mib=budget, parts=len(parts),
                                      largest=max(p.stat().st_size for p in parts), seconds=round(elapsed, 3),
                                      trace_us=phases, peak_rss=peak, objects=total, native_1024_seconds=runtime)), flush=True)


if __name__ == "__main__":
    main()
