import argparse
import hashlib
import re
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path


def write_fixture(path, payload_mib=1, executable_kib=64, functions=256, data_base=0x9000000000,
                  relocation_delta=0x300, data_bss=0x20000, stripped_unwind=False,
                  branch_displacement=2, indirect_jumps=True, varied_functions=False):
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
    if varied_functions:
        weights = [1 + index % 4 for index in range(functions)]
        unit = executable_size // sum(weights)
        if unit < 12:
            raise ValueError("varied function sizes leave less than 12 bytes per function")
        function_lengths = [unit * weight for weight in weights]
        function_lengths[-1] += executable_size - sum(function_lengths)
        function_starts = [0]
        for length in function_lengths[:-1]:
            function_starts.append(function_starts[-1] + length)
    else:
        function_size = executable_size // functions
        function_lengths = [function_size for _ in range(functions)]
        function_starts = [index * function_size for index in range(functions)]
        function_lengths[-1] = executable_size - function_starts[-1]
    code = bytearray(b"\x90" * executable_size)
    for index in range(functions):
        start = function_starts[index]
        end = start + function_lengths[index]
        name = f"stream_fn_{index:08d}".encode() + b"\0"
        name_offset = len(string_table)
        string_table.extend(name)
        target = function_starts[(index + 1) % functions]
        displacement = target - (start + 5)
        code[start:start + 5] = b"\xe8" + struct.pack("<i", displacement)
        if index == 0 or varied_functions and index % 5 == 0:
            code[start + 5:start + 7] = b"\x75" + struct.pack("<b", branch_displacement)
        if varied_functions and index % 11 == 0:
            code[start + 7:start + 9] = b"\xff\xd0"
        if indirect_jumps and (not varied_functions or index % 17 == 0):
            code[start + 9:start + 11] = b"\xff\xe0"
        else:
            code[start + 9] = 0x90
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
        (5, dynamic_strings_address), (10, 8), (23, plt_rela_address), (2, 24), (20, 7), (0, 0)
    ]
    dynamic_table = b"".join(struct.pack("<qQ", tag, value) for tag, value in dynamic_entries)
    dynamic_relocations = struct.pack("<QQq", distant_data_base + relocation_delta, 8, 0)
    plt_relocations = struct.pack("<QQq", distant_data_base + relocation_delta + 8, (1 << 32) | 7, 0)
    dynamic_symbol_table = bytes(24) + struct.pack("<IBBHQQ", 1, 0x12, 0, 0, 0, 0)
    dynamic_string_table = b"\0setjmp\0"
    ident = b"\x7fELF" + bytes((2, 1, 1, 0)) + bytes(8)
    unwind_offset = data_offset + 0x400
    unwind_address = distant_data_base + 0x400
    cie_offset = data_offset + 0x20000
    cie_address = distant_data_base + 0x20000
    fde_offset = data_offset + 0x20020
    fde_address = distant_data_base + 0x20020
    unwind_header = bytearray(bytes((1, 0x1B, 0x03, 0x1B)))
    fdes = bytearray()
    cie_body = struct.pack("<I", 0) + bytes((1,)) + b"zR\0" + bytes((1, 0x78, 16, 1, 0x1B))
    cie = struct.pack("<I", len(cie_body)) + cie_body
    if stripped_unwind:
        unwind_header.extend(struct.pack("<iI", cie_address - (unwind_address + 4), functions))
        for index in range(functions):
            start = image_base + function_starts[index]
            end = start + function_lengths[index]
            entry_address = fde_address + index * 16
            cie_pointer_field = entry_address + 4
            fdes.extend(struct.pack("<IIii", 12, cie_pointer_field - cie_address,
                                    start - (entry_address + 8), end - start))
            table_start_field = unwind_address + 12 + index * 8
            table_fde_field = table_start_field + 4
            unwind_header.extend(struct.pack("<ii", start - table_start_field, entry_address - table_fde_field))
    header = struct.pack("<16sHHIQQQIHHHHHH", ident, 3, 62, 1, image_base, 64, section_headers_offset, 0, 64, 56,
                         5 if stripped_unwind else 4, 64, 5, 4)
    if stripped_unwind:
        mutable_header = bytearray(header)
        struct.pack_into("<Q", mutable_header, 40, 0)
        struct.pack_into("<H", mutable_header, 60, 0)
        struct.pack_into("<H", mutable_header, 62, 0)
        header = bytes(mutable_header)
    executable_header = struct.pack("<IIQQQQQQ", 1, 5, text_offset, image_base, image_base, executable_size, executable_size, 0x1000)
    data_file_size = payload_size - data_offset
    data_header = struct.pack("<IIQQQQQQ", 1, 4, data_offset, distant_data_base, distant_data_base, data_file_size,
                              data_file_size + data_bss, 0x1000)
    dynamic_header = struct.pack("<IIQQQQQQ", 2, 4, dynamic_offset, dynamic_address, dynamic_address, len(dynamic_table), len(dynamic_table), 8)
    tls_header = struct.pack("<IIQQQQQQ", 7, 4, data_offset + 0x180, distant_data_base + 0x180,
                             distant_data_base + 0x180, 16, 32, 16)
    unwind_program_header = struct.pack("<IIQQQQQQ", 0x6474E550, 4, unwind_offset, unwind_address, unwind_address,
                                        len(unwind_header), len(unwind_header), 4)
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
        output.write(tls_header)
        if stripped_unwind:
            output.write(unwind_program_header)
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
        if stripped_unwind:
            output.seek(unwind_offset)
            output.write(unwind_header)
            output.seek(cie_offset)
            output.write(cie)
            output.seek(fde_offset)
            output.write(fdes)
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


