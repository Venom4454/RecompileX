import argparse
import hashlib
import re
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def write_fixture(path, payload_mib=1, executable_kib=64, functions=256, data_base=0x9000000000):
    payload_size = payload_mib * 1024 * 1024
    executable_size = executable_kib * 1024
    if payload_size <= 0x1000 + executable_size or functions < 1 or executable_size < functions * 12:
        raise ValueError("fixture dimensions are inconsistent")
    image_base = 0x100000000
    distant_data_base = data_base
    text_offset = 0x1000
    data_offset = text_offset + executable_size
    string_table = bytearray(b"\0")
    symbols = [bytes(24)]
    function_size = executable_size // functions
    code = bytearray(b"\x90" * executable_size)
    for index in range(functions):
        start = index * function_size
        end = (index + 1) * function_size if index + 1 < functions else executable_size
        name = f"stream_fn_{index:08d}".encode() + b"\0"
        name_offset = len(string_table)
        string_table.extend(name)
        target = ((index + 1) % functions) * function_size
        displacement = target - (start + 5)
        code[start:start + 5] = b"\xe8" + struct.pack("<i", displacement)
        if index == 0:
            code[start + 5:start + 7] = b"\x75\x02"
            code[start + 9:start + 11] = b"\xff\xe0"
        code[end - 1] = 0xC3
        symbols.append(struct.pack("<IBBHQQ", name_offset, 2, 0, 1, image_base + start, end - start))
    symbol_table = b"".join(symbols)
    symbol_offset = payload_size
    strings_offset = symbol_offset + len(symbol_table)
    section_names = b"\0.text\0.symtab\0.strtab\0.shstrtab\0"
    section_names_offset = strings_offset + len(string_table)
    section_headers_offset = (section_names_offset + len(section_names) + 7) & ~7
    dynamic_offset = data_offset
    dynamic_address = distant_data_base
    rela_offset = data_offset + 0x100
    rela_address = distant_data_base + 0x100
    plt_rela_offset = data_offset + 0x118
    plt_rela_address = distant_data_base + 0x118
    dynamic_symbols_offset = data_offset + 0x130
    dynamic_symbols_address = distant_data_base + 0x130
    dynamic_strings_offset = data_offset + 0x160
    dynamic_strings_address = distant_data_base + 0x160
    dynamic_entries = [
        (7, rela_address), (8, 24), (9, 24), (6, dynamic_symbols_address), (11, 24),
        (5, dynamic_strings_address), (23, plt_rela_address), (2, 24), (20, 7), (0, 0)
    ]
    dynamic_table = b"".join(struct.pack("<qQ", tag, value) for tag, value in dynamic_entries)
    dynamic_relocations = struct.pack("<QQq", distant_data_base + 0x300, 8, 0)
    plt_relocations = struct.pack("<QQq", distant_data_base + 0x308, (1 << 32) | 7, 0)
    dynamic_symbol_table = bytes(24) + struct.pack("<IBBHQQ", 1, 0x12, 0, 0, 0, 0)
    dynamic_string_table = b"\0setjmp\0"
    ident = b"\x7fELF" + bytes((2, 1, 1, 0)) + bytes(8)
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, image_base, 64, section_headers_offset, 0, 64, 56, 3, 64, 5, 4)
    executable_header = struct.pack("<IIQQQQQQ", 1, 5, text_offset, image_base, image_base, executable_size, executable_size, 0x1000)
    data_file_size = payload_size - data_offset
    data_header = struct.pack("<IIQQQQQQ", 1, 4, data_offset, distant_data_base, distant_data_base, data_file_size, data_file_size, 0x1000)
    dynamic_header = struct.pack("<IIQQQQQQ", 2, 4, dynamic_offset, dynamic_address, dynamic_address, len(dynamic_table), len(dynamic_table), 8)
    sections = [bytes(64)]
    sections.append(struct.pack("<IIQQQQIIQQ", 1, 1, 6, image_base, text_offset, executable_size, 0, 0, 16, 0))
    sections.append(struct.pack("<IIQQQQIIQQ", 7, 2, 0, 0, symbol_offset, len(symbol_table), 3, 1, 8, 24))
    sections.append(struct.pack("<IIQQQQIIQQ", 15, 3, 0, 0, strings_offset, len(string_table), 0, 0, 1, 0))
    sections.append(struct.pack("<IIQQQQIIQQ", 23, 3, 0, 0, section_names_offset, len(section_names), 0, 0, 1, 0))
    path.parent.mkdir(parents=True, exist_ok=True)
    block = hashlib.sha256(b"RecompileX deterministic synthetic ELF data segment").digest() * 2048
    with path.open("wb") as output:
        output.write(header)
        output.write(executable_header)
        output.write(data_header)
        output.write(dynamic_header)
        output.seek(text_offset)
        output.write(code)
        output.seek(data_offset)
        remaining = data_file_size
        while remaining:
            chunk = block[:min(len(block), remaining)]
            output.write(chunk)
            remaining -= len(chunk)
        output.seek(dynamic_offset)
        output.write(dynamic_table)
        output.seek(rela_offset)
        output.write(dynamic_relocations)
        output.seek(plt_rela_offset)
        output.write(plt_relocations)
        output.seek(dynamic_symbols_offset)
        output.write(dynamic_symbol_table)
        output.seek(dynamic_strings_offset)
        output.write(dynamic_string_table)
        output.seek(symbol_offset)
        output.write(symbol_table)
        output.write(string_table)
        output.write(section_names)
        output.seek(section_headers_offset)
        for section in sections:
            output.write(section)
    return executable_size


