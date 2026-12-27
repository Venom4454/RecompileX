#!/usr/bin/env python3
import argparse
import base64
import pathlib
import re
import struct
import sys
import zlib

HEADER = re.compile(r"\[picture\] (image|depth) 0x([0-9a-f]+) (\d+)x(\d+) format=(\d+) texel=(\d+) step=(\d+)( left out)?$")
PART = re.compile(r"\[picture\] shader part of image 0x([0-9a-f]+) (\d+) (\S+)$")


def unpack(text, texels, texel_bytes):
    packed = base64.b64decode(text)
    differences = bytearray()
    at = 0
    while at < len(packed):
        if packed[at]:
            differences.append(packed[at])
            at += 1
            continue
        differences.extend(bytes(packed[at + 1] + 1))
        at += 2
    if len(differences) != texels * texel_bytes:
        raise ValueError(f"an image has {len(differences)} of {texels * texel_bytes} bytes")
    result = bytearray(len(differences))
    for plane in range(texel_bytes):
        value = 0
        for texel in range(texels):
            value = (value + differences[plane * texels + texel]) & 255
            result[texel * texel_bytes + plane] = value
    return bytes(result)


def small_float(bits, mantissa):
    exponent = bits >> mantissa
    fraction = (bits & ((1 << mantissa) - 1)) / (1 << mantissa)
    if exponent == 31:
        return 0.0
    return fraction * 2.0**-14 if exponent == 0 else (1.0 + fraction) * 2.0 ** (exponent - 15)


def unorm(kind, count, highest):
    return lambda data: [value / highest for value in struct.unpack(f"<{count}{kind}", data)]


def floats(kind, count):
    return lambda data: list(struct.unpack(f"<{count}{kind}", data))


def packed_unorm(data):
    word = struct.unpack("<I", data)[0]
    return [(word & 1023) / 1023, (word >> 10 & 1023) / 1023, (word >> 20 & 1023) / 1023]


def packed_float(data):
    word = struct.unpack("<I", data)[0]
    return [small_float(word & 2047, 6), small_float(word >> 11 & 2047, 6), small_float(word >> 22, 5)]


READERS = {
    9: unorm("B", 1, 255), 13: unorm("B", 1, 255), 16: unorm("B", 2, 255), 37: unorm("B", 4, 255), 43: unorm("B", 4, 255), 41: unorm("B", 4, 255),
    44: lambda data: [data[2] / 255, data[1] / 255, data[0] / 255], 50: lambda data: [data[2] / 255, data[1] / 255, data[0] / 255],
    58: lambda data: packed_unorm(data)[::-1], 64: packed_unorm, 70: unorm("H", 1, 65535), 74: unorm("H", 1, 65535), 76: floats("e", 1), 77: unorm("H", 2, 65535),
    83: floats("e", 2), 91: unorm("H", 4, 65535), 97: floats("e", 4), 98: unorm("I", 1, 4294967295), 100: floats("f", 1), 103: floats("f", 2), 109: floats("f", 4),
    122: packed_float, 124: unorm("H", 1, 65535), 126: floats("f", 1), 129: unorm("H", 1, 65535), 130: floats("f", 1),
}


def pixels(data, texel_bytes, image_format):
    reader = READERS.get(image_format)
    values = [reader(data[at:at + texel_bytes]) if reader else [byte / 255 for byte in data[at:at + min(texel_bytes, 3)]] for at in range(0, len(data), texel_bytes)]
    values = [([value if value == value and abs(value) != float("inf") else 0.0 for value in texel] + [0.0, 0.0])[:3] if len(texel) != 1 else [texel[0] if texel[0] == texel[0] and abs(texel[0]) != float("inf") else 0.0] * 3 for texel in values]
    ordered = sorted(max(texel) for texel in values)
    lowest = min(min(texel) for texel in values)
    highest = ordered[min(len(ordered) - 1, len(ordered) * 995 // 1000)]
    single = image_format in (76, 98, 100, 124, 126, 129, 130)
    low, high = (ordered[len(ordered) // 200], highest) if single else (min(lowest, 0.0), highest if highest > 1.0 or lowest < 0.0 else 1.0)
    scale = 255.0 / (high - low) if high > low else 0.0
    return bytes(min(255, max(0, round((value - low) * scale))) for texel in values for value in texel), lowest, ordered[-1]


def png(width, height, rgb):
    def chunk(name, body):
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))
    rows = b"".join(b"\0" + rgb[row * width * 3:(row + 1) * width * 3] for row in range(height))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b"")


def reports(lines):
    current = None
    for line in lines:
        line = line.rstrip("\r\n")
        if line == "[picture] report begins":
            current = {"lines": [], "images": []}
        elif current is None:
            continue
        elif match := HEADER.search(line):
            current["images"].append({"kind": match[1], "address": int(match[2], 16), "width": int(match[3]), "height": int(match[4]), "format": int(match[5]), "texel": int(match[6]), "step": int(match[7]), "kept": match[8] is None, "text": []})
        elif match := PART.search(line):
            current["images"][-1]["text"].append(match[3])
        else:
            current["lines"].append(line)
            if line.startswith("[picture] report ends") or line.startswith("[picture] report stopped"):
                yield current
                current = None


def write(report, folder):
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "frame.txt").write_text("\n".join(report["lines"]) + "\n", encoding="utf-8")
    for index, image in enumerate(report["images"]):
        if not image["kept"]:
            continue
        columns = len(range(image["step"] // 2, image["width"], image["step"]))
        rows = len(range(image["step"] // 2, image["height"], image["step"]))
        data = unpack("".join(image["text"]), columns * rows, image["texel"])
        rgb, lowest, highest = pixels(data, image["texel"], image["format"])
        name = f"{index:03}-{image['kind']}-{image['address']:x}-{image['width']}x{image['height']}-format{image['format']}"
        (folder / f"{name}.png").write_bytes(png(columns, rows, rgb))
        (folder / f"{name}.raw").write_bytes(data)
        print(f"{name}: {columns}x{rows}, values {lowest:g} to {highest:g}")


def main():
    parser = argparse.ArgumentParser(description="Turns the picture reports in a player.log into pictures and a list of draws.")
    parser.add_argument("log", type=pathlib.Path)
    parser.add_argument("folder", type=pathlib.Path)
    arguments = parser.parse_args()
    with arguments.log.open(encoding="utf-8", errors="replace") as log:
        found = list(reports(log))
    if not found:
        sys.exit("The log holds no finished picture report.")
    for index, report in enumerate(found):
        write(report, arguments.folder / f"report-{index + 1}")


if __name__ == "__main__":
    main()
