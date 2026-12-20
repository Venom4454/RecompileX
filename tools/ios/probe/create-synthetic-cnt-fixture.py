import argparse
import hashlib
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_pkg_inspector import build_cnt, supported_self


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("output", type=Path)
    arguments = parser.parse_args()
    output = arguments.output
    manifest = output.with_name(output.name + ".sha256")
    if output.exists() or output.is_symlink() or manifest.exists() or manifest.is_symlink():
        raise SystemExit("refusing to replace an existing synthetic fixture or manifest")
    output.parent.mkdir(parents=True, exist_ok=True)
    title_id = "PPSA00000"
    content_id = "UP0000-PPSA00000_00-RECOMPILEXTEST00"
    members = {
        "eboot.bin": supported_self(),
        "sce_sys/param.json": json.dumps({"titleId": title_id, "contentVersion": "00.001.000"}, separators=(",", ":")).encode(),
        "fixture/readme.txt": b"Original RecompileX synthetic plaintext CNT fixture. No game content.\n",
        "fixture/chunked.bin": bytes(range(256)) * 1024,
    }
    package = build_cnt(files=members, content_id=content_id, metas_descriptors=1, table_offset=0x3560)
    package_hash = hashlib.sha256(package).hexdigest()
    manifest_text = "".join(f"{hashlib.sha256(data).hexdigest()}  {name}\n" for name, data in members.items())
    fixture_written = False
    manifest_written = False
    try:
        with output.open("xb") as stream:
            fixture_written = True
            stream.write(package)
            stream.flush()
        with manifest.open("x", encoding="ascii", newline="\n") as stream:
            manifest_written = True
            stream.write(manifest_text)
            stream.flush()
    except Exception:
        if manifest_written:
            manifest.unlink(missing_ok=True)
        if fixture_written:
            output.unlink(missing_ok=True)
        raise
    print(json.dumps({
        "fixture": str(output),
        "fixtureBytes": len(package),
        "fixtureSha256": package_hash,
        "manifest": str(manifest),
        "titleId": title_id,
        "contentId": content_id,
        "members": {name: hashlib.sha256(data).hexdigest() for name, data in members.items()},
    }, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
