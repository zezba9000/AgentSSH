#!/usr/bin/env bash
# Sourced by the publish_macos_<target>.sh entry points.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

if (( $# > 1 )) || [[ $# == 1 && $1 != test ]]; then
    echo "Usage: $0 [test]" >&2
    exit 2
fi
if [[ $(uname -s) != Darwin ]]; then
    echo "This build requires macOS." >&2
    exit 1
fi

# uname and clang -arch use different spellings for x86-64.
architecture() {
    case $1 in
        x86_64)        echo x64 ;;
        aarch64|arm64) echo arm64 ;;
        *)             echo unknown ;;
    esac
}

case $target in
    x64)   arch=x86_64 ;;
    arm64) arch=arm64 ;;
    *)
        echo "Usage: $0 [test]" >&2
        exit 2
        ;;
esac

flags=(-std=c11 -O2 -Wall -Wextra -Wpedantic -arch "$arch")
read -r -a ldflags <<< "${LDFLAGS:-}"

# Bash 3.2 rejects "${array[@]}" when the array is empty and set -u is on.
compile() {
    if (( ${#ldflags[@]} )); then
        "$cc" "${flags[@]}" "$@" "${ldflags[@]}"
    else
        "$cc" "${flags[@]}" "$@"
    fi
}

dist=dist
build=build
if [[ $(architecture "$(uname -m)") != "$target" ]]; then
    dist+=/macos-$target
    build+=/macos-$target
fi
cc=${CC:-cc}
if ! command -v "$cc" >/dev/null; then
    echo "Missing $cc. Install the Xcode Command Line Tools or set CC." >&2
    exit 1
fi
machine=$("$cc" -arch "$arch" -dumpmachine)
if [[ $machine != *-apple-darwin* || $(architecture "${machine%%-*}") != "$target" ]]; then
    echo "$cc targets $machine; expected macOS $target. Set CC to a matching compiler." >&2
    exit 1
fi

common=(protocol.c transport.c transfer.c crypto.c
        linux_net.c linux_fs.c linux_password.c linux_random.c)
mkdir -p "$build" "$dist"
compile -o "$dist/assh" main_client.c http.c "${common[@]}"
compile -o "$dist/asshd" main_server.c commands.c discovery.c nat.c linux_lan.c linux_exec.c "${common[@]}"
if [[ ${1:-} == test ]]; then
    if ! "$dist/assh" --help >/dev/null 2>&1; then
        echo "This computer cannot run $target programs. Publish without test, then test on the target computer." >&2
        exit 1
    fi
    compile -o "$build/crypto_test" tests/crypto_test.c crypto.c
    "./$build/crypto_test"
    compile -o "$build/nat_test" tests/nat_test.c nat.c
    "./$build/nat_test"
    ASSH_TEST_DIST="$PWD/$dist" python3 tests/smoke.py
fi
echo "Published $dist/assh and $dist/asshd"