def run_translation(executable, fixture, output_dir, parts, target_part_bytes=None):
    command = [executable, str(fixture), "--output-dir", str(output_dir), "--parts", str(parts)]
    if target_part_bytes is not None:
        command.extend(["--target-part-bytes", str(target_part_bytes)])
    peak_rss = 0
    samples = 0
    started = time.perf_counter()
    with tempfile.TemporaryFile() as stdout_file, tempfile.TemporaryFile() as stderr_file:
        process = subprocess.Popen(command, stdout=stdout_file, stderr=stderr_file)
        while process.poll() is None:
            if sys.platform.startswith("linux"):
                status = Path(f"/proc/{process.pid}/status")
                if status.exists():
                    with status.open("r", encoding="ascii") as status_file:
                        for line in status_file:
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
            time.sleep(0.1)
        return_code = process.wait()
        stdout_file.flush()
        stderr_file.flush()
        stdout_file.seek(0)
        stdout = stdout_file.read(1024 * 1024).decode("utf-8", errors="replace")
        stderr_file.seek(0, 2)
        stderr_size = stderr_file.tell()
        stderr_file.seek(max(0, stderr_size - 64 * 1024))
        stderr = stderr_file.read(64 * 1024).decode("utf-8", errors="replace")
        if stderr_size > 64 * 1024:
            stderr = "[earlier diagnostics omitted; retained tail follows]\n" + stderr
    elapsed = time.perf_counter() - started
    if return_code:
        raise RuntimeError(f"rx failed ({return_code}): {stdout}\n{stderr}")
    return stdout, stderr, elapsed, peak_rss, samples


def inventory(directory):
    result = {}
    for path in directory.iterdir():
        digest = hashlib.sha256()
        with path.open("rb") as source:
            while block := source.read(1024 * 1024):
                digest.update(block)
        result[path.name] = (path.stat().st_size, digest.hexdigest())
    return result


