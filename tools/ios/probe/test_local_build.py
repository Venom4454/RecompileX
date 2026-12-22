import json
import io
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout, redirect_stderr
from pathlib import Path
from unittest.mock import patch

import local_build
import preflight


def run_git(root, *arguments, check=True):
    result = subprocess.run(["git", "-C", str(root), *arguments], capture_output=True, text=True, check=False)
    if check and result.returncode:
        raise AssertionError(result.stderr or result.stdout)
    return result


def make_remote(directory):
    directory = Path(directory)
    remote = directory / "remote.git"
    seed = directory / "seed"
    clone = directory / "clone"
    subprocess.run(["git", "init", "--bare", "--initial-branch=main", str(remote)], check=True, capture_output=True)
    subprocess.run(["git", "init", "--initial-branch=main", str(seed)], check=True, capture_output=True)
    run_git(seed, "config", "user.name", "Build Test")
    run_git(seed, "config", "user.email", "build-test@example.invalid")
    (seed / "source.txt").write_text("base\n", encoding="utf-8")
    run_git(seed, "add", "source.txt")
    run_git(seed, "commit", "-m", "base")
    run_git(seed, "remote", "add", "origin", str(remote))
    run_git(seed, "push", "-u", "origin", "main")
    subprocess.run(["git", "clone", str(remote), str(clone)], check=True, capture_output=True)
    run_git(clone, "config", "user.name", "Build Test")
    run_git(clone, "config", "user.email", "build-test@example.invalid")
    return remote, seed, clone


def commit_file(root, name, value, message):
    path = Path(root) / name
    path.write_text(value, encoding="utf-8")
    run_git(root, "add", name)
    run_git(root, "commit", "-m", message)


def make_local_build_repo(root):
    root = Path(root)
    subprocess.run(["git", "init", "--initial-branch=main", str(root)], check=True, capture_output=True)
    run_git(root, "config", "user.name", "Build Test")
    run_git(root, "config", "user.email", "build-test@example.invalid")
    (root / "tools/ios").mkdir(parents=True)
    (root / "tools/ios/build-llvm-ios.sh").write_text("builder identity\n", encoding="utf-8")
    (root / "source.txt").write_text("source\n", encoding="utf-8")
    submodule = root / "3rdparty/llvm-project"
    submodule.mkdir(parents=True)
    subprocess.run(["git", "init", "--initial-branch=main", str(submodule)], check=True, capture_output=True)
    run_git(submodule, "config", "user.name", "Build Test")
    run_git(submodule, "config", "user.email", "build-test@example.invalid")
    (submodule / "source.txt").write_text("llvm pin\n", encoding="utf-8")
    run_git(submodule, "add", "source.txt")
    run_git(submodule, "commit", "-m", "llvm fixture")
    llvm_revision = run_git(submodule, "rev-parse", "HEAD").stdout.strip()
    run_git(root, "add", "tools/ios/build-llvm-ios.sh", "source.txt")
    run_git(root, "update-index", "--add", "--cacheinfo", f"160000,{llvm_revision},3rdparty/llvm-project")
    run_git(root, "commit", "-m", "fixture")
    return run_git(root, "rev-parse", "HEAD").stdout.strip()


