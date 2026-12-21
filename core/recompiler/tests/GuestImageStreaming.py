import hashlib
import re
import shutil
import subprocess
import struct
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from TranslationStreaming import write_fixture


def run(host, mode, fixture, output):
    result = subprocess.run([host, mode, str(fixture), str(output)], capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"guest image {mode} failed: {result.stdout}\n{result.stderr}")
    return result.stdout


def run_measured(host, mode, fixture, output):
    process = subprocess.Popen([host, mode, str(fixture), str(output)], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    sampled_peak_rss = 0
    samples = 0
    started = time.perf_counter()
    while process.poll() is None:
        if sys.platform.startswith("linux"):
            status = Path(f"/proc/{process.pid}/status")
            if status.exists():
                for line in status.read_text().splitlines():
                    if line.startswith("VmRSS:"):
                        sampled_peak_rss = max(sampled_peak_rss, int(line.split()[1]) * 1024)
                        samples += 1
                        break
        elif sys.platform == "darwin":
            sample = subprocess.run(["ps", "-o", "rss=", "-p", str(process.pid)], check=False,
                                    capture_output=True, text=True)
            if sample.returncode == 0 and sample.stdout.strip().isdigit():
                sampled_peak_rss = max(sampled_peak_rss, int(sample.stdout.strip()) * 1024)
                samples += 1
        time.sleep(0.01)
    stdout, stderr = process.communicate()
    elapsed = time.perf_counter() - started
    if process.returncode:
        raise RuntimeError(f"guest image {mode} failed: {stdout}\n{stderr}")
    return stdout, elapsed, sampled_peak_rss, samples


def inventory(directory):
    result = {}
    for path in directory.iterdir():
        if not path.is_file() or path.name == "Image.o":
            continue
        digest = hashlib.sha256()
        with path.open("rb") as source:
            for block in iter(lambda: source.read(1024 * 1024), b""):
                digest.update(block)
        result[path.name] = (path.stat().st_size, digest.hexdigest())
    return result


def verify_incbin_files(directory):
    assembly = (directory / "Image.s").read_text()
    references = re.findall(r'^\s*\.incbin "([^"\\]+)"$', assembly, re.MULTILINE)
    if not references:
        raise RuntimeError("synthetic image did not exercise disk-backed assembly input")
    for name in references:
        if Path(name).name != name or not (directory / name).is_file():
            raise RuntimeError(f"assembly references a missing or unsafe image sidecar: {name}")


def assemble(directory):
    result = subprocess.run(["cc", "-c", "Image.s", "-o", "Image.o"], cwd=directory, capture_output=True, text=True)
    if result.returncode:
        raise RuntimeError(f"synthetic guest image assembly failed: {result.stdout}\n{result.stderr}")
    return hashlib.sha256((directory / "Image.o").read_bytes()).hexdigest()


def main():
    if len(sys.argv) not in (2, 4) or len(sys.argv) == 4 and sys.argv[2] != "--dense-exec-mib":
        raise SystemExit("usage: GuestImageStreaming.py <guest-image-host> [--dense-exec-mib <MiB>]")
    host = sys.argv[1]
    dense_exec_mib = int(sys.argv[3]) if len(sys.argv) == 4 else 0
    if dense_exec_mib < 0:
        raise SystemExit("dense executable size must not be negative")
    with tempfile.TemporaryDirectory(prefix="recompilex-guest-image-") as temporary:
        root = Path(temporary)
        fixture = root / "relocation-crosses-chunk.elf"
        write_fixture(fixture, payload_mib=2, executable_kib=64, functions=256,
                      data_base=0x100200000, relocation_delta=(1024 * 1024) - 4, data_bss=32768)
        reference = root / "reference"
        streamed = root / "streamed"
        repeated = root / "streamed-repeat"
        reference.mkdir()
        streamed.mkdir()
        repeated.mkdir()
        reference_result = run(host, "reference", fixture, reference)
        streamed_result = run(host, "stream", fixture, streamed)
        run(host, "stream", fixture, repeated)
        verify_incbin_files(reference)
        verify_incbin_files(streamed)
        verify_incbin_files(repeated)
        if "fixups=2" not in reference_result or "fixups=2" not in streamed_result:
            raise RuntimeError("synthetic ELF relocations were not preserved")
        if assemble(reference) != assemble(streamed):
            raise RuntimeError("streamed guest image object differs from the materialized reference")
        if inventory(streamed) != inventory(repeated):
            raise RuntimeError("streamed guest image outputs are not deterministic")
        if "rx_guest_image_size" not in (streamed / "Image.cpp").read_text():
            raise RuntimeError("streamed image metadata is missing its guest virtual size")
        if "rx::RegisterGuestTls" not in (streamed / "Image.cpp").read_text():
            raise RuntimeError("streamed image metadata lost TLS registration")
        if ".zero " not in (streamed / "Image.s").read_text():
            raise RuntimeError("streamed image did not represent the BSS or virtual gap")

        sparse = root / "sparse.elf"
        write_fixture(sparse, payload_mib=1, executable_kib=64, functions=256, data_base=0x9000000000)
        sparse_output = root / "sparse-output"
        sparse_output.mkdir()
        sparse_summary = run(host, "stream", sparse, sparse_output)
        verify_incbin_files(sparse_output)
        if "streamed image bytes=" not in sparse_summary or ".zero 0x" not in (sparse_output / "Image.s").read_text():
            raise RuntimeError("sparse virtual gap was not emitted as a compact zero directive")
        binary_bytes = sum(path.stat().st_size for path in sparse_output.glob("Image.*.bin"))
        if binary_bytes > sparse.stat().st_size:
            raise RuntimeError("streamed sparse image duplicated more than the input file backing")

        truncated = root / "truncated.elf"
        shutil.copyfile(fixture, truncated)
        with truncated.open("r+b") as output:
            data_header_offset = 64 + 2 * 56
            output.seek(data_header_offset + 8)
            data_file_offset = struct.unpack("<Q", output.read(8))[0]
            output.seek(data_header_offset + 32)
            data_file_size = struct.unpack("<Q", output.read(8))[0]
            output.truncate(data_file_offset + data_file_size - 1)
        invalid_output = root / "invalid-output"
        result = subprocess.run([host, "stream", str(truncated), str(invalid_output)], capture_output=True, text=True)
        if result.returncode == 0 or "load segment runs past the end of the file" not in result.stderr:
            raise RuntimeError("truncated load segment was not rejected with a bounded diagnostic")

        malformed_dynamic = root / "unterminated-dynamic.elf"
        shutil.copyfile(fixture, malformed_dynamic)
        dynamic_offset = 0x1000 + 64 * 1024
        with malformed_dynamic.open("r+b") as output:
            output.seek(dynamic_offset + 10 * 16)
            output.write(struct.pack("<qQ", 1, 0))
        result = subprocess.run([host, "stream", str(malformed_dynamic), str(root / "invalid-dynamic-output")],
                                capture_output=True, text=True)
        if result.returncode == 0 or "no terminating DT_NULL" not in result.stderr:
            raise RuntimeError("unterminated dynamic table was not rejected with a bounded diagnostic")

        malformed_program_table = root / "short-program-headers.elf"
        shutil.copyfile(fixture, malformed_program_table)
        with malformed_program_table.open("r+b") as output:
            output.seek(54)
            output.write(struct.pack("<H", 1))
        result = subprocess.run([host, "stream", str(malformed_program_table), str(root / "invalid-program-output")],
                                capture_output=True, text=True)
        if result.returncode == 0 or "program-header entries are too small" not in result.stderr:
            raise RuntimeError("undersized program-header entries were not rejected")
        if dense_exec_mib:
            executable_bytes = dense_exec_mib * 1024 * 1024
            payload_mib = dense_exec_mib * 2
            functions = max(1, executable_bytes // 2048)
            data_base = 0x100000000 + executable_bytes + 0x2000
            dense_fixture = root / "dense-image.elf"
            write_fixture(dense_fixture, payload_mib=payload_mib, executable_kib=dense_exec_mib * 1024,
                          functions=functions, data_base=data_base)
            dense_output = root / "dense-image-output"
            dense_repeat = root / "dense-image-output-repeat"
            dense_output.mkdir()
            dense_repeat.mkdir()
            summary, elapsed, sampled_peak_rss, samples = run_measured(host, "stream", dense_fixture, dense_output)
            run(host, "stream", dense_fixture, dense_repeat)
            verify_incbin_files(dense_output)
            verify_incbin_files(dense_repeat)
            if inventory(dense_output) != inventory(dense_repeat):
                raise RuntimeError("dense streamed guest image output is not deterministic")
            match = re.search(r"streamed image bytes=(\d+) fixups=(\d+)", summary)
            if not match:
                raise RuntimeError("dense guest image stream did not report image bounds and fixups")
            virtual_span, fixups = map(int, match.groups())
            output_bytes = sum(path.stat().st_size for path in dense_output.iterdir() if path.is_file())
            if fixups != 2 or output_bytes < executable_bytes:
                raise RuntimeError("dense guest image stream omitted required fixups or file-backed data")
            print(f"dense_image_file_bytes={dense_fixture.stat().st_size} executable_segment_bytes={executable_bytes} "
                  f"virtual_image_span_bytes={virtual_span} discovered_functions={functions} fixups={fixups} "
                  f"output_bytes={output_bytes} elapsed_seconds={elapsed:.3f} "
                  f"sampled_peak_rss_bytes={sampled_peak_rss if samples else 'unavailable'} rss_samples={samples}")
    print("guest image bounded streaming, sparse gaps, relocation ordering, BSS/TLS and deterministic object tests passed")


if __name__ == "__main__":
    main()
