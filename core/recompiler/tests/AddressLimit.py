import re
import subprocess
import sys
import tempfile
from pathlib import Path

rx, library = sys.argv[1:3]
CONSOLE, PHONE = "0xfc00000000ull", "0x8400000000ull"


def translate(directory, *options):
    result = subprocess.run([rx, library, "--output-dir", directory, "--parts", "3", *options], capture_output=True, text=True, check=True)
    moved = re.findall(r"application area end moved to (0x[0-9a-f]+) at (0x[0-9a-f]+)", result.stdout)
    return {path.name: path.read_text() for path in directory.iterdir()}, moved


def body(files, name):
    symbols = subprocess.run(["nm", library], capture_output=True, text=True, check=True).stdout
    address = int(re.search(rf"^([0-9a-f]+) T {name}$", symbols, re.M).group(1), 16)
    source = "".join(text for file, text in files.items() if file.startswith("Part"))
    return address, re.search(rf"^void F_{address:x}\(rx::GuestContext\* ctx\) \{{\n(.*?)^\}}\n", source, re.M | re.S).group(1)


with tempfile.TemporaryDirectory() as work:
    plain, plain_moved = translate(Path(work) / "plain")
    same, same_moved = translate(Path(work) / "same", "--application-area-end", "0xfc00000000")
    phone, phone_moved = translate(Path(work) / "phone", "--application-area-end", "0x8400000000")

assert plain == same and not plain_moved and not same_moved, "the console's own limit changes nothing"
assert {name: len(text) for name, text in phone.items()} == {name: len(text) for name, text in plain.items()}, "file names and sizes stay, so the split stays"
expected = []
for name in ("rx_limit_pool", "rx_limit_high_register"):
    address, before = body(plain, name)
    _, after = body(phone, name)
    assert before.count(CONSOLE) == 1 and after == before.replace(CONSOLE, PHONE), name
    expected.append(("0x8400000000", hex(address)))
assert sorted(phone_moved) == sorted(expected), phone_moved
assert body(plain, "rx_limit_neighbours") == body(phone, "rx_limit_neighbours"), "other constants stay"
assert sum(text.count(PHONE) for text in phone.values()) == 2 and sum(text.count(CONSOLE) for text in phone.values()) == 0
print("ok address limit")