class LocalBuildTests(unittest.TestCase):
    def test_clean_main_fast_forwards_without_reset(self):
        with tempfile.TemporaryDirectory() as temporary:
            remote, seed, clone = make_remote(temporary)
            old = run_git(clone, "rev-parse", "HEAD").stdout.strip()
            commit_file(seed, "source.txt", "advanced\n", "advance main")
            run_git(seed, "push", "origin", "main")
            messages = []
            revision = local_build.synchronize_main(clone, messages.append)
            self.assertNotEqual(old, revision)
            self.assertEqual(run_git(clone, "rev-parse", "HEAD").stdout.strip(), revision)
            self.assertIn("fast-forwarded", " ".join(messages))

    def test_dirty_repository_is_rejected_before_fetch(self):
        with tempfile.TemporaryDirectory() as temporary:
            remote, seed, clone = make_remote(temporary)
            (clone / "source.txt").write_text("uncommitted\n", encoding="utf-8")
            with self.assertRaisesRegex(local_build.BuildFailure, "repository is dirty"):
                local_build.synchronize_main(clone, lambda message: None)
            self.assertFalse((Path(clone) / ".git/FETCH_HEAD").exists())

    def test_divergent_main_is_rejected_without_rewriting_local_commit(self):
        with tempfile.TemporaryDirectory() as temporary:
            remote, seed, clone = make_remote(temporary)
            commit_file(clone, "local.txt", "local\n", "unpublished local")
            local_revision = run_git(clone, "rev-parse", "HEAD").stdout.strip()
            commit_file(seed, "remote.txt", "remote\n", "remote main")
            run_git(seed, "push", "origin", "main")
            with self.assertRaisesRegex(local_build.BuildFailure, "divergent or unpublished local history"):
                local_build.synchronize_main(clone, lambda message: None)
            self.assertEqual(run_git(clone, "rev-parse", "HEAD").stdout.strip(), local_revision)

    def test_flock_prevents_duplicate_build_and_reuses_released_lock(self):
        with tempfile.TemporaryDirectory() as temporary:
            repo = Path(temporary) / "repo"
            repo.mkdir()
            run_git(repo, "init", "--initial-branch=main")
            first, lock_path = local_build.acquire_build_lock(repo, "20260101T000000Z-aaaaaaaaaaaa")
            active, metadata = local_build.build_lock_active(repo)
            self.assertTrue(active)
            self.assertEqual(metadata["attemptId"], "20260101T000000Z-aaaaaaaaaaaa")
            with self.assertRaisesRegex(local_build.BuildFailure, "another local build holds the lock"):
                local_build.acquire_build_lock(repo, "20260101T000001Z-bbbbbbbbbbbb")
            os.close(first)
            active, _ = local_build.build_lock_active(repo)
            self.assertFalse(active)
            second, _ = local_build.acquire_build_lock(repo, "20260101T000002Z-cccccccccccc")
            os.close(second)
            self.assertTrue(lock_path.is_file())

    def test_lock_remains_held_by_surviving_grandchild_after_worker_exits(self):
        with tempfile.TemporaryDirectory() as temporary:
            repo = Path(temporary) / "repo"
            repo.mkdir()
            run_git(repo, "init", "--initial-branch=main")
            descriptor, _ = local_build.acquire_build_lock(repo, "20260101T000020Z-aaaaaaaaaaaa")
            script = (
                "import subprocess,sys; "
                "child=subprocess.Popen(['bash','-c','sleep 1.2'], pass_fds=(int(sys.argv[1]),), start_new_session=True); "
                "print(child.pid, flush=True); child.wait()"
            )
            worker = subprocess.Popen([sys.executable, "-c", script, str(descriptor)],
                                      stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
                                      pass_fds=(descriptor,), start_new_session=True)
            self.assertTrue(worker.stdout.readline().strip())
            worker.terminate()
            worker.wait(timeout=5)
            os.close(descriptor)
            self.assertTrue(local_build.build_lock_active(repo)[0])
            with self.assertRaisesRegex(local_build.BuildFailure, "another local build holds the lock"):
                local_build.acquire_build_lock(repo, "20260101T000021Z-bbbbbbbbbbbb")
            worker.communicate(timeout=5)
            deadline = local_build.time.monotonic() + 3
            while local_build.build_lock_active(repo)[0] and local_build.time.monotonic() < deadline:
                local_build.time.sleep(0.05)
            self.assertFalse(local_build.build_lock_active(repo)[0])
            replacement, _ = local_build.acquire_build_lock(repo, "20260101T000022Z-cccccccccccc")
            os.close(replacement)

    def test_orchestration_handoff_tracks_synchronized_source_revision(self):
        with tempfile.TemporaryDirectory() as temporary:
            remote, seed, clone = make_remote(temporary)
            initial = Path(local_build.__file__).read_text(encoding="utf-8")
            initial_digest = local_build.hashlib.sha256(initial.encode()).hexdigest()
            helper = Path(seed) / "tools/ios/probe/local_build.py"
            helper.parent.mkdir(parents=True)
            helper.write_text(initial + "\nREMOTE_REVISION_MARKER = 'updated'\n", encoding="utf-8")
            run_git(seed, "add", "tools/ios/probe/local_build.py")
            run_git(seed, "commit", "-m", "Add build orchestration")
            run_git(seed, "push", "origin", "main")
            revision = local_build.synchronize_main(clone, lambda message: None)
            self.assertTrue(local_build.orchestration_changed_on_disk(clone, initial_digest))
            build = local_build.LocalBuild(clone, Path(temporary) / "builds", Path(temporary) / "artifacts", Path(temporary) / "llvm")
            run_id = "20260101T000023Z-dddddddddddd"
            attempt, state_path, log_path = build.create_attempt(run_id, False)
            with patch.object(local_build.os, "execv") as execv:
                self.assertTrue(build.handoff_synchronized_revision(run_id, 42, revision, initial_digest))
            command = execv.call_args.args[1]
            self.assertIn("--synced-revision", command)
            self.assertEqual(command[command.index("--synced-revision") + 1], revision)
            self.assertEqual(command[command.index("--worker") + 1], run_id)
            self.assertEqual(command[command.index("--lock-fd") + 1], "42")
            self.assertTrue(log_path.is_file())
            self.assertEqual(local_build.read_json(state_path)["attemptId"], run_id)

    def test_build_environment_defaults_preserve_existing_cache_and_set_four_gibibyte_limit(self):
        custom = local_build.build_environment_defaults({"CCACHE_DIR": "/existing/ccache"}, "/home/test")
        self.assertEqual(custom["CCACHE_DIR"], "/existing/ccache")
        self.assertEqual(custom["CCACHE_MAXSIZE"], "4G")
        self.assertEqual(custom["IOS_TARGET_ARCH"], "arm64")
        self.assertEqual(custom["IOS_DEPLOYMENT_TARGET"], "18.0")
        default = local_build.build_environment_defaults({}, "/home/test")
        self.assertEqual(default["CCACHE_DIR"], "/home/test/Library/Caches/recompilex/llvm-ios/ccache")

    def test_launcher_initializes_brew_appleclang_and_existing_cache_defaults(self):
        with tempfile.TemporaryDirectory() as temporary:
            home = Path(temporary) / "home"
            fake = Path(temporary) / "bin"
            home.mkdir()
            fake.mkdir()
            (fake / "uname").write_text("#!/bin/sh\necho Darwin\n", encoding="utf-8")
            (fake / "brew").write_text("#!/bin/sh\n[ \"$1\" = shellenv ] && echo 'export BREW_SENTINEL=ready'\n", encoding="utf-8")
            (fake / "xcrun").write_text("#!/bin/sh\ncase \"$2\" in clang) echo /xcode/clang ;; clang++) echo /xcode/clang++ ;; *) exit 2 ;; esac\n", encoding="utf-8")
            (fake / "python3").write_text("#!/bin/sh\nprintf '%s\\n' \"$BREW_SENTINEL|$CC|$CXX|$RXPROBE_HOST_CXX|$CCACHE_DIR|$CCACHE_MAXSIZE|$IOS_TARGET_ARCH|$IOS_DEPLOYMENT_TARGET\"\n", encoding="utf-8")
            for item in fake.iterdir():
                item.chmod(0o700)
            script = Path(local_build.__file__).resolve().parents[1] / "build-local.sh"
            environment = {"HOME": str(home), "PATH": str(fake), "CCACHE_DIR": "/existing/cache"}
            result = subprocess.run(["/bin/bash", str(script), "status"], env=environment, capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("ready|/xcode/clang|/xcode/clang++|/xcode/clang++|/existing/cache|4G|arm64|18.0", result.stdout)

    def test_stale_pid_metadata_and_pid_reuse_do_not_hold_unlocked_flock(self):
        with tempfile.TemporaryDirectory() as temporary:
            repo = Path(temporary) / "repo"
            repo.mkdir()
            run_git(repo, "init", "--initial-branch=main")
            lock_path = local_build.git_common_directory(repo) / "recompilex-local-build.lock"
            lock_path.write_text(json.dumps({"pid": os.getpid(), "attemptId": "old", "role": "worker"}), encoding="utf-8")
            active, metadata = local_build.build_lock_active(repo)
            self.assertFalse(active)
            self.assertEqual(metadata["attemptId"], "old")
            descriptor, _ = local_build.acquire_build_lock(repo, "20260101T000003Z-dddddddddddd")
            self.assertTrue(local_build.build_lock_active(repo)[0])
            os.close(descriptor)

    def test_llvm_cache_reuses_only_full_identity_and_arm64_inventory(self):
        with tempfile.TemporaryDirectory() as temporary:
            repo = Path(temporary) / "repo"
            revision = make_local_build_repo(repo)
            prefix = Path(temporary) / "prefix"
            (prefix / "include").mkdir(parents=True)
            (prefix / "lib").mkdir()
            for index in range(83):
                (prefix / "lib" / f"lib{index:02}.a").write_bytes(b"archive")
            xcode = "Xcode 27.3\nBuild version 27C47\n"
            identity = local_build.llvm_identity(repo, xcode)
            (prefix / "manifest.json").write_text(json.dumps({**identity, "archives": 83}), encoding="utf-8")
            def lipo(command, **kwargs):
                return subprocess.CompletedProcess(command, 0, "Non-fat file: archive.a is architecture: arm64", "")
            valid, reason, actual = local_build.validate_llvm_prefix(repo, prefix, xcode, capture=lipo)
            self.assertTrue(valid, reason)
            self.assertEqual(actual["revision"], run_git(repo, "ls-tree", "HEAD", "3rdparty/llvm-project").stdout.split()[2])
            self.assertEqual(len(list((prefix / "lib").glob("*.a"))), 83)

    def test_llvm_cache_mismatch_fails_by_default_and_requires_explicit_authorization(self):
        with self.assertRaisesRegex(local_build.BuildFailure, "no LLVM rebuild was started"):
            local_build.cache_action(False, False, "cache key mismatch")
        self.assertEqual(local_build.cache_action(False, True, "cache key mismatch"), "rebuild")
        self.assertEqual(local_build.cache_action(True, False, "matching identity"), "reuse")

    def test_prefix_architecture_check_rejects_arm64e_without_arm64(self):
        with tempfile.TemporaryDirectory() as temporary:
            repo = Path(temporary) / "repo"
            make_local_build_repo(repo)
            prefix = Path(temporary) / "prefix"
            (prefix / "include").mkdir(parents=True)
            (prefix / "lib").mkdir()
            archive = prefix / "lib/libOnlyArm64e.a"
            archive.write_bytes(b"archive")
            xcode = "Xcode 27.3\nBuild version 27C47\n"
            identity = local_build.llvm_identity(repo, xcode)
            (prefix / "manifest.json").write_text(json.dumps({**identity, "archives": 1}), encoding="utf-8")
            def lipo(command, **kwargs):
                return subprocess.CompletedProcess(command, 0, "Non-fat file: libOnlyArm64e.a is architecture: arm64e", "")
            valid, reason, _ = local_build.validate_llvm_prefix(repo, prefix, xcode, capture=lipo)
            self.assertFalse(valid)
            self.assertIn("not verified as ARM64", reason)

    def test_failed_attempt_state_is_durable_and_running_without_lock_is_interrupted(self):
        running = {"state": "running", "stage": "integrated RxProbe build", "startedAtEpoch": 10}
        self.assertEqual(local_build.effective_attempt_state(running, True), "running")
        self.assertEqual(local_build.effective_attempt_state(running, False), "interrupted")
        with tempfile.TemporaryDirectory() as temporary:
            state_path = Path(temporary) / "state.json"
            local_build.atomic_json(state_path, {"state": "failed", "exitStatus": 1, "failure": "mock failure"})
            loaded = local_build.read_json(state_path)
            self.assertEqual(loaded["state"], "failed")
            self.assertEqual(loaded["exitStatus"], 1)

    def test_atomic_state_interruption_preserves_previous_success_record(self):
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "latest-successful.json"
            previous = {"schema": 1, "attemptId": "20260101T000000Z-aaaaaaaaaaaa", "sourceRevision": "a" * 40}
            local_build.atomic_json(path, previous)
            with patch.object(local_build.os, "replace", side_effect=OSError("interrupted publication")):
                with self.assertRaises(OSError):
                    local_build.atomic_json(path, {"schema": 1, "attemptId": "20260101T000001Z-bbbbbbbbbbbb", "sourceRevision": "b" * 40})
            self.assertEqual(local_build.read_json(path), previous)
            self.assertFalse(any(item.name.endswith(".tmp") for item in Path(temporary).iterdir()))

    def test_publication_failure_preserves_previous_verified_pointer(self):
        with tempfile.TemporaryDirectory() as temporary:
            artifact_root = Path(temporary) / "artifacts"
            old_id = "20260101T000024Z-eeeeeeeeeeee"
            old_dir = artifact_root / "attempts" / old_id
            old_dir.mkdir(parents=True)
            old = {"attemptId": old_id, "sourceRevision": "a" * 40, "state": "published"}
            local_build.atomic_json(old_dir / "state.json", old)
            local_build.write_success_pointer(artifact_root, old_id, old["sourceRevision"])
            with patch.object(local_build, "write_success_pointer", side_effect=OSError("pointer replacement failed")):
                with self.assertRaises(OSError):
                    local_build.write_success_pointer(artifact_root, "20260101T000025Z-ffffffffffff", "b" * 40)
            pointer = local_build.read_json(artifact_root / "latest-successful.json")
            self.assertEqual(pointer["attemptId"], old_id)
            self.assertEqual(local_build.latest_success_path(artifact_root), old_dir / "state.json")

    def test_verified_state_is_successful_only_when_latest_pointer_names_it(self):
        verified = {"attemptId": "20260101T000026Z-aaaaaaaaaaaa", "sourceRevision": "c" * 40, "state": "verified"}
        pointer = {"attemptId": verified["attemptId"], "sourceRevision": verified["sourceRevision"]}
        self.assertEqual(local_build.effective_success_state(verified, pointer), "published")
        self.assertEqual(local_build.effective_success_state(verified, None), "verified")

    def test_pipeline_pointer_failure_leaves_previous_success_and_new_attempt_verified_unpublished(self):
        with tempfile.TemporaryDirectory() as temporary:
            coordinator, revision, run_id, state_path, pending_log, builds_root, artifacts_root = self._pipeline_fixture(temporary)
            old_id = "20260101T000028Z-cccccccccccc"
            old_attempt = artifacts_root / "attempts" / old_id
            old_attempt.mkdir(parents=True)
            old_state = {"attemptId": old_id, "sourceRevision": "d" * 40, "state": "published"}
            local_build.atomic_json(old_attempt / "state.json", old_state)
            local_build.write_success_pointer(artifacts_root, old_id, old_state["sourceRevision"])
            calls = []
            with patch.object(local_build, "require_build_environment", return_value=("Xcode 27.3\nBuild version 27C47\n", "27.3", "27C47", "27.3")), \
                 patch.object(local_build, "synchronize_main", return_value=revision), \
                 patch.object(local_build, "ensure_safe_git_state"), \
                 patch.object(local_build, "validate_llvm_prefix", return_value=(True, "matching", {"key": "a" * 64, "revision": "b" * 40})), \
                 patch.object(local_build, "run_logged", side_effect=self._mock_logged_stages(revision, calls, coordinator.root)), \
                 patch.object(local_build, "verify_artifacts", return_value={"sourceRevision": revision}), \
                 patch.object(local_build, "write_success_pointer", side_effect=OSError("injected pointer failure")):
                with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                    self.assertEqual(coordinator.run_pipeline(run_id, state_path), 1)
            state = local_build.read_json(state_path)
            self.assertEqual(state["state"], "verified")
            self.assertEqual(state["publicationStatus"], "failed; prior success pointer preserved")
            self.assertEqual(local_build.read_json(artifacts_root / "latest-successful.json")["attemptId"], old_id)

    def test_pipeline_state_write_failure_after_pointer_does_not_report_failed_build(self):
        with tempfile.TemporaryDirectory() as temporary:
            coordinator, revision, run_id, state_path, pending_log, builds_root, artifacts_root = self._pipeline_fixture(temporary)
            calls = []
            original_update = local_build.update_state
            def fail_published_state(path, **changes):
                if changes.get("state") == "published":
                    raise OSError("injected state replacement failure")
                return original_update(path, **changes)
            with patch.object(local_build, "require_build_environment", return_value=("Xcode 27.3\nBuild version 27C47\n", "27.3", "27C47", "27.3")), \
                 patch.object(local_build, "synchronize_main", return_value=revision), \
                 patch.object(local_build, "ensure_safe_git_state"), \
                 patch.object(local_build, "validate_llvm_prefix", return_value=(True, "matching", {"key": "a" * 64, "revision": "b" * 40})), \
                 patch.object(local_build, "run_logged", side_effect=self._mock_logged_stages(revision, calls, coordinator.root)), \
                 patch.object(local_build, "verify_artifacts", return_value={"sourceRevision": revision}), \
                 patch.object(local_build, "update_state", side_effect=fail_published_state):
                with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                    self.assertEqual(coordinator.run_pipeline(run_id, state_path), 0)
            self.assertEqual(local_build.read_json(artifacts_root / "latest-successful.json")["attemptId"], run_id)
            self.assertEqual(local_build.effective_success_state(local_build.read_json(state_path),
                                                                 local_build.read_json(artifacts_root / "latest-successful.json")), "published")

    def test_historical_baseline_registration_verifies_before_publishing_and_preserves_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = local_build.LocalBuild(root / "repo", root / "builds", root / "artifacts", root / "llvm")
            candidate = {"sourceRevision": local_build.BASELINE_REVISION, "ipa": str(root / "old.ipa"),
                         "liveContainerZip": str(root / "old.zip"), "manifest": str(root / "old-manifest.json"),
                         "app": str(root / "RxProbe.app"), "appProvenance": str(root / "app-provenance.json"),
                         "recoveryArchive": str(root / "recovery.tar.gz")}
            candidate["manifest"] = str(root / "1ef6d96957" / "RxProbe-manifest.json")
            for value in (candidate["ipa"], candidate["liveContainerZip"], candidate["manifest"], candidate["appProvenance"]):
                Path(value).parent.mkdir(parents=True, exist_ok=True)
                Path(value).write_bytes(b"baseline fixture")
            Path(candidate["app"]).mkdir()
            with patch.object(local_build, "discover_baseline", return_value=[candidate]), \
                 patch.object(local_build, "verify_artifacts", return_value={"sourceRevision": local_build.BASELINE_REVISION}) as verify:
                published = local_build.register_verified_baseline(build)
            verify.assert_called_once_with(build.root, candidate)
            self.assertEqual(published["sourceRevision"], local_build.BASELINE_REVISION)
            self.assertEqual(local_build.get_latest_success(build.artifacts_root)["sourceRevision"], local_build.BASELINE_REVISION)
            self.assertEqual(Path(candidate["ipa"]).read_bytes(), b"baseline fixture")

    def test_failed_historical_baseline_verification_does_not_publish_or_modify_candidates(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = local_build.LocalBuild(root / "repo", root / "builds", root / "artifacts", root / "llvm")
            candidate = {"sourceRevision": local_build.BASELINE_REVISION}
            with patch.object(local_build, "discover_baseline", return_value=[candidate]), \
                 patch.object(local_build, "verify_artifacts", side_effect=local_build.BuildFailure("wrong source revision")):
                with self.assertRaisesRegex(local_build.BuildFailure, "left untouched and not registered"):
                    local_build.register_verified_baseline(build)
            self.assertIsNone(local_build.read_json(build.artifacts_root / "latest-successful.json"))

    def test_baseline_migration_never_replaces_a_different_latest_success(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = local_build.LocalBuild(root / "repo", root / "builds", root / "artifacts", root / "llvm")
            attempt_id = "20260101T000029Z-dddddddddddd"
            attempt = build.artifacts_root / "attempts" / attempt_id
            attempt.mkdir(parents=True)
            prior = {"attemptId": attempt_id, "sourceRevision": "e" * 40, "state": "published"}
            local_build.atomic_json(attempt / "state.json", prior)
            local_build.write_success_pointer(build.artifacts_root, attempt_id, prior["sourceRevision"])
            with patch.object(local_build, "verify_artifacts") as verify:
                with self.assertRaisesRegex(local_build.BuildFailure, "will not replace it"):
                    local_build.register_verified_baseline(build)
            verify.assert_not_called()
            self.assertEqual(local_build.read_json(build.artifacts_root / "latest-successful.json")["sourceRevision"], "e" * 40)

    def test_log_follow_observes_pending_to_revision_log_transition_and_terminal_exit(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            artifact_root = root / "artifacts"
            run_id = "20260101T000027Z-bbbbbbbbbbbb"
            attempt = artifact_root / "attempts" / run_id
            attempt.mkdir(parents=True)
            pending = artifact_root / "logs" / f"pending-{run_id}.log"
            pending.parent.mkdir(parents=True)
            pending.write_text("started\n", encoding="utf-8")
            state = {"attemptId": run_id, "state": "running", "logPath": str(pending), "startedAtEpoch": local_build.time.time()}
            local_build.atomic_json(attempt / "state.json", state)
            build = local_build.LocalBuild(root / "repo", root / "builds", artifact_root, root / "llvm")
            output = io.StringIO()
            class BufferProxy:
                def write(self, data):
                    output.write(data.decode("utf-8", errors="replace") if isinstance(data, bytes) else data)
                @property
                def buffer(self):
                    return self
                def flush(self):
                    pass
            (artifact_root / "latest-attempt.json").write_text(json.dumps({"attemptId": run_id}), encoding="utf-8")
            def rotate_and_finish():
                local_build.time.sleep(0.15)
                final = artifact_root / "logs" / ("a" * 40) / f"{run_id}.log"
                final.parent.mkdir(parents=True)
                os.link(pending, final)
                pending.unlink()
                with final.open("a", encoding="utf-8") as stream:
                    stream.write("revision-bound\n")
                state["state"] = "published"
                state["logPath"] = str(final)
                local_build.atomic_json(attempt / "state.json", state)
                local_build.time.sleep(0.35)
                with final.open("a", encoding="utf-8") as stream:
                    stream.write("terminal\n")
            writer = local_build.threading.Thread(target=rotate_and_finish)
            writer.start()
            with patch.object(local_build.sys, "stdout", BufferProxy()):
                self.assertEqual(local_build.command_log(build, follow=True), 0)
            writer.join(timeout=3)
            self.assertIn("started", output.getvalue())
            self.assertIn("revision-bound", output.getvalue())
            self.assertIn("terminal", output.getvalue())

    def test_existing_success_pointer_is_preserved_when_verification_fails(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            artifact_root = root / "artifacts"
            attempt = artifact_root / "attempts" / "20260101T000000Z-aaaaaaaaaaaa"
            attempt.mkdir(parents=True)
            state_path = attempt / "state.json"
            previous = {"schema": 1, "attemptId": "20260101T000000Z-aaaaaaaaaaaa", "sourceRevision": "a" * 40,
                        "state": "succeeded", "ipa": str(root / "ok.ipa")}
            local_build.atomic_json(state_path, previous)
            local_build.write_success_pointer(artifact_root, previous["attemptId"], previous["sourceRevision"])
            with self.assertRaisesRegex(local_build.BuildFailure, "lacks application"):
                local_build.verify_artifacts(root, previous)
            self.assertEqual(local_build.read_json(artifact_root / "latest-successful.json")["attemptId"], previous["attemptId"])

    def test_read_only_commands_do_not_fetch_or_create_build_state(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            remote, seed, repo = make_remote(root)
            build_root = root / "builds"
            artifacts_root = root / "artifacts"
            helper = Path(local_build.__file__).resolve()
            for command in ("status", "log", "errors", "artifacts", "verify", "doctor", "help"):
                result = subprocess.run([sys.executable, str(helper), "--root", str(repo), "--build-root", str(build_root),
                                         "--artifacts-root", str(artifacts_root), command], capture_output=True, text=True, check=False)
                self.assertIn(result.returncode, (0, 1), f"{command}: {result.stderr}")
            self.assertFalse(build_root.exists())
            self.assertFalse(artifacts_root.exists())
            self.assertFalse((Path(repo) / ".git/FETCH_HEAD").exists())

    def test_launcher_build_flow_reuses_verified_same_revision_without_commands(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            repo = root / "repo"
            revision = make_local_build_repo(repo)
            build_root = root / "builds"
            artifacts_root = root / "artifacts"
            old_id = "20260101T000000Z-aaaaaaaaaaaa"
            old_attempt = artifacts_root / "attempts" / old_id
            old_attempt.mkdir(parents=True)
            previous = {"schema": 1, "attemptId": old_id, "sourceRevision": revision, "state": "succeeded",
                        "ipa": str(root / "rx.ipa"), "liveContainerZip": str(root / "rx.zip"), "manifest": str(root / "rx-manifest.json"),
                        "app": str(root / "RxProbe.app"), "appProvenance": str(root / "app-provenance.json")}
            local_build.atomic_json(old_attempt / "state.json", previous)
            local_build.write_success_pointer(artifacts_root, old_id, revision)
            run_id = "20260101T000001Z-bbbbbbbbbbbb"
            attempt_dir = artifacts_root / "attempts" / run_id
            attempt_dir.mkdir(parents=True)
            state_path = attempt_dir / "state.json"
            local_build.atomic_json(state_path, local_build.new_state(run_id, build_root, artifacts_root, root / "run.log", False))
            (root / "run.log").write_text("", encoding="utf-8")
            coordinator = local_build.LocalBuild(repo, build_root, artifacts_root, root / "llvm")
            with patch.object(local_build, "require_build_environment", return_value=("Xcode 27.3\nBuild version 27C47\n", "27.3", "27C47", "27.3")), \
                 patch.object(local_build, "synchronize_main", return_value=revision), \
                 patch.object(local_build, "verify_artifacts", return_value={"sourceRevision": revision}) as verify, \
                 patch.object(local_build, "run_logged") as run_logged:
                self.assertEqual(coordinator.run_pipeline(run_id, state_path), 0)
            verify.assert_called_once()
            run_logged.assert_not_called()
            self.assertEqual(local_build.read_json(state_path)["state"], "reused")
            self.assertEqual(local_build.read_json(artifacts_root / "latest-successful.json")["attemptId"], old_id)

    def _pipeline_fixture(self, temporary, run_id="20260101T000010Z-eeeeeeeeeeee"):
        root = Path(temporary)
        repo = root / "repo"
        revision = make_local_build_repo(repo)
        builds_root = root / "builds"
        artifacts_root = root / "artifacts"
        coordinator = local_build.LocalBuild(repo, builds_root, artifacts_root, root / "llvm")
        attempt, state_path, pending_log = coordinator.create_attempt(run_id, False)
        return coordinator, revision, run_id, state_path, pending_log, builds_root, artifacts_root

    def _mock_logged_stages(self, revision, called, repo):
        def run_logged(command, cwd, log_path, env=None):
            called.append((command, env))
            local_build.write_log_line(log_path, "mocked " + command[0])
            if "preflight-rxprobe.sh" in str(command[1]):
                stamp = Path(command[command.index("--stamp") + 1])
                stamp.parent.mkdir(parents=True, exist_ok=True)
                self.assertEqual(preflight.write_host_preflight_stamp(repo, stamp), [])
                self.assertEqual(preflight.verify_host_preflight_stamp(repo, stamp), [])
            if "build-rx-probe.sh" in str(command[1]):
                ipa = Path(command[-1])
                ipa.write_bytes(b"synthetic IPA")
                wrapper = ipa.with_suffix(".zip")
                wrapper.write_bytes(b"synthetic LiveContainer ZIP")
                manifest = Path(str(ipa.with_suffix("")) + "-manifest.json")
                manifest.write_text(json.dumps({"sourceRevision": revision, "toolchain": {"xcode": "27.3", "xcodeBuild": "27C47", "sdk": "27.3"}}), encoding="utf-8")
                build_dir = Path(env["RXPROBE_BUILD_DIR"])
                app = build_dir / "Release-iphoneos/RxProbe.app"
                app.mkdir(parents=True)
                (app / "RxProbe").write_bytes(b"synthetic app")
                provenance = build_dir / "rxprobe-app-provenance.json"
                provenance.parent.mkdir(parents=True, exist_ok=True)
                provenance.write_text("{}\n", encoding="utf-8")
        return run_logged

    def test_mocked_build_pins_revision_passes_stamp_and_publishes_only_after_verification(self):
        with tempfile.TemporaryDirectory() as temporary:
            coordinator, revision, run_id, state_path, pending_log, builds_root, artifacts_root = self._pipeline_fixture(temporary)
            calls = []
            manifest = {"sourceRevision": revision, "verification": "passed"}
            def verify(root, state):
                self.assertEqual(state["sourceRevision"], revision)
                self.assertTrue(Path(state["ipa"]).is_file())
                self.assertTrue(Path(state["liveContainerZip"]).is_file())
                self.assertTrue(Path(state["manifest"]).is_file())
                return manifest
            with patch.object(local_build, "require_build_environment", return_value=("Xcode 27.3\nBuild version 27C47\n", "27.3", "27C47", "27.3")), \
                 patch.object(local_build, "synchronize_main", return_value=revision), \
                 patch.object(local_build, "ensure_safe_git_state"), \
                 patch.object(local_build, "validate_llvm_prefix", return_value=(True, "matching manifest and 83 ARM64 static archives", {"key": "a" * 64, "revision": "b" * 40, "xcode": "x", "deploymentTarget": "18.0"})), \
                 patch.object(local_build, "run_logged", side_effect=self._mock_logged_stages(revision, calls, coordinator.root)), \
                 patch.object(local_build, "verify_artifacts", side_effect=verify):
                with redirect_stdout(io.StringIO()):
                    self.assertEqual(coordinator.run_pipeline(run_id, state_path), 0)
            built = local_build.read_json(state_path)
            self.assertEqual(built["state"], "published")
            self.assertEqual(built["sourceRevision"], revision)
            self.assertEqual(built["exitStatus"], 0)
            self.assertEqual(local_build.read_json(artifacts_root / "latest-successful.json")["attemptId"], run_id)
            build_call = next(item for item in calls if "build-rx-probe.sh" in str(item[0][1]))
            self.assertEqual(build_call[1]["RXPROBE_HOST_PREFLIGHT_STAMP"], built["preflightStamp"])
            self.assertIn(revision, built["buildDirectory"])
            self.assertIn(revision, built["artifactDirectory"])
            self.assertTrue(Path(built["logPath"]).is_file())

    def test_explicit_cache_rebuild_option_runs_only_the_existing_pinned_builder(self):
        with tempfile.TemporaryDirectory() as temporary:
            coordinator, revision, run_id, state_path, pending_log, builds_root, artifacts_root = self._pipeline_fixture(
                temporary, "20260101T000011Z-ffffffffffff")
            local_build.update_state(state_path, allowLLVMRebuild=True)
            calls = []
            cache_checks = iter(((False, "cache manifest missing", {"key": "a" * 64, "revision": "b" * 40, "xcode": "x", "deploymentTarget": "18.0"}),
                                 (True, "matching manifest and 83 ARM64 static archives", {"key": "a" * 64, "revision": "b" * 40, "xcode": "x", "deploymentTarget": "18.0"})))
            with patch.object(local_build, "require_build_environment", return_value=("Xcode 27.3\nBuild version 27C47\n", "27.3", "27C47", "27.3")), \
                 patch.object(local_build, "synchronize_main", return_value=revision), \
                 patch.object(local_build, "ensure_safe_git_state"), \
                 patch.object(local_build, "validate_llvm_prefix", side_effect=lambda *args: next(cache_checks)), \
                 patch.object(local_build.shutil, "which", return_value="/mock/ninja"), \
                 patch.object(local_build, "run_logged", side_effect=self._mock_logged_stages(revision, calls, coordinator.root)), \
                 patch.object(local_build, "verify_artifacts", return_value={"sourceRevision": revision}):
                with redirect_stdout(io.StringIO()):
                    self.assertEqual(coordinator.run_pipeline(run_id, state_path), 0)
            builder_calls = [command for command, environment in calls if "build-llvm-ios.sh" in str(command)]
            self.assertEqual(len(builder_calls), 1)
            self.assertEqual(builder_calls[0][-1], str(coordinator.llvm_prefix))
            self.assertEqual(local_build.read_json(state_path)["state"], "published")

    def test_failed_artifact_verification_keeps_previous_success_pointer_and_deliverables(self):
        with tempfile.TemporaryDirectory() as temporary:
            coordinator, revision, run_id, state_path, pending_log, builds_root, artifacts_root = self._pipeline_fixture(temporary)
            previous_id = "20260101T000009Z-dddddddddddd"
            previous_attempt = artifacts_root / "attempts" / previous_id
            previous_attempt.mkdir(parents=True)
            previous_ipa = Path(temporary) / "previous.ipa"
            previous_zip = Path(temporary) / "previous.zip"
            previous_manifest = Path(temporary) / "previous-manifest.json"
            previous_app = Path(temporary) / "previous.app"
            previous_provenance = Path(temporary) / "previous-provenance.json"
            for path in (previous_ipa, previous_zip, previous_manifest, previous_provenance):
                path.write_bytes(b"preserved")
            previous_app.mkdir()
            old_revision = "c" * 40
            previous = {"schema": 1, "attemptId": previous_id, "sourceRevision": old_revision, "state": "succeeded",
                        "ipa": str(previous_ipa), "liveContainerZip": str(previous_zip), "manifest": str(previous_manifest),
                        "app": str(previous_app), "appProvenance": str(previous_provenance)}
            local_build.atomic_json(previous_attempt / "state.json", previous)
            local_build.write_success_pointer(artifacts_root, previous_id, old_revision)
            calls = []
            with patch.object(local_build, "require_build_environment", return_value=("Xcode 27.3\nBuild version 27C47\n", "27.3", "27C47", "27.3")), \
                 patch.object(local_build, "synchronize_main", return_value=revision), \
                 patch.object(local_build, "ensure_safe_git_state"), \
                 patch.object(local_build, "validate_llvm_prefix", return_value=(True, "matching manifest and 83 ARM64 static archives", {"key": "a" * 64, "revision": "b" * 40, "xcode": "x", "deploymentTarget": "18.0"})), \
                 patch.object(local_build, "run_logged", side_effect=self._mock_logged_stages(revision, calls, coordinator.root)), \
                 patch.object(local_build, "verify_artifacts", side_effect=local_build.BuildFailure("mock archive mismatch")):
                with redirect_stdout(io.StringIO()), redirect_stderr(io.StringIO()):
                    self.assertEqual(coordinator.run_pipeline(run_id, state_path), 1)
            self.assertEqual(local_build.read_json(state_path)["state"], "failed")
            self.assertIn("mock archive mismatch", local_build.read_json(state_path)["failure"])
            self.assertEqual(local_build.read_json(artifacts_root / "latest-successful.json")["attemptId"], previous_id)
            self.assertEqual(previous_ipa.read_bytes(), b"preserved")
            self.assertEqual(previous_zip.read_bytes(), b"preserved")

    def test_launcher_installer_is_revision_independent_and_refuses_overwrite(self):
        with tempfile.TemporaryDirectory(prefix="RecompileX home ") as temporary:
            home = Path(temporary)
            installer = Path(local_build.__file__).resolve().parents[1] / "install-local-build-launcher.sh"
            environment = os.environ.copy()
            environment["HOME"] = str(home)
            command = ["bash", str(installer)]
            first = subprocess.run(command, env=environment, capture_output=True, text=True, check=False)
            launcher = home / "recompilex-build.sh"
            self.assertEqual(first.returncode, 0, first.stderr)
            original = launcher.read_text(encoding="utf-8")
            self.assertIn("/tools/ios/build-local.sh", original)
            self.assertEqual(launcher.stat().st_mode & 0o777, 0o700)
            invocation = subprocess.run(["bash", str(launcher), "help"], env=environment, capture_output=True, text=True, check=False)
            self.assertEqual(invocation.returncode, 0, invocation.stderr)
            second = subprocess.run(command, env=environment, capture_output=True, text=True, check=False)
            self.assertNotEqual(second.returncode, 0)
            self.assertEqual(launcher.read_text(encoding="utf-8"), original)

    def test_detached_worker_keeps_lock_and_records_failure_state(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            repo = root / "repo"
            make_local_build_repo(repo)
            coordinator = local_build.LocalBuild(repo, root / "builds", root / "artifacts", root / "llvm")
            with redirect_stdout(io.StringIO()):
                self.assertEqual(coordinator.launch(False), 0)
            state_path = local_build.latest_attempt_path(coordinator.artifacts_root)
            deadline = local_build.time.monotonic() + 10
            state = local_build.read_json(state_path)
            while state.get("state") not in ("failed", "succeeded", "interrupted") and local_build.time.monotonic() < deadline:
                local_build.time.sleep(0.05)
                state = local_build.read_json(state_path)
            self.assertEqual(state["state"], "failed")
            self.assertIsInstance(state.get("failure"), str)
            self.assertTrue(state["failure"])
            while local_build.build_lock_active(repo)[0] and local_build.time.monotonic() < deadline:
                local_build.time.sleep(0.05)
            self.assertFalse(local_build.build_lock_active(repo)[0])
            self.assertIsNone(local_build.read_json(coordinator.artifacts_root / "latest-successful.json"))


if __name__ == "__main__":
    unittest.main()
