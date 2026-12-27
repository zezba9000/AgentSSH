#!/usr/bin/env bash
# Sourced by the publish_linux_<target>.sh entry points.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."

if (( $# > 1 )) || [[ $# == 1 && $1 != test ]]; then
    echo "Usage: $0 [test]" >&2
    exit 2
fi
if [[ $(uname -s) != Linux ]]; then
    echo "This build requires Linux." >&2
    exit 1
fi

# uname and compiler target triples use different spellings for ARM.
architecture() {
    case $1 in
        x86_64)         echo x64 ;;
        aarch64|arm64)  echo arm64 ;;
        arm|armv[4-8]*) echo arm ;;
        riscv64)        echo riscv64 ;;
        *)              echo unknown ;;
    esac
}

flags=(-std=c11 -O2 -Wall -Wextra -Wpedantic -D_FILE_OFFSET_BITS=64)
read -r -a ldflags <<< "${LDFLAGS:-}"
case $target in
    x64)     triple=x86_64-linux-gnu; flags+=(-m64) ;;
    arm)     triple=arm-linux-gnueabihf ;;
    arm64)   triple=aarch64-linux-gnu ;;
    riscv64) triple=riscv64-linux-gnu ;;
esac

dist=dist
build=build
if [[ $(architecture "$(uname -m)") == "$target" ]]; then
    cc=${CC:-cc}
else
    cc=${CC:-$triple-gcc}
    dist+=/linux-$target
    build+=/linux-$target
fi
if ! command -v "$cc" >/dev/null; then
    echo "Missing $cc. Install a Linux $target toolchain or set CC." >&2
    exit 1
fi
machine=$("$cc" -dumpmachine)
if [[ $machine != *-linux* || $(architecture "${machine%%-*}") != "$target" ]]; then
    echo "$cc targets $machine; expected Linux $target. Set CC to a matching compiler." >&2
    exit 1
fi

# GCC 16 can implicitly link libatomic even for plain C. Some cross
# toolchains omit that runtime, and AgentSSH uses no atomic operations.
if "$cc" -Werror -fno-link-libatomic -E -x c /dev/null >/dev/null 2>&1; then
    flags+=(-fno-link-libatomic)
fi

common=(protocol.c transport.c transfer.c crypto.c
        linux_net.c linux_fs.c linux_password.c linux_random.c)
mkdir -p "$build" "$dist"
"$cc" "${flags[@]}" -o "$dist/assh" main_client.c http.c "${common[@]}" "${ldflags[@]}"
"$cc" "${flags[@]}" -o "$dist/asshd" main_server.c commands.c discovery.c nat.c linux_lan.c linux_exec.c "${common[@]}" "${ldflags[@]}"
if [[ ${1:-} == test ]]; then
    "$cc" "${flags[@]}" -o "$build/crypto_test" tests/crypto_test.c crypto.c "${ldflags[@]}"
    "./$build/crypto_test"
    "$cc" "${flags[@]}" -o "$build/nat_test" tests/nat_test.c nat.c "${ldflags[@]}"
    "./$build/nat_test"
    ASSH_TEST_DIST="$PWD/$dist" python3 tests/smoke.py
fi
echo "Published $dist/assh and $dist/asshd"
