#!/bin/sh
# SPDX-License-Identifier: MIT
# Writes dist/atyha-godot-<version>.zip holding addons/atyha/ only: what a game
# copies into its project, and what the Asset Library entry downloads.
set -eu
here="$(cd "$(dirname "$0")/.." && pwd)"
version="${1:-0.1.0}"
mkdir -p "$here/dist"
out="$here/dist/atyha-godot-$version.zip"
rm -f "$out"
cd "$here"
zip -qr "$out" addons/atyha -x '*.DS_Store'
echo "$out"
