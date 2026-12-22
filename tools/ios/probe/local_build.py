import argparse
import datetime
import fcntl
import hashlib
import json
import os
import platform
import re
import shutil
import signal
import stat
import subprocess
import sys
import threading
import tempfile
import time
import uuid
from pathlib import Path


STAGES = (
    "environment",
    "repository synchronization",
    "host and Apple SDK preflight",
    "Zydis preparation",
    "LLVM cache validation",
    "pinned LLVM source preparation",
    "integrated RxProbe build",
    "artifact and provenance verification",
    "successful-build publication",
)
STATE_LIMIT = 65536
LOG_SCAN_LIMIT = 20 * 1024 * 1024
REVISION_PATTERN = re.compile(r"[0-9a-f]{40}\Z")
RUN_PATTERN = re.compile(r"[0-9]{8}T[0-9]{6}Z-[0-9a-f]{12}\Z")
BASELINE_REVISION = "1ef6d96957bd179e3a3ebc6d475b1315c4e8bcc9"
ACTIVE_BUILD_LOCK_FD = None
LOADED_ORCHESTRATION_DIGEST = hashlib.sha256(Path(__file__).read_bytes()).hexdigest()


def run_process(command, **options):
    inherited = set(options.pop("pass_fds", ()))
    if ACTIVE_BUILD_LOCK_FD is not None:
        inherited.add(ACTIVE_BUILD_LOCK_FD)
    if inherited:
        options["pass_fds"] = tuple(sorted(inherited))
    return subprocess.run(command, **options)


class BuildFailure(RuntimeError):
    pass


def default_roots(repo_root, environment):
    home = Path(environment.get("HOME", str(Path.home()))).expanduser()
    repository = Path(environment.get("RECOMPILEX_REPOSITORY", str(repo_root))).expanduser().resolve()
    builds = Path(environment.get("RECOMPILEX_BUILD_ROOT", str(home / "RecompileX-Builds"))).expanduser().resolve()
    artifacts = Path(environment.get("RECOMPILEX_ARTIFACTS_ROOT", str(home / "RecompileX-Artifacts"))).expanduser().resolve()
    llvm = Path(environment.get("RECOMPILEX_LLVM_PREFIX", str(home / "Library/Caches/recompilex/llvm-ios/prefix"))).expanduser().resolve()
    return repository, builds, artifacts, llvm


def build_environment_defaults(environment, home):
    result = dict(environment)
    cache = str(Path(home) / "Library/Caches/recompilex/llvm-ios/ccache")
    result.setdefault("CCACHE_DIR", cache)
    result.setdefault("CCACHE_MAXSIZE", "4G")
    result.setdefault("IOS_TARGET_ARCH", "arm64")
    result.setdefault("IOS_DEPLOYMENT_TARGET", "18.0")
    return result


def checked_directory(path, create=False):
    path = Path(path)
    try:
        metadata = path.lstat()
    except FileNotFoundError:
        if not create:
            return False
        if path.parent != path:
            checked_directory(path.parent, create=True)
        try:
            path.mkdir(mode=0o700)
        except FileExistsError:
            pass
        try:
            metadata = path.lstat()
        except OSError as error:
            raise BuildFailure(f"cannot validate created directory {path}: {error}") from error
    if not stat.S_ISDIR(metadata.st_mode):
        raise BuildFailure(f"expected a real directory, found a file or symbolic link: {path}")
    return True


def safe_regular_file(path, maximum=STATE_LIMIT):
    path = Path(path)
    try:
        metadata = path.lstat()
    except FileNotFoundError:
        return None
    if not stat.S_ISREG(metadata.st_mode) or metadata.st_size > maximum:
        raise BuildFailure(f"state or manifest is not a bounded regular file: {path.name}")
    return metadata


