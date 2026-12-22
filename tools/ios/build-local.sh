#!/usr/bin/env bash
set -euo pipefail

script_path=${BASH_SOURCE[0]}
case "$script_path" in
    */*) ;;
    *) script_path="$PWD/$script_path" ;;
esac
script_dir=${script_path%/*}
if [ -z "$script_dir" ]; then
    script_dir=/
fi
script_dir=$(cd -P -- "$script_dir" && pwd)
repo_root=$(cd -P -- "$script_dir/../.." && pwd)

brew_command=$(command -v brew 2>/dev/null || true)
if [ -n "$brew_command" ] && [ -x "$brew_command" ]; then
    if ! brew_environment=$("$brew_command" shellenv); then
        echo "Homebrew shell environment initialization failed." >&2
        exit 1
    fi
    eval "$brew_environment"
elif [ -x /opt/homebrew/bin/brew ]; then
    if ! brew_environment=$(/opt/homebrew/bin/brew shellenv); then
        echo "Homebrew shell environment initialization failed." >&2
        exit 1
    fi
    eval "$brew_environment"
fi

if [ -r "$HOME/recompilex-env.sh" ]; then
    source "$HOME/recompilex-env.sh"
fi

export CCACHE_DIR=${CCACHE_DIR:-"$HOME/Library/Caches/recompilex/llvm-ios/ccache"}
export CCACHE_MAXSIZE=${CCACHE_MAXSIZE:-4G}
export IOS_TARGET_ARCH=${IOS_TARGET_ARCH:-arm64}
export IOS_DEPLOYMENT_TARGET=${IOS_DEPLOYMENT_TARGET:-18.0}

if [ "$(uname -s)" = Darwin ]; then
    if ! command -v xcrun >/dev/null 2>&1; then
        echo "Xcode command-line tools are not on PATH; select Xcode and retry." >&2
        exit 1
    fi
    if ! apple_clang=$(xcrun --find clang 2>/dev/null) || ! apple_clangxx=$(xcrun --find clang++ 2>/dev/null); then
        echo "Xcode AppleClang could not be resolved with xcrun; verify the selected Xcode installation." >&2
        exit 1
    fi
    export CC="$apple_clang"
    export CXX="$apple_clangxx"
    export RXPROBE_HOST_CXX="$apple_clangxx"
fi

exec python3 "$script_dir/probe/local_build.py" --root "$repo_root" "$@"
