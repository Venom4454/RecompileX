import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_verify_artifacts import SOURCE_REVISION, make_fixture


ROOT = Path(__file__).resolve().parents[3]
PACKAGER = ROOT / "tools/ios/package-rx-probe-app.sh"


def create_ditto_stub(directory):
    tools = directory / "host-tools"
    tools.mkdir()
    ditto = tools / "ditto"
    ditto.write_text("#!/bin/sh\ncp -Rp \"$1\" \"$2\"\n")
    ditto.chmod(0o755)
    return tools


def create_portable_host_tools(directory):
    tools = directory / "portable-host-tools"
    tools.mkdir()
    for name in ("bash", "basename", "cmp", "cp", "dirname", "mkdir", "mktemp", "mv", "python3", "rm", "unzip", "zip"):
        (tools / name).symlink_to(subprocess.check_output(("which", name), text=True).strip())
    return tools


class RxProbeAppPackagingTests(unittest.TestCase):
    def run_packager(self, app, ipa, build_dir, tools):
        metadata = build_dir / "rxprobe-app-provenance.json"
        record = subprocess.run((
            "python3", str(ROOT / "tools/ios/probe/app_provenance.py"),
            "--record", "--app", str(app), "--metadata", str(metadata),
            "--source-revision", SOURCE_REVISION, "--xcode-version", "26.6",
            "--xcode-build", "17F113", "--sdk-version", "26.5",
        ), text=True, capture_output=True)
        if record.returncode != 0:
            return record
        environment = os.environ.copy()
        environment["PATH"] = str(tools) + os.pathsep + environment["PATH"]
        return subprocess.run(
            ("bash", str(PACKAGER), str(app), str(ipa), str(metadata), str(build_dir)),
            text=True, capture_output=True, env=environment,
        )

    def test_package_helper_publishes_validated_outputs_and_preserves_existing_outputs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            app, _, _ = make_fixture(root)
            build_dir = root / "build"
            output = root / "deliverables/RxProbe-unsigned.ipa"
            tools = create_ditto_stub(root)
            result = self.run_packager(app, output, build_dir, tools)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            self.assertTrue(output.is_file())
            self.assertTrue(output.with_suffix(".zip").is_file())
            self.assertTrue(output.with_name("RxProbe-unsigned-manifest.json").is_file())
            self.assertFalse(list(build_dir.glob("unvalidated-candidate.*")))
            original = output.read_bytes()
            rejected = self.run_packager(app, output, build_dir, tools)
            self.assertNotEqual(rejected.returncode, 0)
            self.assertIn("refusing to replace an existing RxProbe output", rejected.stderr)
            self.assertEqual(output.read_bytes(), original)

    def test_package_helper_retains_invalid_candidate_and_stage_logs(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            app, _, _ = make_fixture(root)
            (app / "RxProbe").write_bytes(b"not a Mach-O")
            build_dir = root / "build"
            output = root / "deliverables/RxProbe-unsigned.ipa"
            tools = create_ditto_stub(root)
            result = self.run_packager(app, output, build_dir, tools)
            self.assertNotEqual(result.returncode, 0)
            candidates = list(build_dir.glob("unvalidated-candidate.*"))
            self.assertEqual(len(candidates), 1)
            self.assertTrue((candidates[0] / "package.log").is_file())
            self.assertTrue((candidates[0] / "verification.log").is_file())
            self.assertFalse(output.exists())
            self.assertFalse(output.with_suffix(".zip").exists())
            self.assertIn("artifact verification failed", result.stderr)

    def test_package_helper_uses_portable_copy_when_ditto_is_unavailable(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            app, _, _ = make_fixture(root)
            build_dir = root / "build"
            output = root / "deliverables/RxProbe-unsigned.ipa"
            tools = create_portable_host_tools(root)
            result = self.run_packager(app, output, build_dir, tools)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            self.assertTrue(output.is_file())
            self.assertTrue(output.with_suffix(".zip").is_file())
            self.assertTrue(output.with_name("RxProbe-unsigned-manifest.json").is_file())
            self.assertFalse(list(build_dir.glob("unvalidated-candidate.*")))


if __name__ == "__main__":
    unittest.main()