def atomic_json(path, payload):
    path = Path(path)
    checked_directory(path.parent, create=True)
    if path.is_symlink():
        raise BuildFailure(f"refusing to replace a symbolic link: {path}")
    descriptor, temporary_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    temporary = Path(temporary_name)
    try:
        data = (json.dumps(payload, indent=2, sort_keys=True) + "\n").encode("utf-8")
        with os.fdopen(descriptor, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        try:
            directory_fd = os.open(path.parent, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
            try:
                os.fsync(directory_fd)
            finally:
                os.close(directory_fd)
            durable = True
        except OSError:
            durable = False
    except BaseException:
        try:
            temporary.unlink()
        except FileNotFoundError:
            pass
        raise
    return durable


def atomic_text(path, value):
    path = Path(path)
    checked_directory(path.parent, create=True)
    if path.is_symlink():
        raise BuildFailure(f"refusing to replace a symbolic link: {path}")
    descriptor, temporary_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    temporary = Path(temporary_name)
    try:
        with os.fdopen(descriptor, "w", encoding="utf-8", newline="\n") as stream:
            stream.write(value)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
        try:
            directory_fd = os.open(path.parent, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
            try:
                os.fsync(directory_fd)
            finally:
                os.close(directory_fd)
            durable = True
        except OSError:
            durable = False
    except BaseException:
        try:
            temporary.unlink()
        except FileNotFoundError:
            pass
        raise
    return durable


def read_json(path, maximum=STATE_LIMIT):
    metadata = safe_regular_file(path, maximum)
    if metadata is None:
        return None
    try:
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as error:
        raise BuildFailure(f"cannot read {Path(path).name}: {error}") from error


def git_output(root, *arguments, check=True):
    result = run_process(["git", "-C", str(root), *arguments], capture_output=True, text=True, check=False)
    if check and result.returncode:
        detail = result.stderr.strip() or result.stdout.strip() or f"exit {result.returncode}"
        raise BuildFailure(f"git {' '.join(arguments)} failed: {detail}")
    return result


def git_common_directory(root):
    result = git_output(root, "rev-parse", "--git-common-dir")
    common = Path(result.stdout.strip())
    if not common.is_absolute():
        common = Path(root) / common
    return common.resolve()


def acquire_build_lock(root, run_id):
    common = git_common_directory(root)
    lock_path = common / "recompilex-local-build.lock"
    flags = os.O_RDWR | os.O_CREAT | getattr(os, "O_NOFOLLOW", 0)
    try:
        descriptor = os.open(lock_path, flags, 0o600)
    except OSError as error:
        raise BuildFailure(f"cannot open local build lock safely: {error}") from error
    try:
        if not stat.S_ISREG(os.fstat(descriptor).st_mode):
            raise BuildFailure("local build lock is not a regular file")
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            metadata = lock_metadata(lock_path)
            process = metadata.get("pid", "unknown") if metadata else "unknown"
            attempt = metadata.get("attemptId", "unknown") if metadata else "unknown"
            raise BuildFailure(f"another local build holds the lock (pid {process}, attempt {attempt})") from error
        write_lock_metadata(descriptor, {"pid": os.getpid(), "attemptId": run_id, "role": "launcher", "startedAt": time.time()})
        return descriptor, lock_path
    except BaseException:
        os.close(descriptor)
        raise


def write_lock_metadata(descriptor, payload):
    data = (json.dumps(payload, sort_keys=True) + "\n").encode("utf-8")
    os.ftruncate(descriptor, 0)
    os.pwrite(descriptor, data, 0)
    os.fsync(descriptor)


def lock_metadata(path):
    try:
        metadata = safe_regular_file(path, 4096)
        if metadata is None:
            return None
        return json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError, BuildFailure):
        return None


def build_lock_active(root):
    try:
        lock_path = git_common_directory(root) / "recompilex-local-build.lock"
        descriptor = os.open(lock_path, os.O_RDONLY | getattr(os, "O_NOFOLLOW", 0))
    except FileNotFoundError:
        return False, None
    except OSError as error:
        raise BuildFailure(f"cannot inspect local build lock: {error}") from error
    try:
        try:
            fcntl.flock(descriptor, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return True, lock_metadata(lock_path)
        fcntl.flock(descriptor, fcntl.LOCK_UN)
        return False, lock_metadata(lock_path)
    finally:
        os.close(descriptor)


def repository_clean(root):
    result = git_output(root, "status", "--porcelain", "--untracked-files=all", "--ignore-submodules=none")
    if result.stdout.strip():
        sample = "; ".join(result.stdout.strip().splitlines()[:5])
        raise BuildFailure(f"repository is dirty; commit or safely resolve these changes first: {sample}")


def ensure_safe_git_state(root):
    if git_output(root, "symbolic-ref", "--quiet", "--short", "HEAD", check=False).returncode:
        raise BuildFailure("repository is in detached HEAD state; check out main before building")
    branch = git_output(root, "symbolic-ref", "--quiet", "--short", "HEAD").stdout.strip()
    if branch != "main":
        raise BuildFailure(f"local build requires the main branch; current branch is {branch}")
    git_dir = git_output(root, "rev-parse", "--git-dir").stdout.strip()
    git_dir_path = Path(git_dir)
    if not git_dir_path.is_absolute():
        git_dir_path = Path(root) / git_dir_path
    for marker in ("MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "BISECT_LOG"):
        if (git_dir_path / marker).exists():
            raise BuildFailure(f"repository has an in-progress Git operation ({marker}); resolve it before building")
    for marker in ("rebase-apply", "rebase-merge"):
        if (git_dir_path / marker).exists():
            raise BuildFailure(f"repository has an in-progress Git operation ({marker}); resolve it before building")
    repository_clean(root)


def synchronize_main(root, logger=print):
    ensure_safe_git_state(root)
    remote = git_output(root, "remote", "get-url", "origin", check=False)
    if remote.returncode:
        raise BuildFailure("origin remote is not configured")
    current = git_output(root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
    logger("Fetching origin/main without rewriting local history.")
    fetched = run_process(["git", "-C", str(root), "fetch", "--no-tags", "origin", "main"], capture_output=True, text=True, check=False)
    if fetched.returncode:
        raise BuildFailure("git fetch origin main failed: " + (fetched.stderr.strip() or f"exit {fetched.returncode}"))
    remote_revision = git_output(root, "rev-parse", "--verify", "FETCH_HEAD^{commit}").stdout.strip()
    if current == remote_revision:
        logger(f"main is synchronized at {current}")
        return current
    is_ancestor = git_output(root, "merge-base", "--is-ancestor", current, remote_revision, check=False)
    if is_ancestor.returncode != 0:
        raise BuildFailure(f"local main {current} is not an ancestor of origin/main {remote_revision}; refusing divergent or unpublished local history")
    merged = run_process(["git", "-C", str(root), "merge", "--ff-only", remote_revision], capture_output=True, text=True, check=False)
    if merged.returncode:
        raise BuildFailure("fast-forward synchronization failed without changing local history: " + (merged.stderr.strip() or merged.stdout.strip()))
    ensure_safe_git_state(root)
    synchronized = git_output(root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
    if synchronized != remote_revision:
        raise BuildFailure("fast-forward finished at an unexpected revision")
    logger(f"fast-forwarded main from {current} to {synchronized}")
    return synchronized


def llvm_identity(root, xcode_output, script_path=None, deployment_target="18.0"):
    script = Path(script_path or Path(root) / "tools/ios/build-llvm-ios.sh")
    revision_line = git_output(root, "ls-tree", "HEAD", "3rdparty/llvm-project").stdout.strip()
    fields = revision_line.split()
    if len(fields) != 4 or fields[0] != "160000" or fields[1] != "commit":
        raise BuildFailure("3rdparty/llvm-project does not have the expected pinned Gitlink in main")
    revision = fields[2]
    script_digest = hashlib.sha256(script.read_bytes()).hexdigest()
    xcode_identity = xcode_output.replace("\n", " ")
    identity_input = f"{revision}\n{script_digest}\n{xcode_identity}\n{deployment_target}\n".encode("utf-8")
    key = hashlib.sha256(identity_input).hexdigest()
    return {"key": key, "revision": revision, "xcode": xcode_identity, "deploymentTarget": deployment_target}


def validate_llvm_prefix(root, prefix, xcode_output, capture=None):
    identity = llvm_identity(root, xcode_output)
    manifest_path = Path(prefix) / "manifest.json"
    try:
        metadata = safe_regular_file(manifest_path, 1024 * 1024)
        if metadata is None:
            return False, "manifest.json is missing", identity
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    except (OSError, ValueError, BuildFailure) as error:
        return False, f"manifest.json is unreadable: {error}", identity
    if not isinstance(manifest, dict):
        return False, "manifest.json is not an object", identity
    for key, expected in identity.items():
        if manifest.get(key) != expected:
            return False, f"LLVM cache {key} does not match the current pinned identity", identity
    library_dir = Path(prefix) / "lib"
    include_dir = Path(prefix) / "include"
    if not include_dir.is_dir() or include_dir.is_symlink() or not library_dir.is_dir() or library_dir.is_symlink():
        return False, "LLVM include or lib directory is missing or unsafe", identity
    archives = sorted(library_dir.glob("*.a"))
    if not archives or len(archives) != manifest.get("archives"):
        return False, f"LLVM archive inventory differs from the manifest ({len(archives)} found)", identity
    for archive in archives:
        try:
            archive_stat = archive.lstat()
        except OSError as error:
            return False, f"cannot inspect LLVM archive {archive.name}: {error}", identity
        if not stat.S_ISREG(archive_stat.st_mode):
            return False, f"LLVM archive is not a regular file: {archive.name}", identity
        runner = capture or run_process
        result = runner(["xcrun", "lipo", "-info", str(archive)], capture_output=True, text=True, check=False)
        output = result.stdout + result.stderr
        architecture_found = bool(re.search(r"\bis architecture:\s*arm64(?:\s|$)", output) or
                                  re.search(r"\bare:[^\n]*\barm64\b", output))
        if result.returncode or not architecture_found:
            return False, f"LLVM archive is not verified as ARM64: {archive.name}", identity
    return True, f"matching manifest and {len(archives)} ARM64 static archives", identity


def new_state(run_id, build_root, artifacts_root, log_path, allow_llvm_rebuild):
    now = time.time()
    return {
        "schema": 1,
        "attemptId": run_id,
        "state": "queued",
        "stage": "waiting for worker",
        "completedStages": [],
        "pendingStages": list(STAGES),
        "pid": None,
        "startedAt": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
        "startedAtEpoch": now,
        "finishedAt": None,
        "elapsedSeconds": None,
        "exitStatus": None,
        "sourceRevision": None,
        "allowLLVMRebuild": bool(allow_llvm_rebuild),
        "llvmCache": "not checked",
        "buildRoot": str(build_root),
        "artifactRoot": str(artifacts_root),
        "logPath": str(log_path),
        "buildDirectory": None,
        "artifactDirectory": None,
        "ipa": None,
        "liveContainerZip": None,
        "manifest": None,
        "app": None,
        "appProvenance": None,
        "recoveryArchive": None,
        "failure": None,
    }


def update_state(path, **changes):
    state = read_json(path)
    if not isinstance(state, dict):
        raise BuildFailure("attempt state is missing or malformed")
    state.update(changes)
    atomic_json(path, state)
    return state


def update_stage(path, stage, completed=False, **changes):
    state = read_json(path)
    if not isinstance(state, dict):
        raise BuildFailure("attempt state is missing or malformed")
    if completed:
        completed_stages = list(state.get("completedStages", []))
        if stage not in completed_stages:
            completed_stages.append(stage)
        state["completedStages"] = completed_stages
    state["stage"] = stage
    state["pendingStages"] = [item for item in STAGES if item not in state["completedStages"] and item != stage]
    state.update(changes)
    atomic_json(path, state)
    return state


def write_success_pointer(artifacts_root, run_id, revision):
    if not RUN_PATTERN.fullmatch(run_id) or not REVISION_PATTERN.fullmatch(revision):
        raise BuildFailure("cannot publish a malformed successful-build identifier")
    return atomic_json(Path(artifacts_root) / "latest-successful.json", {"schema": 1, "attemptId": run_id, "sourceRevision": revision})


def latest_attempt_path(artifacts_root):
    pointer_path = Path(artifacts_root) / "latest-attempt.json"
    pointer = read_json(pointer_path)
    if pointer is None:
        return None
    run_id = pointer.get("attemptId") if isinstance(pointer, dict) else None
    if not isinstance(run_id, str) or not RUN_PATTERN.fullmatch(run_id):
        raise BuildFailure("latest attempt pointer is malformed")
    return Path(artifacts_root) / "attempts" / run_id / "state.json"


def latest_success_path(artifacts_root):
    pointer_path = Path(artifacts_root) / "latest-successful.json"
    pointer = read_json(pointer_path)
    if pointer is None:
        return None
    run_id = pointer.get("attemptId") if isinstance(pointer, dict) else None
    revision = pointer.get("sourceRevision") if isinstance(pointer, dict) else None
    if not isinstance(run_id, str) or not RUN_PATTERN.fullmatch(run_id) or not isinstance(revision, str) or not REVISION_PATTERN.fullmatch(revision):
        raise BuildFailure("latest successful-build pointer is malformed")
    state_path = Path(artifacts_root) / "attempts" / run_id / "state.json"
    state = read_json(state_path)
    if not isinstance(state, dict) or state.get("sourceRevision") != revision or state.get("state") not in ("succeeded", "verified", "published"):
        raise BuildFailure("latest successful-build pointer does not identify a completed verified attempt")
    return state_path


def verify_artifacts(root, state, temporary_directory=None):
    required = ("app", "ipa", "liveContainerZip", "manifest", "appProvenance", "sourceRevision")
    if any(not state.get(key) for key in required):
        raise BuildFailure("successful attempt lacks application, archive, manifest or source provenance paths")
    app = Path(state["app"])
    ipa = Path(state["ipa"])
    wrapper = Path(state["liveContainerZip"])
    manifest_path = Path(state["manifest"])
    provenance_path = Path(state["appProvenance"])
    if not REVISION_PATTERN.fullmatch(state["sourceRevision"]):
        raise BuildFailure("attempt source revision is malformed")
    for path in (ipa, wrapper, manifest_path, provenance_path):
        metadata = safe_regular_file(path, 1024 * 1024 * 1024)
        if metadata is None:
            raise BuildFailure(f"verified artifact is missing: {path}")
    manifest = read_json(manifest_path, 64 * 1024 * 1024)
    if not isinstance(manifest, dict) or manifest.get("sourceRevision") != state["sourceRevision"]:
        raise BuildFailure("artifact manifest source revision differs from the attempt")
    toolchain = manifest.get("toolchain")
    if not isinstance(toolchain, dict):
        raise BuildFailure("artifact manifest has no toolchain provenance")
    with tempfile.TemporaryDirectory(prefix="recompilex-verify-") as temporary:
        generated = Path(temporary) / "verification-manifest.json"
        command = [sys.executable, str(Path(root) / "tools/ios/probe/verify_artifacts.py"),
                   "--app", str(app), "--ipa", str(ipa), "--zip", str(wrapper),
                   "--source-revision", state["sourceRevision"], "--xcode-version", toolchain.get("xcode", ""),
                   "--xcode-build", toolchain.get("xcodeBuild", ""), "--sdk-version", toolchain.get("sdk", ""),
                   "--output", str(generated)]
        result = run_process(command, capture_output=True, text=True, check=False)
        if result.returncode:
            raise BuildFailure("artifact verifier rejected the saved application or archives: " +
                               (result.stderr.strip() or result.stdout.strip() or f"exit {result.returncode}"))
        try:
            regenerated = json.loads(generated.read_text(encoding="utf-8"))
        except (OSError, ValueError) as error:
            raise BuildFailure(f"artifact verifier did not produce a readable verification manifest: {error}") from error
    if regenerated != manifest:
        raise BuildFailure("saved artifact manifest differs from a fresh full verification")
    provenance = run_process([sys.executable, str(Path(root) / "tools/ios/probe/app_provenance.py"),
                              "--verify", "--app", str(app), "--metadata", str(provenance_path)],
                             capture_output=True, text=True, check=False)
    if provenance.returncode:
        raise BuildFailure("compiled-app provenance rejected the saved application: " +
                           (provenance.stderr.strip() or provenance.stdout.strip() or f"exit {provenance.returncode}"))
    return manifest


def cache_action(valid, allow_rebuild, reason):
    if valid:
        return "reuse"
    if allow_rebuild:
        return "rebuild"
    raise BuildFailure(f"LLVM cache is incompatible: {reason}; no LLVM rebuild was started. Review the cache and rerun explicitly with --allow-llvm-rebuild if a rebuild is intended.")


def orchestration_changed_on_disk(root, loaded_digest=LOADED_ORCHESTRATION_DIGEST):
    path = Path(root) / "tools/ios/probe/local_build.py"
    metadata = path.lstat()
    if not stat.S_ISREG(metadata.st_mode):
        raise BuildFailure("synchronized local build orchestration is missing or unsafe")
    return hashlib.sha256(path.read_bytes()).hexdigest() != loaded_digest


def discover_baseline(build):
    revision = BASELINE_REVISION
    suffix = revision[:10]
    artifact_directory = build.artifacts_root / suffix
    build_directory = build.builds_root / f"host-{suffix}" / "rxprobe-preflight" / "integrated-build"
    try:
        artifact_metadata = artifact_directory.lstat()
        build_metadata = build_directory.lstat()
    except FileNotFoundError:
        return []
    if not stat.S_ISDIR(artifact_metadata.st_mode) or not stat.S_ISDIR(build_metadata.st_mode):
        raise BuildFailure("historical baseline directories must be real directories, not symbolic links")
    manifests = sorted(artifact_directory.glob("*-manifest.json"))
    candidates = []
    for manifest in manifests:
        if safe_regular_file(manifest, 64 * 1024 * 1024) is None:
            continue
        ipa = manifest.with_name(manifest.name[:-len("-manifest.json")] + ".ipa")
        wrapper = ipa.with_suffix(".zip")
        candidates.append({
            "sourceRevision": revision,
            "manifest": str(manifest),
            "ipa": str(ipa),
            "liveContainerZip": str(wrapper),
            "app": str(build_directory / "Release-iphoneos/RxProbe.app"),
            "appProvenance": str(build_directory / "rxprobe-app-provenance.json"),
            "recoveryArchive": str(build_directory / "RxProbe-compiled-recovery-not-installable.tar.gz"),
        })
    return candidates


def register_verified_baseline(build):
    revision = BASELINE_REVISION
    suffix = revision[:10]
    previous = get_latest_success(build.artifacts_root)
    if previous:
        if previous.get("sourceRevision") != revision:
            raise BuildFailure("a different verified build is already the latest success; baseline registration will not replace it")
        verify_artifacts(build.root, previous)
        return previous
    candidates = discover_baseline(build)
    failures = []
    for candidate in candidates:
        try:
            verify_artifacts(build.root, candidate)
        except (BuildFailure, OSError) as error:
            failures.append(str(error))
            continue
        run_id = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + uuid.uuid4().hex[:12]
        attempt = build.artifacts_root / "attempts" / run_id
        checked_directory(attempt.parent, create=True)
        attempt.mkdir(mode=0o700)
        state = new_state(run_id, build.builds_root, build.artifacts_root,
                          attempt / "baseline-verification.log", False)
        state.update(candidate)
        state.update({
            "state": "verified",
            "stage": "historical baseline verification",
            "completedStages": ["historical artifact, app provenance and source verification"],
            "pendingStages": [],
            "exitStatus": 0,
            "verifiedAt": datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
            "registeredFromBaseline": True,
        })
        atomic_json(attempt / "state.json", state)
        atomic_text(state["logPath"], f"Verified and registered preserved baseline {BASELINE_REVISION}.\n")
        atomic_json(build.artifacts_root / "latest-attempt.json", {"schema": 1, "attemptId": run_id})
        try:
            durable = write_success_pointer(build.artifacts_root, run_id, revision)
        except BaseException:
            update_state(attempt / "state.json", state="verified", publicationStatus="failed; prior success pointer preserved")
            raise
        update_state(attempt / "state.json", state="published",
                     publicationDurability="durable" if durable else "uncertain; pointer rename succeeded but directory synchronization was unavailable")
        return state
    detail = "; ".join(failures) if failures else "no manifest candidates were found"
    raise BuildFailure(f"historical baseline was left untouched and not registered; expected revision {revision}, artifact directory {build.artifacts_root / suffix}, and app {build.builds_root / f'host-{suffix}' / 'rxprobe-preflight' / 'integrated-build'}; {detail}")


def effective_success_state(state, pointer):
    if (isinstance(state, dict) and isinstance(pointer, dict) and
            state.get("attemptId") == pointer.get("attemptId") and
            state.get("sourceRevision") == pointer.get("sourceRevision") and
            state.get("state") in ("succeeded", "verified", "published")):
        return "published"
    if isinstance(state, dict) and state.get("state") in ("succeeded", "published"):
        return "inconsistent: published state is not named by latest-successful pointer"
    if isinstance(state, dict) and state.get("state") == "running" and not pointer:
        return "running"
    return state.get("state", "unknown") if isinstance(state, dict) else "unknown"


def success_pointer_matches(artifacts_root, run_id, revision):
    try:
        pointer = read_json(Path(artifacts_root) / "latest-successful.json")
    except BuildFailure:
        return False
    return isinstance(pointer, dict) and pointer.get("attemptId") == run_id and pointer.get("sourceRevision") == revision


def effective_attempt_state(state, lock_is_held):
    current = state.get("state", "unknown") if isinstance(state, dict) else "unknown"
    if current in ("queued", "running") and not lock_is_held:
        return "interrupted"
    return current


def report_duration(state):
    end = state.get("finishedAtEpoch") or time.time()
    start = state.get("startedAtEpoch")
    if not isinstance(start, (int, float)):
        return "unknown"
    seconds = max(0, int(end - start))
    return f"{seconds // 3600:02d}:{(seconds // 60) % 60:02d}:{seconds % 60:02d}"


def write_log_line(log_path, message):
    line = f"[{datetime.datetime.now(datetime.timezone.utc).isoformat(timespec='seconds')}] {message}\n"
    path = Path(log_path)
    with path.open("a", encoding="utf-8") as stream:
        stream.write(line)
        stream.flush()


def run_logged(command, cwd, log_path, env=None):
    write_log_line(log_path, "COMMAND " + " ".join(str(item) for item in command))
    with Path(log_path).open("ab") as log:
        result = run_process(command, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT, check=False)
    if result.returncode:
        raise BuildFailure(f"stage command exited with status {result.returncode}: {command[0]}")


def xcode_details():
    try:
        result = run_process(["xcodebuild", "-version"], capture_output=True, text=True, check=False)
        if result.returncode:
            raise BuildFailure("xcodebuild -version failed: " + result.stderr.strip())
        lines = result.stdout.splitlines()
        version_match = re.fullmatch(r"Xcode\s+([0-9]+(?:\.[0-9]+){1,2})", lines[0].strip()) if lines else None
        build_match = re.fullmatch(r"Build version\s+([0-9A-Za-z.-]+)", lines[1].strip()) if len(lines) > 1 else None
        if not version_match or not build_match:
            raise BuildFailure("xcodebuild -version returned an unrecognized version/build format")
        sdk_result = run_process(["xcrun", "--sdk", "iphoneos", "--show-sdk-version"], capture_output=True, text=True, check=False)
        if sdk_result.returncode or not re.fullmatch(r"\d+(?:\.\d+){1,2}\s*", sdk_result.stdout):
            raise BuildFailure("xcrun could not report a valid iPhoneOS SDK version")
        return result.stdout, version_match.group(1), build_match.group(1), sdk_result.stdout.strip()
    except OSError as error:
        raise BuildFailure(f"Apple build tools are unavailable: {error}") from error


def require_build_environment(root):
    if platform.system() != "Darwin":
        raise BuildFailure("integrated RxProbe builds require macOS, Xcode and the iPhoneOS SDK; run this command on the Mac mini")
    if os.environ.get("IOS_TARGET_ARCH", "arm64") != "arm64" or os.environ.get("IOS_DEPLOYMENT_TARGET", "18.0") != "18.0":
        raise BuildFailure("the integrated local build requires IOS_TARGET_ARCH=arm64 and IOS_DEPLOYMENT_TARGET=18.0")
    required = ("bash", "cmake", "python3", "git", "xcodebuild", "xcode-select", "xcrun",
                "zip", "unzip", "ditto", "rsync", "shasum")
    missing = [tool for tool in required if shutil.which(tool) is None]
    if missing:
        raise BuildFailure("missing local build tools: " + ", ".join(missing))
    developer = run_process(["xcode-select", "-p"], capture_output=True, text=True, check=False)
    if developer.returncode or not (Path(developer.stdout.strip()) / "Platforms/iPhoneOS.platform").is_dir():
        raise BuildFailure("selected Xcode does not provide the iPhoneOS platform")
    details = xcode_details()
    available = shutil.disk_usage(root).free
    print(f"Xcode {details[1]} ({details[2]}), iPhoneOS SDK {details[3]}")
    print(f"Available repository-volume space: {available / (1024 ** 3):.1f} GiB")
    return details


def make_revision_paths(revision, run_id, builds_root, artifacts_root):
    if not REVISION_PATTERN.fullmatch(revision):
        raise BuildFailure("synchronized source revision is malformed")
    build_directory = Path(builds_root) / revision / run_id
    artifact_directory = Path(artifacts_root) / "artifacts" / revision / run_id
    for directory in (build_directory.parent, artifact_directory.parent, build_directory, artifact_directory):
        if not checked_directory(directory, create=True):
            raise BuildFailure(f"could not create revision-specific output directory: {directory}")
    return build_directory, artifact_directory


def preserve_log_path(old_path, artifacts_root, revision, run_id):
    old_path = Path(old_path)
    final_dir = Path(artifacts_root) / "logs" / revision
    checked_directory(final_dir, create=True)
    new_path = final_dir / f"{run_id}.log"
    if new_path.exists() or new_path.is_symlink():
        raise BuildFailure("revision-specific log already exists; refusing to overwrite it")
    os.link(old_path, new_path)
    old_path.unlink()
    return new_path


def get_latest_success(artifacts_root):
    state_path = latest_success_path(artifacts_root)
    return read_json(state_path) if state_path else None


class LocalBuild:
    def __init__(self, root, builds_root, artifacts_root, llvm_prefix):
        self.root = Path(root).resolve()
        self.builds_root = Path(builds_root).resolve()
        self.artifacts_root = Path(artifacts_root).resolve()
        self.llvm_prefix = Path(llvm_prefix).resolve()

    def create_attempt(self, run_id, allow_llvm_rebuild):
        attempts = self.artifacts_root / "attempts"
        checked_directory(attempts, create=True)
        attempt = attempts / run_id
        attempt.mkdir(mode=0o700)
        pending_log_dir = self.artifacts_root / "logs"
        checked_directory(pending_log_dir, create=True)
        pending_log = pending_log_dir / f"pending-{run_id}.log"
        descriptor = os.open(pending_log, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0), 0o600)
        os.close(descriptor)
        state_path = attempt / "state.json"
        atomic_json(state_path, new_state(run_id, self.builds_root, self.artifacts_root, pending_log, allow_llvm_rebuild))
        atomic_json(self.artifacts_root / "latest-attempt.json", {"schema": 1, "attemptId": run_id})
        return attempt, state_path, pending_log

    def launch(self, allow_llvm_rebuild):
        run_id = datetime.datetime.now(datetime.timezone.utc).strftime("%Y%m%dT%H%M%SZ") + "-" + uuid.uuid4().hex[:12]
        lock_fd, lock_path = acquire_build_lock(self.root, run_id)
        try:
            for path in (self.builds_root, self.artifacts_root):
                checked_directory(path, create=True)
            attempt, state_path, pending_log = self.create_attempt(run_id, allow_llvm_rebuild)
            ready = attempt / "worker-ready"
            go = attempt / "worker-go"
            command = [sys.executable, str(Path(__file__).resolve()), "--root", str(self.root),
                       "--build-root", str(self.builds_root), "--artifacts-root", str(self.artifacts_root),
                       "--llvm-prefix", str(self.llvm_prefix), "--worker", run_id,
                       "--lock-fd", str(lock_fd), "--ready", str(ready), "--go", str(go)]
            if platform.system() == "Darwin":
                command = ["/usr/bin/caffeinate", "-dimsu", *command]
                command = ["/usr/bin/nohup", *command]
            elif shutil.which("nohup"):
                command = [shutil.which("nohup"), *command]
            try:
                with pending_log.open("ab", buffering=0) as log:
                    process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                                               close_fds=True, pass_fds=(lock_fd,), start_new_session=True)
            except OSError as error:
                update_state(state_path, state="failed", stage="background launch", failure=f"cannot detach worker: {error}",
                             exitStatus=1, finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                             finishedAtEpoch=time.time())
                raise BuildFailure(f"cannot detach local build worker: {error}") from error
            deadline = time.monotonic() + 10
            while not ready.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            if not ready.is_file() or ready.is_symlink():
                if process.poll() is None:
                    try:
                        os.killpg(process.pid, signal.SIGTERM)
                    except OSError:
                        process.terminate()
                update_state(state_path, state="failed", stage="background launch", failure="worker did not establish its inherited build lock",
                             exitStatus=1, finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                             finishedAtEpoch=time.time())
                raise BuildFailure("background worker did not establish its lock; see the retained attempt log")
            update_state(state_path, state="running", stage="repository synchronization", pid=process.pid,
                         processGroupId=process.pid)
            descriptor = os.open(go, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0), 0o600)
            os.close(descriptor)
            print(f"Build started in background: attempt {run_id}")
            print(f"PID/process group: {process.pid}")
            print(f"Source synchronization is the next stage; use: bash \"$HOME/recompilex-build.sh\" status")
            threading.Thread(target=process.wait, daemon=True).start()
            return 0
        finally:
            os.close(lock_fd)

    def worker(self, run_id, lock_fd, ready, go, synchronized_revision=None):
        global ACTIVE_BUILD_LOCK_FD
        if not RUN_PATTERN.fullmatch(run_id):
            raise BuildFailure("worker received a malformed attempt ID")
        attempt = self.artifacts_root / "attempts" / run_id
        state_path = attempt / "state.json"
        if not attempt.is_dir() or attempt.is_symlink():
            raise BuildFailure("worker attempt directory is missing or unsafe")
        lock_stat = os.fstat(lock_fd)
        if not stat.S_ISREG(lock_stat.st_mode):
            raise BuildFailure("worker did not inherit the regular build lock")
        try:
            fcntl.flock(lock_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            raise BuildFailure(f"worker could not retain the exclusive build lock: {error}") from error
        ACTIVE_BUILD_LOCK_FD = lock_fd
        write_lock_metadata(lock_fd, {"pid": os.getpid(), "attemptId": run_id, "role": "worker", "startedAt": time.time()})
        if synchronized_revision is not None:
            if not REVISION_PATTERN.fullmatch(synchronized_revision):
                raise BuildFailure("worker received a malformed synchronized revision")
            ensure_safe_git_state(self.root)
            current = git_output(self.root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
            if current != synchronized_revision or orchestration_changed_on_disk(self.root):
                raise BuildFailure("revision-bound worker handoff does not match the clean synchronized checkout")
            return self.run_pipeline(run_id, state_path, synchronized_revision)
        descriptor = os.open(ready, os.O_WRONLY | os.O_CREAT | os.O_EXCL | getattr(os, "O_NOFOLLOW", 0), 0o600)
        os.close(descriptor)
        deadline = time.monotonic() + 15
        while not go.exists() and time.monotonic() < deadline:
            time.sleep(0.05)
        if not go.is_file() or go.is_symlink():
            update_state(state_path, state="interrupted", stage="background launch", failure="launcher did not complete the worker handoff",
                         exitStatus=None, finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                         finishedAtEpoch=time.time())
            return 1
        ready.unlink()
        go.unlink()
        return self.run_pipeline(run_id, state_path)

    def handoff_synchronized_revision(self, run_id, lock_fd, revision, loaded_digest=LOADED_ORCHESTRATION_DIGEST):
        if not orchestration_changed_on_disk(self.root, loaded_digest):
            return False
        state_path = self.artifacts_root / "attempts" / run_id / "state.json"
        state = read_json(state_path)
        if not isinstance(state, dict) or state.get("attemptId") != run_id:
            raise BuildFailure("cannot hand the synchronized build to new orchestration code: attempt identity is missing")
        log_path = Path(state["logPath"])
        write_log_line(log_path, "Synchronized source updated local build orchestration; replacing this worker in place with the revision-matched implementation.")
        command = [sys.executable, str(Path(__file__).resolve()), "--root", str(self.root),
                   "--build-root", str(self.builds_root), "--artifacts-root", str(self.artifacts_root),
                   "--llvm-prefix", str(self.llvm_prefix), "--worker", run_id,
                   "--lock-fd", str(lock_fd), "--synced-revision", revision]
        os.execv(sys.executable, command)
        return True

    def run_pipeline(self, run_id, state_path, synchronized_revision=None):
        state = read_json(state_path)
        log_path = Path(state["logPath"])
        try:
            update_state(state_path, state="running", pid=os.getpid())
            update_stage(state_path, STAGES[0])
            toolchain = require_build_environment(self.root)
            update_stage(state_path, STAGES[0], completed=True, xcode=toolchain[1], xcodeBuild=toolchain[2], sdk=toolchain[3])
            update_stage(state_path, STAGES[1])
            if synchronized_revision is None:
                revision = synchronize_main(self.root, lambda message: write_log_line(log_path, message))
                if ACTIVE_BUILD_LOCK_FD is not None:
                    self.handoff_synchronized_revision(run_id, ACTIVE_BUILD_LOCK_FD, revision)
            else:
                ensure_safe_git_state(self.root)
                revision = git_output(self.root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
                if revision != synchronized_revision:
                    raise BuildFailure("synchronized source changed during orchestration handoff")
            build_directory, artifact_directory = make_revision_paths(revision, run_id, self.builds_root, self.artifacts_root)
            revision_log = preserve_log_path(log_path, self.artifacts_root, revision, run_id)
            log_path = revision_log
            update_state(state_path, sourceRevision=revision, buildDirectory=str(build_directory), artifactDirectory=str(artifact_directory),
                         logPath=str(log_path))
            for label, directory in (("build", build_directory), ("artifact", artifact_directory)):
                available = shutil.disk_usage(directory).free
                write_log_line(log_path, f"Available {label}-volume space: {available / (1024 ** 3):.1f} GiB")
            update_stage(state_path, STAGES[1], completed=True)
            previous = get_latest_success(self.artifacts_root)
            if previous and previous.get("sourceRevision") == revision:
                write_log_line(log_path, "A verified build of this exact source revision already exists; verifying it for reuse.")
                try:
                    verify_artifacts(self.root, previous)
                except BuildFailure as error:
                    write_log_line(log_path, f"Existing successful artifact verification failed; a new attempt will be built: {error}")
                else:
                    update_state(state_path, state="reused", stage="existing artifact reuse",
                                 completedStages=list(STAGES[:2]) + ["existing artifact verification"], pendingStages=[],
                                 sourceRevision=revision, reusedAttempt=previous["attemptId"],
                                 ipa=previous["ipa"], liveContainerZip=previous["liveContainerZip"], manifest=previous["manifest"],
                                 app=previous["app"], appProvenance=previous["appProvenance"],
                                 recoveryArchive=previous.get("recoveryArchive"), llvmCache="not needed; prior verified build reused",
                                 exitStatus=0, finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                                 finishedAtEpoch=time.time())
                    write_log_line(log_path, "Reused previously verified artifacts without invoking Xcode.")
                    return 0
            update_stage(state_path, STAGES[2])
            preflight_dir = build_directory / "host-preflight"
            stamp = build_directory / "host-preflight-stamp.json"
            command = ["bash", str(self.root / "tools/ios/preflight-rxprobe.sh"), "--stamp", str(stamp),
                       "--build-dir", str(preflight_dir)]
            run_logged(command, self.root, log_path)
            if not stamp.is_file() or stamp.is_symlink():
                raise BuildFailure("host preflight returned success without a regular revision-bound stamp")
            update_stage(state_path, STAGES[2], completed=True, preflightStamp=str(stamp))
            update_stage(state_path, STAGES[3])
            run_logged(["git", "-C", str(self.root), "submodule", "update", "--init", "--recursive", "--depth", "1", "3rdparty/zydis"],
                       self.root, log_path)
            update_stage(state_path, STAGES[3], completed=True)
            update_stage(state_path, STAGES[4])
            xcode_output = toolchain[0]
            valid_cache, cache_reason, identity = validate_llvm_prefix(self.root, self.llvm_prefix, xcode_output)
            update_state(state_path, llvmCache=("reused: " if valid_cache else "incompatible: ") + cache_reason,
                         llvmKey=identity["key"], llvmRevision=identity["revision"])
            action = cache_action(valid_cache, state.get("allowLLVMRebuild", False), cache_reason)
            update_stage(state_path, STAGES[4], completed=True)
            update_stage(state_path, STAGES[5])
            run_logged(["bash", str(self.root / "tools/ios/fetch-llvm-source.sh")], self.root, log_path)
            update_stage(state_path, STAGES[5], completed=True)
            if action == "rebuild":
                if shutil.which("ninja") is None:
                    raise BuildFailure("LLVM cache rebuild was authorized but Ninja is missing; install Ninja and retry with --allow-llvm-rebuild")
                llvm_work = self.builds_root / "llvm-work" / revision / run_id
                checked_directory(llvm_work.parent, create=True)
                if llvm_work.exists() or llvm_work.is_symlink():
                    raise BuildFailure("revision-specific LLVM work directory already exists; refusing to reuse it")
                llvm_environment = os.environ.copy()
                llvm_environment["RX_LLVM_IOS_WORK"] = str(llvm_work)
                llvm_environment.setdefault("CCACHE_DIR", str(Path.home() / "Library/Caches/recompilex/llvm-ios/ccache"))
                llvm_environment.setdefault("CCACHE_MAXSIZE", "4G")
                llvm_environment.setdefault("IOS_BUILD_JOBS", "4")
                update_stage(state_path, "explicitly authorized LLVM rebuild", llvmRebuild="authorized by --allow-llvm-rebuild")
                run_logged(["bash", str(self.root / "tools/ios/build-llvm-ios.sh"), str(self.llvm_prefix)],
                           self.root, log_path, llvm_environment)
                valid_cache, cache_reason, identity = validate_llvm_prefix(self.root, self.llvm_prefix, xcode_output)
                if not valid_cache:
                    raise BuildFailure("rebuilt LLVM prefix failed its full cache and ARM64 archive checks: " + cache_reason)
                update_state(state_path, llvmCache="rebuilt and verified: " + cache_reason, llvmKey=identity["key"])
            update_stage(state_path, STAGES[6])
            ensure_safe_git_state(self.root)
            if git_output(self.root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip() != revision:
                raise BuildFailure("source revision changed after synchronization; refusing to compile mixed revisions")
            ipa_path = artifact_directory / f"RxProbe-{revision}-{run_id}-unsigned.ipa"
            zip_path = ipa_path.with_suffix(".zip")
            manifest_path = Path(str(ipa_path.with_suffix("")) + "-manifest.json")
            build_dir = build_directory / "integrated"
            environment = os.environ.copy()
            environment["RXPROBE_HOST_PREFLIGHT_STAMP"] = str(stamp)
            environment["RX_LLVM_IOS_PREFIX"] = str(self.llvm_prefix)
            environment["RXPROBE_BUILD_DIR"] = str(build_dir)
            environment.setdefault("CCACHE_DIR", str(Path.home() / "Library/Caches/recompilex/llvm-ios/ccache"))
            run_logged(["bash", str(self.root / "tools/ios/build-rx-probe.sh"), str(ipa_path)], self.root, log_path, environment)
            app = build_dir / "Release-iphoneos/RxProbe.app"
            provenance = build_dir / "rxprobe-app-provenance.json"
            update_state(state_path, ipa=str(ipa_path), liveContainerZip=str(zip_path), manifest=str(manifest_path),
                         app=str(app), appProvenance=str(provenance),
                         recoveryArchive=str(build_dir / "RxProbe-compiled-recovery-not-installable.tar.gz"))
            update_stage(state_path, STAGES[6], completed=True)
            update_stage(state_path, STAGES[7])
            final_revision = git_output(self.root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
            ensure_safe_git_state(self.root)
            if final_revision != revision:
                raise BuildFailure("repository revision changed during the integrated build")
            staged = read_json(state_path)
            verify_artifacts(self.root, staged)
            update_stage(state_path, STAGES[7], completed=True, verifiedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"))
            update_stage(state_path, STAGES[8])
            finished = time.time()
            update_state(state_path, state="verified", stage=STAGES[8], completedStages=list(STAGES[:8]), pendingStages=[STAGES[8]],
                         verifiedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                         exitStatus=None, finishedAtEpoch=finished,
                         elapsedSeconds=max(0, int(finished - state["startedAtEpoch"])))
            try:
                pointer_durable = write_success_pointer(self.artifacts_root, run_id, revision)
            except BaseException as error:
                update_state(state_path, state="verified", publicationStatus="failed; prior success pointer preserved",
                             failure=f"artifacts verified but latest-successful pointer was not published: {error}", exitStatus=1)
                write_log_line(log_path, f"VERIFIED but not published; previous successful-build pointer is preserved: {error}")
                raise BuildFailure(f"artifacts passed verification but latest-successful publication failed: {error}") from error
            finished = time.time()
            try:
                update_state(state_path, state="published", stage="complete", completedStages=list(STAGES), pendingStages=[],
                             publicationStatus="published", publicationDurability="durable" if pointer_durable else "uncertain",
                             exitStatus=0, finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                             finishedAtEpoch=finished, elapsedSeconds=max(0, int(finished - state["startedAtEpoch"])))
            except BaseException as error:
                write_log_line(log_path, f"WARNING success pointer is published; state record update failed: {error}")
            if not pointer_durable:
                write_log_line(log_path, "WARNING latest-successful pointer rename succeeded, but directory synchronization was unavailable.")
            write_log_line(log_path, "All app, IPA, LiveContainer ZIP, source provenance and manifest checks passed.")
            print("Verified local RxProbe build")
            print(f"Source: {revision}")
            print(f"IPA: {ipa_path}")
            print(f"LiveContainer ZIP: {zip_path}")
            print(f"Manifest: {manifest_path}")
            return 0
        except BaseException as error:
            failure = f"{type(error).__name__}: {error}"
            try:
                write_log_line(log_path, "FAILED " + failure)
                old = read_json(state_path) or {}
                if old.get("state") == "published" or old.get("publicationStatus") == "published" or success_pointer_matches(self.artifacts_root, run_id, old.get("sourceRevision")):
                    if old.get("state") != "published":
                        try:
                            update_state(state_path, state="published", publicationStatus="published", exitStatus=0,
                                         finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                                         finishedAtEpoch=time.time())
                        except BaseException:
                            pass
                    print("Local RxProbe artifacts are published; a later status write failed: " + failure, file=sys.stderr)
                    return 0
                if old.get("state") == "verified" and old.get("publicationStatus", "") == "failed; prior success pointer preserved":
                    return 1
                now = time.time()
                update_state(state_path, state="failed", stage=old.get("stage", "unknown"), failure=failure,
                             exitStatus=1, finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                             finishedAtEpoch=now, elapsedSeconds=max(0, int(now - old.get("startedAtEpoch", now))))
            except BaseException:
                pass
            print("Local RxProbe build failed: " + failure, file=sys.stderr)
            print(f"Log: {log_path}", file=sys.stderr)
            return 1


def current_attempt_state(artifacts_root):
    path = latest_attempt_path(artifacts_root)
    if path is None:
        return None
    return read_json(path)


def command_status(build):
    state = current_attempt_state(build.artifacts_root)
    active, owner = build_lock_active(build.root)
    pointer = read_json(build.artifacts_root / "latest-successful.json") if build.artifacts_root.exists() else None
    if state is None:
        print("No local build attempt has been recorded.")
    else:
        effective = effective_success_state(state, pointer) if pointer else effective_attempt_state(state, active)
        if effective == "running":
            effective = effective_attempt_state(state, active)
        print(f"State: {effective}")
        print(f"Revision: {state.get('sourceRevision') or 'pending synchronization'}")
        print(f"Stage: {state.get('stage', 'unknown')}")
        print("Completed: " + (", ".join(state.get("completedStages", [])) or "none"))
        print("Pending: " + (", ".join(state.get("pendingStages", [])) or "none"))
        print(f"Elapsed: {report_duration(state)}")
        print(f"PID: {state.get('pid') or 'not recorded'}")
        print(f"Log: {state.get('logPath') or 'not recorded'}")
        if state.get("failure"):
            print(f"Failure: {state['failure']}")
    if active:
        print(f"Exclusive build lock: held by PID {owner.get('pid', 'unknown')} (attempt {owner.get('attemptId', 'unknown')})")
    else:
        print("Exclusive build lock: free")
    successful = get_latest_success(build.artifacts_root)
    if successful:
        print(f"Latest verified source: {successful['sourceRevision']} ({successful['attemptId']})")
    return 0


def command_log(build, errors=False, follow=False):
    state = current_attempt_state(build.artifacts_root)
    if state is None or not state.get("logPath"):
        print("No build log is available.")
        return 0
    path = Path(state["logPath"])
    try:
        metadata = path.lstat()
    except FileNotFoundError:
        print(f"Build log is missing: {path}", file=sys.stderr)
        return 1
    if not stat.S_ISREG(metadata.st_mode):
        print("Build log is not a regular file.", file=sys.stderr)
        return 1
    maximum = LOG_SCAN_LIMIT if errors else 2 * 1024 * 1024
    with path.open("rb") as stream:
        opened = os.fstat(stream.fileno())
        if not stat.S_ISREG(opened.st_mode):
            raise BuildFailure("build log changed to a non-regular file while opening")
        stream.seek(max(0, opened.st_size - maximum))
        data = stream.read(maximum)
        initial_identity = (opened.st_dev, opened.st_ino)
        initial_offset = stream.tell()
    lines = data.decode("utf-8", errors="replace").splitlines()
    if errors:
        pattern = re.compile(r"error|fatal|fail(?:ed|ure)?|mismatch|cannot|refus(?:e|ed|ing)", re.I)
        matches = [line for line in lines if pattern.search(line)][-100:]
        print("\n".join(matches) if matches else "No error-like diagnostics found in the retained log.")
    elif not follow:
        print("\n".join(lines[-120:]))
    else:
        print("\n".join(lines[-120:]))
        identity = initial_identity
        offset = initial_offset
        terminal = False
        idle = 0
        try:
            while True:
                state_path = latest_attempt_path(build.artifacts_root)
                state = read_json(state_path) if state_path else None
                terminal = isinstance(state, dict) and state.get("state") not in ("queued", "running")
                candidate = Path(state["logPath"]) if isinstance(state, dict) and state.get("logPath") else path
                try:
                    metadata = candidate.lstat()
                    if not stat.S_ISREG(metadata.st_mode):
                        raise BuildFailure("build log changed to a non-regular file")
                    candidate_identity = (metadata.st_dev, metadata.st_ino)
                    if candidate_identity != identity:
                        identity = candidate_identity
                        offset = min(offset, metadata.st_size) if metadata.st_size < offset else 0
                    with candidate.open("rb") as stream:
                        stream.seek(offset)
                        data = stream.read(256 * 1024)
                        offset = stream.tell()
                    if data:
                        sys.stdout.buffer.write(data)
                        sys.stdout.buffer.flush()
                        idle = 0
                    else:
                        idle += 1
                except FileNotFoundError:
                    idle += 1
                if terminal and idle >= 2:
                    break
                time.sleep(0.25)
        except KeyboardInterrupt:
            print("\nStopped log monitoring; the build was not signalled.")
    return 0


def command_artifacts(build):
    state = get_latest_success(build.artifacts_root)
    if state:
        print(f"Verified revision: {state['sourceRevision']}")
        for key in ("ipa", "liveContainerZip", "manifest", "app", "appProvenance", "recoveryArchive", "logPath"):
            print(f"{key}: {state.get(key, 'not recorded')}")
    else:
        print("No validated successful artifacts have been published by this local build driver.")
    attempt = current_attempt_state(build.artifacts_root)
    if attempt and attempt.get("attemptId") != (state or {}).get("attemptId"):
        print(f"Latest attempt: {attempt.get('state')} at {attempt.get('stage')}")
        print(f"Attempt log: {attempt.get('logPath')}")
        if attempt.get("artifactDirectory"):
            print(f"Unvalidated attempt directory: {attempt['artifactDirectory']}")
    return 0


def command_verify(build):
    state = get_latest_success(build.artifacts_root)
    if state is None:
        print("No completed successful build is available to verify.", file=sys.stderr)
        return 1
    try:
        verify_artifacts(build.root, state)
    except BuildFailure as error:
        print(f"Verification failed: {error}", file=sys.stderr)
        return 1
    print(f"Verified app provenance, IPA, LiveContainer ZIP and manifest for {state['sourceRevision']}.")
    print(state["ipa"])
    print(state["liveContainerZip"])
    print(state["manifest"])
    return 0


def command_doctor(build):
    print(f"Host: {platform.system()} {platform.machine()}")
    print(f"Repository: {build.root}")
    print(f"Build root: {build.builds_root}")
    print(f"Artifacts root: {build.artifacts_root}")
    print(f"LLVM prefix: {build.llvm_prefix}")
    effective_environment = build_environment_defaults(os.environ, Path.home())
    print(f"ccache directory: {effective_environment['CCACHE_DIR']}")
    print(f"ccache maximum size: {effective_environment['CCACHE_MAXSIZE']}")
    print(f"iOS target: {effective_environment['IOS_TARGET_ARCH']} / iOS {effective_environment['IOS_DEPLOYMENT_TARGET']}")
    active, owner = build_lock_active(build.root)
    print(f"Build lock: {'held' if active else 'free'}" + (f" by PID {owner.get('pid', 'unknown')}" if active and owner else ""))
    missing = [tool for tool in ("bash", "git", "python3", "cmake", "xcodebuild", "xcode-select", "xcrun", "zip", "unzip", "ditto", "rsync", "shasum")
               if shutil.which(tool) is None]
    print("Tools: " + ("available" if not missing else "missing " + ", ".join(missing)))
    print(f"LLVM rebuild tools: Ninja {'available' if shutil.which('ninja') else 'missing'}; ccache {'available' if shutil.which('ccache') else 'optional and missing'}")
    try:
        revision = git_output(build.root, "rev-parse", "--verify", "HEAD^{commit}").stdout.strip()
        branch = git_output(build.root, "symbolic-ref", "--quiet", "--short", "HEAD", check=False).stdout.strip() or "detached"
        dirty = bool(git_output(build.root, "status", "--porcelain", "--untracked-files=all", "--ignore-submodules=none").stdout.strip())
        print(f"Checkout: {branch} at {revision}; {'dirty' if dirty else 'clean'}")
    except BuildFailure as error:
        print(f"Checkout: unavailable ({error})")
    xcode = shutil.which("xcodebuild")
    if xcode and shutil.which("xcrun"):
        try:
            identity, version, build_number, sdk = xcode_details()
            print(f"Xcode: {version} ({build_number}), iPhoneOS SDK {sdk}")
            if git_output(build.root, "symbolic-ref", "--quiet", "--short", "HEAD", check=False).stdout.strip() == "main":
                valid, reason, expected = validate_llvm_prefix(build.root, build.llvm_prefix, identity)
                print(f"LLVM cache: {'compatible' if valid else 'incompatible'}; key {expected['key']}; {reason}")
            else:
                print("LLVM cache: identity requires a clean synchronized main branch")
        except (BuildFailure, OSError) as error:
            print(f"Apple/LLVM check: {error}")
    else:
        print("Apple SDK check: unavailable on this host")
    try:
        target = build.builds_root if build.builds_root.exists() else build.builds_root.parent
        if target.exists():
            free = shutil.disk_usage(target).free
            print(f"Available build-volume space: {free / (1024 ** 3):.1f} GiB")
    except OSError as error:
        print(f"Storage: unavailable ({error})")
    return 0 if not missing and platform.system() == "Darwin" else 1


def command_migrate_baseline(build):
    lock_id = "baseline-registration-" + uuid.uuid4().hex[:12]
    descriptor, _ = acquire_build_lock(build.root, lock_id)
    try:
        state = register_verified_baseline(build)
    finally:
        os.close(descriptor)
    print(f"Registered verified historical baseline {state['sourceRevision']}")
    print(f"IPA: {state['ipa']}")
    print(f"LiveContainer ZIP: {state['liveContainerZip']}")
    print(f"Manifest: {state['manifest']}")
    print("Original baseline files were not modified.")
    return 0


def usage():
    print("RecompileX local integrated RxProbe build")
    print("  bash \"$HOME/recompilex-build.sh\" [--allow-llvm-rebuild]")
    print("  bash \"$HOME/recompilex-build.sh\" status|log|log --follow|errors|artifacts|verify|doctor|migrate-baseline|help")
    print("Only the default build command fetches main or starts build stages. The LLVM rebuild option is explicit.")


def main(arguments=None):
    parser = argparse.ArgumentParser(add_help=False)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[3])
    parser.add_argument("--build-root", type=Path)
    parser.add_argument("--artifacts-root", type=Path)
    parser.add_argument("--llvm-prefix", type=Path)
    parser.add_argument("--worker")
    parser.add_argument("--lock-fd", type=int)
    parser.add_argument("--synced-revision")
    parser.add_argument("--ready", type=Path)
    parser.add_argument("--go", type=Path)
    parser.add_argument("--allow-llvm-rebuild", action="store_true")
    parser.add_argument("--follow", action="store_true")
    parser.add_argument("command", nargs="?")
    parsed, extra = parser.parse_known_args(arguments)
    if extra:
        print("unexpected arguments: " + " ".join(extra), file=sys.stderr)
        return 2
    env = os.environ
    repository, builds, artifacts, llvm = default_roots(parsed.root, env)
    if parsed.build_root:
        builds = parsed.build_root.expanduser().resolve()
    if parsed.artifacts_root:
        artifacts = parsed.artifacts_root.expanduser().resolve()
    if parsed.llvm_prefix:
        llvm = parsed.llvm_prefix.expanduser().resolve()
    build = LocalBuild(repository, builds, artifacts, llvm)
    if parsed.worker:
        if parsed.command or parsed.allow_llvm_rebuild or parsed.lock_fd is None:
            print("invalid internal worker arguments", file=sys.stderr)
            return 2
        try:
            if parsed.synced_revision is not None:
                if parsed.ready is not None or parsed.go is not None:
                    print("revision-bound worker handoff cannot include launch markers", file=sys.stderr)
                    return 2
                return build.worker(parsed.worker, parsed.lock_fd, None, None, parsed.synced_revision)
            if parsed.ready is None or parsed.go is None:
                print("initial worker requires launch handoff markers", file=sys.stderr)
                return 2
            return build.worker(parsed.worker, parsed.lock_fd, parsed.ready, parsed.go)
        except BaseException as error:
            if RUN_PATTERN.fullmatch(parsed.worker):
                state_path = artifacts / "attempts" / parsed.worker / "state.json"
                try:
                    failure = f"{type(error).__name__}: {error}"
                    state = read_json(state_path)
                    log_path = state.get("logPath") if isinstance(state, dict) else None
                    if log_path:
                        write_log_line(log_path, "FAILED before pipeline completion " + failure)
                    update_state(state_path, state="failed", failure=failure, exitStatus=1,
                                 finishedAt=datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds"),
                                 finishedAtEpoch=time.time())
                except BaseException:
                    pass
            print(f"Local build worker failed before pipeline state: {type(error).__name__}: {error}", file=sys.stderr)
            return 1
    if parsed.lock_fd is not None or parsed.synced_revision is not None or parsed.ready or parsed.go:
        print("worker-only arguments are not accepted by the public command", file=sys.stderr)
        return 2
    command = parsed.command
    if parsed.follow and command != "log":
        print("--follow is valid only with the log command", file=sys.stderr)
        return 2
    if command in ("help", "--help", "-h"):
        usage()
        return 0
    if command in ("status", "log", "errors", "artifacts", "verify", "doctor", "migrate-baseline"):
        if parsed.allow_llvm_rebuild:
            print("--allow-llvm-rebuild is valid only with the default build command", file=sys.stderr)
            return 2
        try:
            if command == "status":
                return command_status(build)
            if command == "log":
                return command_log(build, follow=parsed.follow)
            if command == "errors":
                return command_log(build, errors=True)
            if command == "artifacts":
                return command_artifacts(build)
            if command == "verify":
                return command_verify(build)
            if command == "migrate-baseline":
                if parsed.follow:
                    raise BuildFailure("--follow is valid only with log")
                return command_migrate_baseline(build)
            return command_doctor(build)
        except BuildFailure as error:
            print(f"{command}: {error}", file=sys.stderr)
            return 1
    if command is not None:
        print(f"unknown command: {command}", file=sys.stderr)
        usage()
        return 2
    if platform.system() != "Darwin":
        print("This workspace is not macOS; the local integrated build driver is implemented but cannot run Xcode here.", file=sys.stderr)
        return 1
    try:
        return build.launch(parsed.allow_llvm_rebuild)
    except (BuildFailure, OSError) as error:
        print(f"build: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