def run_translation(executable, fixture, output_dir, parts):
    process = subprocess.Popen([executable, str(fixture), "--output-dir", str(output_dir), "--parts", str(parts)],
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    peak_rss = 0
    samples = 0
    started = time.perf_counter()
    while process.poll() is None:
        if sys.platform.startswith("linux"):
            status = Path(f"/proc/{process.pid}/status")
            if status.exists():
                for line in status.read_text().splitlines():
                    if line.startswith("VmRSS:"):
                        peak_rss = max(peak_rss, int(line.split()[1]) * 1024)
                        samples += 1
                        break
        elif sys.platform == "darwin":
            sample = subprocess.run(["ps", "-o", "rss=", "-p", str(process.pid)], check=False,
                                    capture_output=True, text=True)
            if sample.returncode == 0 and sample.stdout.strip().isdigit():
                peak_rss = max(peak_rss, int(sample.stdout.strip()) * 1024)
                samples += 1
        time.sleep(0.01)
    stdout, stderr = process.communicate()
    elapsed = time.perf_counter() - started
    if process.returncode:
        raise RuntimeError(f"rx failed ({process.returncode}): {stdout}\n{stderr}")
    return stdout, stderr, elapsed, peak_rss, samples


def inventory(directory):
    result = {}
    for path in directory.iterdir():
        result[path.name] = (path.stat().st_size, hashlib.sha256(path.read_bytes()).hexdigest())
    return result


def verify_indirect_dispatch(directory):
    cases = []
    for path in directory.glob("Part*.cpp"):
        source = path.read_text()
        if "rx_jump_target" in source:
            cases.extend(re.findall(r"^\s*case (0x[0-9a-f]+ull): goto L_", source, re.MULTILINE))
    if not cases:
        raise RuntimeError("synthetic indirect jump did not emit a dispatch table")
    if len(cases) != len(set(cases)):
        raise RuntimeError("indirect-jump dispatch contains duplicate case labels")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rx")
    parser.add_argument("--payload-mib", type=int, default=1)
    parser.add_argument("--executable-kib", type=int, default=64)
    parser.add_argument("--functions", type=int, default=256)
    parser.add_argument("--parts", type=int, default=8)
    parser.add_argument("--repeat", type=int, default=2)
    parser.add_argument("--guest-image-test")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="recompilex-translation-") as temporary:
        root = Path(temporary)
        fixture = root / "synthetic.elf"
        executable_bytes = write_fixture(fixture, args.payload_mib, args.executable_kib, args.functions)
        runs = []
        for index in range(args.repeat):
            output = root / f"output-{index}"
            stdout, stderr, elapsed, peak_rss, samples = run_translation(args.rx, fixture, output, args.parts)
            runs.append(inventory(output))
            rss = str(peak_rss) if samples else "unavailable"
            print(f"run={index + 1} payload_bytes={fixture.stat().st_size} exec_segment_bytes={executable_bytes} functions={args.functions} elapsed_seconds={elapsed:.3f} sampled_peak_rss_bytes={rss} rss_samples={samples}")
            print(stdout.strip())
            if stderr.strip():
                print(stderr.strip())
            match = re.search(r"rx: (\d+) functions, (\d+) instructions, (\d+) without a translation, (\d+) traps, (\d+) generated source bytes, (\d+) largest function bytes, (\d+) largest compilation unit bytes", stdout)
            if not match:
                raise RuntimeError("rx did not emit the expected translation metrics")
            translated, instructions, unsupported, traps, generated, largest_function, largest_unit = map(int, match.groups())
            actual_source = sum(size for size, _ in runs[-1].values())
            if translated != args.functions or instructions < args.functions or unsupported != 0 or traps != 0:
                raise RuntimeError(f"translation coverage mismatch: {translated=} {instructions=} {unsupported=} {traps=}")
            if generated != actual_source or largest_function > largest_unit:
                raise RuntimeError(f"source accounting mismatch: {generated=} {actual_source=} {largest_function=} {largest_unit=}")
            verify_indirect_dispatch(output)
        if any(run != runs[0] for run in runs[1:]):
            raise RuntimeError("repeated translation output is not byte deterministic")
        if args.guest_image_test:
            compact_fixture = root / "synthetic-compact.elf"
            write_fixture(compact_fixture, args.payload_mib, args.executable_kib, args.functions, 0x500000)
            checked = subprocess.run([args.guest_image_test, str(compact_fixture)], check=False, capture_output=True, text=True)
            if checked.returncode:
                raise RuntimeError(f"jump import path comparison failed: {checked.stdout}\n{checked.stderr}")
            print(checked.stdout.strip())
        stale_dir = root / "stale-output"
        run_translation(args.rx, fixture, stale_dir, args.parts)
        run_translation(args.rx, fixture, stale_dir, max(1, args.parts // 2))
        expected = {"Module.hpp", "Module.cpp"} | {f"Part{index:04d}.cpp" for index in range(max(1, args.parts // 2))}
        if {path.name for path in stale_dir.iterdir()} != expected:
            raise RuntimeError("repeated output left stale compilation units")
    print("translation streaming fixture: PASS")


if __name__ == "__main__":
    main()
