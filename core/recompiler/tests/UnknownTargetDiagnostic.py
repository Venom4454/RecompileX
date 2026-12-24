import resource
import subprocess
import sys


def no_core_dump():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))


result = subprocess.run([sys.argv[1]], capture_output=True, text=True, timeout=10, preexec_fn=no_core_dump)
if result.returncode == 0:
    sys.exit("UnknownTarget returned instead of terminating")
if "resolves in loaded image" not in result.stderr:
    sys.exit(f"loaded-image diagnostic is missing:\n{result.stderr}")
if "image resolution does not establish executable code or a registered bridge" not in result.stderr:
    sys.exit(f"code-versus-data limitation is not explicit:\n{result.stderr}")
if "control transfer target has no translated entry or bridge" not in result.stderr:
    sys.exit(f"terminal diagnostic is missing:\n{result.stderr}")
if "the target is host code" in result.stderr or "branch to code with no translation" in result.stderr:
    sys.exit(f"obsolete host-code classification remains:\n{result.stderr}")
if "rx_runtime_diagnostic_data" not in result.stderr:
    sys.exit(f"nearest test data symbol is missing:\n{result.stderr}")
if "loaded image /" in result.stderr:
    sys.exit(f"diagnostic exposed the full loaded-image path:\n{result.stderr}")
