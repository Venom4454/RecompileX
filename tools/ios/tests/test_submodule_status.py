import pathlib
import os
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))
from submodule_status import parse_submodule_status, submodules_compatible, validate_checkout


def git(path, *args, check=True):
    return subprocess.run(["git", "-C", str(path), *args], check=check, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


revision = "946e05a9212976626a9f5e52f29c0a7202871f29"
cases = [
    (f" {revision} 3rdparty/LibAtrac9", "3rdparty/LibAtrac9"),
    (f" {revision} 3rdparty/LibAtrac9 (heads/master)", "3rdparty/LibAtrac9"),
    (f" {revision} nested/submodule (remotes/origin/HEAD)", "nested/submodule"),
]
for line, path in cases:
    assert parse_submodule_status([line]) == [{"path": path, "commit": revision}]
for state in ("-", "+", "U"):
    try:
        parse_submodule_status([f"{state}{revision} path (description)"])
    except ValueError:
        pass
    else:
        raise AssertionError(f"submodule state {state!r} was accepted without committed optional config")
for line in (f"x{revision} path", f" {revision[:39]} path", "unrecognized"):
    try:
        parse_submodule_status([line])
    except ValueError:
        pass
    else:
        raise AssertionError(f"malformed status was accepted: {line}")

with tempfile.TemporaryDirectory(prefix="recompilex-submodule-status-") as tmp:
    root = pathlib.Path(tmp)
    parent = root / "3rdparty/quickjs"
    parent.mkdir(parents=True)
    git(parent, "init", "-q")
    git(parent, "config", "user.email", "fixture@example.invalid")
    git(parent, "config", "user.name", "Fixture")
    (parent / ".gitmodules").write_text('[submodule "test262"]\n\tpath = test262\n\turl = https://example.invalid/test262.git\n\tupdate = none\n')
    git(parent, "add", ".gitmodules")
    git(parent, "commit", "-qm", "fixture")
    git(parent, "update-index", "--add", "--cacheinfo", f"160000,{revision},test262")
    git(parent, "commit", "-qm", "pin optional submodule")
    optional = f"-{revision} 3rdparty/quickjs/test262 (heads/master)"
    assert parse_submodule_status([optional], root) == [{"path": "3rdparty/quickjs/test262", "commit": revision}]
    wrong_pin = "5ef1e5723b000000000000000000000000000000"
    try:
        parse_submodule_status([f"-{wrong_pin} 3rdparty/quickjs/test262"], root)
    except ValueError:
        pass
    else:
        raise AssertionError("optional submodule with a mismatched gitlink was accepted")
    (parent / ".gitmodules").write_text('[submodule "test262"]\n\tpath = test262\n\turl = https://example.invalid/test262.git\n')
    git(parent, "add", ".gitmodules")
    git(parent, "commit", "-qm", "require test262")
    try:
        parse_submodule_status([optional], root)
    except ValueError:
        pass
    else:
        raise AssertionError("uninitialized required submodule was accepted")

    (parent / ".gitmodules").write_text('[submodule "test262"]\n\tpath = test262\n\turl = https://example.invalid/test262.git\n\tupdate = none\n')
    git(parent, "add", ".gitmodules")
    git(parent, "commit", "-qm", "restore optional exclusion")
    outer = root / "outer"
    outer.mkdir()
    git(outer, "init", "-q")
    git(outer, "config", "user.email", "fixture@example.invalid")
    git(outer, "config", "user.name", "Fixture")
    (outer / ".gitmodules").write_text(f'[submodule "quickjs"]\n\tpath = 3rdparty/quickjs\n\turl = {parent}\n')
    git(outer, "add", ".gitmodules")
    git(outer, "commit", "-qm", "root fixture")
    parent_sha = git(parent, "rev-parse", "HEAD").stdout.decode().strip()
    (outer / "3rdparty").mkdir()
    git(outer, "update-index", "--add", "--cacheinfo", f"160000,{parent_sha},3rdparty/quickjs")
    git(outer, "commit", "-qm", "pin quickjs")
    run = subprocess.run(["git", "-C", str(outer), "-c", "protocol.file.allow=always", "submodule", "update", "--init", "--", "3rdparty/quickjs"], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    assert run.returncode == 0, run.stderr.decode()
    _, records = validate_checkout(outer)
    assert {item["path"] for item in records} == {"3rdparty/quickjs", "3rdparty/quickjs/test262"}

    nested = outer / "3rdparty/quickjs"
    tracked_file = nested / ".gitmodules"
    original_stat = tracked_file.stat()
    os.utime(tracked_file, ns=(original_stat.st_atime_ns, original_stat.st_mtime_ns + 10_000_000_000))
    assert git(nested, "diff-index", "--quiet", "--ignore-submodules=all", "HEAD", "--", check=False).returncode != 0
    _, records = validate_checkout(outer)
    assert {item["path"] for item in records} == {"3rdparty/quickjs", "3rdparty/quickjs/test262"}

    original_contents = tracked_file.read_text()
    tracked_file.write_text(original_contents + "\n")
    try:
        validate_checkout(outer)
    except ValueError as error:
        assert str(error) == "tracked submodule source changes are present: 3rdparty/quickjs"
    else:
        raise AssertionError("tracked submodule source changes were accepted")
    tracked_file.write_text(original_contents)

    (outer / ".gitmodules").write_text(f'[submodule "quickjs"]\n\tpath = 3rdparty/quickjs\n\turl = {parent}\n'
                                       '[submodule "llvm"]\n\tpath = 3rdparty/llvm\n\turl = https://example.invalid/llvm.git\n\tupdate = none\n')
    git(outer, "add", ".gitmodules")
    git(outer, "update-index", "--add", "--cacheinfo", f"160000,{revision},3rdparty/llvm")
    git(outer, "commit", "-qm", "pin optional top-level llvm")
    _, records = validate_checkout(outer)
    assert {item["path"] for item in records} == {"3rdparty/quickjs", "3rdparty/quickjs/test262", "3rdparty/llvm"}
    without_llvm = [item for item in records if item["path"] != "3rdparty/llvm"]
    assert submodules_compatible(without_llvm, records, outer)
    assert submodules_compatible(records, without_llvm, outer)
    assert not submodules_compatible(without_llvm, [dict(item, commit=wrong_pin) if item["path"] == "3rdparty/llvm" else item for item in records], outer)
    assert not submodules_compatible([item for item in records if item["path"] != "3rdparty/quickjs"], records, outer)
    assert not submodules_compatible(records, [dict(item, commit=wrong_pin) if item["path"] == "3rdparty/quickjs" else item for item in records], outer)
    (outer / ".gitmodules").write_text(f'[submodule "quickjs"]\n\tpath = 3rdparty/quickjs\n\turl = {parent}\n'
                                       '[submodule "llvm"]\n\tpath = 3rdparty/llvm\n\turl = https://example.invalid/llvm.git\n')
    git(outer, "add", ".gitmodules")
    git(outer, "commit", "-qm", "require llvm")
    try:
        validate_checkout(outer)
    except ValueError:
        pass
    else:
        raise AssertionError("uninitialized required top-level submodule was accepted")

print("submodule status fixtures passed: initialized suffixes, optional nested and top-level update=none gitlinks, baselines that differ only by an optional gitlink, and required/uninitialized/mismatched/conflicted rejection")
