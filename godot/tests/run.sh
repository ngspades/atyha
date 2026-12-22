#!/bin/sh
# SPDX-License-Identifier: MIT
# The offline tests: every primitive and the protocol against vectors/atyha-v1.json,
# RFC 8439, RFC 9496 and BIP-340 (signing and verification), the directory's
# messages, proof of work and lister scenarios, and listing/unlisting a room over a relay on
# 127.0.0.1. Run from anywhere: tests/run.sh
set -eu
here="$(cd "$(dirname "$0")/.." && pwd)"
cd "$here"
godot --headless --path . --import >/dev/null 2>&1 || true
args=""
if command -v python3 >/dev/null; then
    args=$(python3 -c "import hashlib;print(' '.join('sha512:%d:%s'%(n,hashlib.sha512(b'a'*n).hexdigest()) for n in (111,112,127,128,200,300)))")
fi
fail=0
for t in test_crypto test_cpace test_schnorr test_directory test_listing; do
    echo "== $t"
    # shellcheck disable=SC2086
    godot --headless --path . -s "tests/$t.gd" -- $args 2>&1 | grep -E "^(ok|FAIL|  |FAILURES)" || true
    godot --headless --path . -s "tests/$t.gd" -- $args >/dev/null 2>&1 || fail=1
done
[ "$fail" = 0 ] && echo "all passed" || { echo "FAILED"; exit 1; }
