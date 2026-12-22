#!/usr/bin/env bash
set -euo pipefail

repo_root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
repo_root_shell=$(printf '%q' "$repo_root")
launcher="$HOME/recompilex-build.sh"
temporary=$(mktemp "$HOME/.recompilex-build-launcher.XXXXXX")
trap 'rm -f "$temporary"' EXIT
cat >"$temporary" <<EOF
#!/usr/bin/env bash
set -euo pipefail
exec /bin/bash ${repo_root_shell}/tools/ios/build-local.sh "\$@"
EOF
chmod 700 "$temporary"
if [ -e "$launcher" ] || [ -L "$launcher" ]; then
    echo "refusing to replace an existing launcher: $launcher" >&2
    exit 1
fi
if ! ln "$temporary" "$launcher" 2>/dev/null; then
    echo "refusing to replace an existing launcher: $launcher" >&2
    exit 1
fi
echo "Installed $launcher"
