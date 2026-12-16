#!/bin/sh
# Run from rust/. Keep all signalling and ICE on loopback. The Go example
# uses a public STUN fallback even with --loopback, so build a test-only
# copy that disables that fallback without changing the shipping source.
set -eu
cd "$(dirname "$0")/.."
export CARGO_TARGET_DIR="$PWD/target"
export ATYHA_GO_ECHO="$CARGO_TARGET_DIR/go-interop/echo"
export ATYHA_ROOM="$CARGO_TARGET_DIR/debug/examples/room"
export ATYHA_RUST_ECHO="$CARGO_TARGET_DIR/debug/examples/echo"
mkdir -p "$CARGO_TARGET_DIR/go-interop"
cp ../go/examples/echo/main.go "$CARGO_TARGET_DIR/go-interop/main.go"
cat > "$CARGO_TARGET_DIR/go-interop/local_only.go" <<'EOF'
package main

import "github.com/ngspades/atyha/go/rtc"

func init() { rtc.DefaultICE = nil }
EOF
(
    cd ../go
    go build -o "$ATYHA_GO_ECHO" "$CARGO_TARGET_DIR/go-interop/main.go" "$CARGO_TARGET_DIR/go-interop/local_only.go"
)
cargo build --locked --features rtc --examples
cargo test --locked --features rtc --test signalling go_interop -- --ignored
