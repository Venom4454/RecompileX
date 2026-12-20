import argparse
import hashlib
import json
import os
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_pkg_inspector import build_cnt, supported_self


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--replace-existing", action="store_true")
    parser.add_argument("output", type=Path)
    arguments = parser.parse_args()
    output = arguments.output
    manifest = output.with_name(output.name + ".sha256")
    self_test_manifest = output.with_name(output.name + ".selftest-manifest")
    paths = (output, manifest, self_test_manifest)
    existing = [path for path in paths if path.exists() or path.is_symlink()]
    if existing and not arguments.replace_existing:
        raise SystemExit("refusing to replace an existing synthetic fixture or manifest")
    if any(path.is_symlink() or not path.is_file() for path in existing):
        raise SystemExit("refusing to replace a non-regular synthetic fixture or manifest")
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
    self_test_manifest_text = "recompilex-plaintext-cnt-self-test-v1\n"
    self_test_manifest_text += f"source {package_hash}\n"
    self_test_manifest_text += "".join(
        f"entry {hashlib.sha256(members[name]).hexdigest()}  {name}\n" for name in sorted(members))
    contents = (package, manifest_text.encode("ascii"), self_test_manifest_text.encode("ascii"))
    temporaries = []
    installed = []
    try:
        for target, data in zip(paths, contents):
            descriptor, temporary_name = tempfile.mkstemp(prefix=target.name + ".", suffix=".tmp", dir=output.parent)
            temporary = Path(temporary_name)
            temporaries.append(temporary)
            with os.fdopen(descriptor, "wb") as stream:
                stream.write(data)
                stream.flush()
                os.fsync(stream.fileno())
            os.chmod(temporary, 0o644)
        for temporary, target in zip(temporaries, paths):
            if arguments.replace_existing:
                os.replace(temporary, target)
            else:
                os.link(temporary, target)
            installed.append(target)
            if not arguments.replace_existing:
                temporary.unlink()
    except Exception:
        for path in reversed(installed):
            if not arguments.replace_existing:
                path.unlink(missing_ok=True)
        for path in temporaries:
            path.unlink(missing_ok=True)
        raise
    print(json.dumps({
        "fixture": str(output),
        "fixtureBytes": len(package),
        "fixtureSha256": package_hash,
        "manifest": str(manifest),
        "selfTestManifest": str(self_test_manifest),
        "selfTestManifestSha256": hashlib.sha256(self_test_manifest_text.encode("ascii")).hexdigest(),
        "titleId": title_id,
        "contentId": content_id,
        "members": {name: hashlib.sha256(data).hexdigest() for name, data in members.items()},
    }, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
