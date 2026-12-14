#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"

if [[ $(uname -sm) != "Linux x86_64" ]]; then
    echo "This build requires x86-64 Linux." >&2
    exit 1
fi
if (( $# > 1 )) || [[ $# == 1 && $1 != test ]]; then
    echo "Usage: $0 [test]" >&2
    exit 2
fi

cc=${CC:-cc}
flags=(-m64 -std=c11 -O2 -Wall -Wextra -Wpedantic)
common=(protocol.c transport.c transfer.c crypto.c
        linux_net.c linux_fs.c linux_password.c linux_random.c)

mkdir -p build dist
"$cc" "${flags[@]}" -o dist/assh main_client.c http.c "${common[@]}"
"$cc" "${flags[@]}" -o dist/asshd main_server.c commands.c "${common[@]}"
if [[ ${1:-} == test ]]; then
    "$cc" "${flags[@]}" -o build/crypto_test tests/crypto_test.c crypto.c
    ./build/crypto_test
    python3 tests/smoke.py
fi
echo "Published dist/assh and dist/asshd"
