import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import zipfile

source_root = pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0, str(source_root / "tools/ios"))
import macho_inspect

if len(sys.argv) != 2:
    sys.exit("usage: test_manifest_generation.py <real-AGC-PRX>")
prx_source = pathlib.Path(sys.argv[1]).resolve()
if not prx_source.is_file():
    sys.exit(f"missing real AGC PRX fixture: {prx_source}")
slices = macho_inspect.inspect(prx_source.read_bytes())
sdk_versions = {item["sdk_version"] for item in slices}
if len(sdk_versions) != 1 or None in sdk_versions:
    sys.exit(f"AGC PRX has inconsistent or missing SDK metadata: {sorted(sdk_versions, key=str)}")
sdk_version = sdk_versions.pop()


def run(args, cwd, env=None):
    result = subprocess.run(args, cwd=cwd, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if result.returncode:
        raise AssertionError(result.stdout + result.stderr)
    return result


with tempfile.TemporaryDirectory(prefix="recompilex-manifest-e2e-") as temporary:
    root = pathlib.Path(temporary)
    ios_tools = root / "tools/ios"
    ios_tools.mkdir(parents=True)
    for name in ("write-ios-library-manifest.py", "verify-ios-build-provenance.py", "macho_inspect.py", "submodule_status.py", "ipa_compatibility.py", "create-ipa-library-baseline.py", "replace-ios-library-in-ipa.py"):
        shutil.copy2(source_root / "tools/ios" / name, ios_tools / name)
    (root / ".gitignore").write_text("build-ios-agc-targeted/\nios-build-manifest.json\nXcode/\n__pycache__/\n")
    sdk = root / f"Xcode/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS{sdk_version}.sdk"
    sdk.mkdir(parents=True)
    run(["git", "init", "-q"], root)
    run(["git", "config", "user.email", "fixture@example.invalid"], root)
    run(["git", "config", "user.name", "Fixture"], root)
    run(["git", "add", "."], root)
    run(["git", "commit", "-qm", "manifest fixture"], root)
    build = root / "build-ios-agc-targeted/core/libs/libs"
    build.mkdir(parents=True)
    prx = build / "libSceAgcDriver.prx"
    shutil.copy2(prx_source, prx)
    env = dict(os.environ, IOS_SDK_PATH=str(sdk), IOS_SDK_VERSION=sdk_version, IOS_DEPLOYMENT_TARGET="18.0", IOS_TARGET_ARCH="arm64", IOS_TARGET_TRIPLE="arm64-apple-ios18.0")
    run([sys.executable, str(ios_tools / "verify-ios-build-provenance.py")], root, env)
    run([sys.executable, str(ios_tools / "write-ios-library-manifest.py"), "--mode", "libSceAgcDriver", "--build", "build-ios-agc-targeted", "--output", "ios-build-manifest.json"], root, env)
    target = json.loads((root / "ios-build-manifest.json").read_text())
    assert target["libraries"][0]["size"] == prx.stat().st_size
    ipa = root / "DreamingSarah.ipa"
    app = "Payload/DreamingSarah.app"
    with zipfile.ZipFile(ipa, "w", zipfile.ZIP_DEFLATED) as archive:
        archive.writestr(f"{app}/RxPlayer", b"player")
        archive.writestr(f"{app}/Frameworks/Game.dylib", b"existing-game-dylib")
        archive.write(prx, f"{app}/Frameworks/libSceAgcDriver.prx")
        archive.write(prx, f"{app}/Frameworks/libSceUserService.prx")
        archive.writestr(f"{app}/Frameworks/librx_runtime.dylib", b"runtime")
        archive.writestr(f"{app}/Frameworks/libMoltenVK.dylib", b"moltenvk")
    baseline = root / "legacy-baseline.json"
    run([sys.executable, str(ios_tools / "create-ipa-library-baseline.py"), "--ipa", str(ipa), "--source-commit", target["source_commit"], "--target-manifest", str(root / "ios-build-manifest.json"), "--output", str(baseline), "--repository", str(root)], root, env)
    output = root / "DreamingSarah-replaced.ipa"
    run([sys.executable, str(ios_tools / "replace-ios-library-in-ipa.py"), "--ipa", str(ipa), "--base-manifest", str(baseline), "--target-manifest", str(root / "ios-build-manifest.json"), "--replacement", str(prx), "--output", str(output), "--repository", str(root)], root, env)
    with zipfile.ZipFile(ipa) as before, zipfile.ZipFile(output) as after:
        assert after.testzip() is None
        assert before.read(f"{app}/Frameworks/Game.dylib") == after.read(f"{app}/Frameworks/Game.dylib")
        assert before.read(f"{app}/Frameworks/libSceAgcDriver.prx") == after.read(f"{app}/Frameworks/libSceAgcDriver.prx")
print("manifest end-to-end fixture passed: real PRX inspection, provenance manifest, legacy IPA baseline, replacement utility and unchanged Game.dylib")