def verify_indirect_dispatch(directory):
    found = 0
    with tempfile.TemporaryDirectory(prefix="recompilex-dispatch-index-") as scratch:
        with sqlite3.connect(Path(scratch) / "cases.sqlite") as database:
            database.execute("CREATE TABLE cases (label TEXT PRIMARY KEY)")
            for path in sorted(directory.glob("Part*.cpp")):
                with path.open("r", encoding="utf-8") as source:
                    for line in source:
                        match = re.match(r"^\s*case (0x[0-9a-f]+ull): goto L_", line)
                        if match is None:
                            continue
                        found += 1
                        try:
                            database.execute("INSERT INTO cases VALUES (?)", (match.group(1),))
                        except sqlite3.IntegrityError as error:
                            raise RuntimeError("indirect-jump dispatch contains duplicate case labels") from error
    if not found:
        raise RuntimeError("synthetic indirect jump did not emit a dispatch table")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("rx")
    parser.add_argument("--payload-mib", type=int, default=1)
    parser.add_argument("--executable-kib", type=int, default=64)
    parser.add_argument("--functions", type=int, default=256)
    parser.add_argument("--parts", type=int, default=8)
    parser.add_argument("--repeat", type=int, default=2)
    parser.add_argument("--guest-image-test")
    parser.add_argument("--varied-functions", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="recompilex-translation-") as temporary:
        root = Path(temporary)
        fixture = root / "synthetic.elf"
        executable_bytes = write_fixture(fixture, args.payload_mib, args.executable_kib, args.functions,
                                         varied_functions=args.varied_functions)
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
        target_outputs = []
        for index in range(2):
            output = root / f"target-output-{index}"
            stdout, stderr, elapsed, peak_rss, samples = run_translation(
                args.rx, fixture, output, args.parts, target_part_bytes=64 * 1024)
            target_outputs.append(inventory(output))
            parts_found = list(output.glob("Part*.cpp"))
            if len(parts_found) < 2:
                raise RuntimeError("targeted source-size partitioning did not emit multiple complete units")
            match = re.search(r"rx: \d+ functions, \d+ instructions, 0 without a translation, 0 traps, \d+ generated source bytes, (\d+) largest function bytes, (\d+) largest compilation unit bytes", stdout)
            if match is None:
                raise RuntimeError("targeted partition translation omitted unit metrics")
            largest_function = int(match.group(1))
            largest_part = max(path.stat().st_size for path in parts_found)
            if largest_part > max(64 * 1024, largest_function) + 4096:
                raise RuntimeError(f"source unit exceeded the target by more than one indivisible function: {largest_part=}, {largest_function=}")
            verify_indirect_dispatch(output)
            print(f"targeted partition run={index + 1} target_bytes={64 * 1024} units={len(parts_found)} elapsed_seconds={elapsed:.3f} "
                  f"sampled_peak_rss_bytes={peak_rss if samples else 'unavailable'} rss_samples={samples}")
            print(stdout.strip())
            if stderr.strip():
                print(stderr.strip())
            if not re.search(r"rx: \d+ functions, \d+ instructions, 0 without a translation", stdout):
                raise RuntimeError("targeted partition translation reported incomplete coverage")
        if any(run != target_outputs[0] for run in target_outputs[1:]):
            raise RuntimeError("size-targeted translation output is not byte deterministic")
        large_function = root / "one-large-function.elf"
        write_fixture(large_function, payload_mib=max(args.payload_mib, 2), executable_kib=64, functions=1)
        large_output = root / "one-large-function-output"
        large_stdout, _, large_elapsed, large_peak_rss, large_samples = run_translation(
            args.rx, large_function, large_output, args.parts, target_part_bytes=64 * 1024)
        large_match = re.search(r"rx: 1 functions, (\d+) instructions, 0 without a translation, 0 traps, \d+ generated source bytes, (\d+) largest function bytes, (\d+) largest compilation unit bytes", large_stdout)
        if large_match is None or int(large_match.group(2)) <= 64 * 1024 or len(list(large_output.glob("Part*.cpp"))) != 1:
            raise RuntimeError("a generated function above the target was split or emitted into empty units")
        print(f"indivisible large-function run elapsed_seconds={large_elapsed:.3f} "
              f"sampled_peak_rss_bytes={large_peak_rss if large_samples else 'unavailable'} rss_samples={large_samples}")
        print(large_stdout.strip())
        if args.guest_image_test:
            compact_fixture = root / "synthetic-compact.elf"
            compact_data_base = 0x100000000 + args.executable_kib * 1024 + 0x100000
            write_fixture(compact_fixture, args.payload_mib, args.executable_kib, args.functions, compact_data_base)
            checked = subprocess.run([args.guest_image_test, str(compact_fixture)], check=False, capture_output=True, text=True)
            if checked.returncode:
                raise RuntimeError(f"jump import path comparison failed: {checked.stdout}\n{checked.stderr}")
            print(checked.stdout.strip())
        stale_dir = root / "stale-output"
        stale_fixture = root / "stale-output.elf"
        write_fixture(stale_fixture, payload_mib=2, executable_kib=64, functions=256)
        run_translation(args.rx, stale_fixture, stale_dir, args.parts)
        run_translation(args.rx, stale_fixture, stale_dir, max(1, args.parts // 2))
        expected = {"Module.hpp", "Module.cpp"} | {f"Part{index:04d}.cpp" for index in range(max(1, args.parts // 2))}
        if {path.name for path in stale_dir.iterdir()} != expected:
            raise RuntimeError("repeated output left stale compilation units")

        valid_branch_fixture = root / "valid-direct-branch.elf"
        write_fixture(valid_branch_fixture, payload_mib=1, executable_kib=64, functions=256,
                      data_base=0x100200000, branch_displacement=1, indirect_jumps=False)
        valid_branch_output = root / "valid-direct-branch-output"
        run_translation(args.rx, valid_branch_fixture, valid_branch_output, 8)
        valid_branch_source = "\n".join(path.read_text() for path in valid_branch_output.glob("Part*.cpp"))
        if "L_100000008:;" not in valid_branch_source:
            raise RuntimeError("direct branch to a decoded instruction boundary lost its local label")

        interior_branch_fixture = root / "interior-direct-branch.elf"
        write_fixture(interior_branch_fixture, payload_mib=1, executable_kib=64, functions=256,
                      data_base=0x100200000, branch_displacement=-1, indirect_jumps=False)
        interior_branch_output = root / "interior-direct-branch-output"
        run_translation(args.rx, interior_branch_fixture, interior_branch_output, 8)
        interior_branch_source = "\n".join(path.read_text() for path in interior_branch_output.glob("Part*.cpp"))
        if "rx::Dispatch(ctx" not in interior_branch_source or "L_100000006:;" in interior_branch_source:
            raise RuntimeError("branch into the interior of an instruction was treated as a local boundary")

        stripped_fixture = root / "stripped-unwind.elf"
        write_fixture(stripped_fixture, payload_mib=2, executable_kib=64, functions=256,
                      data_base=0x100200000, stripped_unwind=True)
        stripped_output = root / "stripped-output"
        stdout, stderr, elapsed, peak_rss, samples = run_translation(args.rx, stripped_fixture, stripped_output, 8)
        if "rx: 256 functions," not in stdout or "0 without a translation" not in stdout:
            raise RuntimeError(f"stripped ELF unwind discovery did not translate every function: {stdout} {stderr}")
        print(f"stripped_unwind_fixture_bytes={stripped_fixture.stat().st_size} elapsed_seconds={elapsed:.3f} "
              f"sampled_peak_rss_bytes={peak_rss if samples else 'unavailable'}")
    print("translation streaming fixture: PASS")


if __name__ == "__main__":
    main()
