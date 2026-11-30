#!/bin/sh
# SPDX-License-Identifier: MIT
# Downloads godotengine/webrtc-native (Godot's WebRTCPeerConnection for
# desktop/mobile, libdatachannel inside) into example/addons/webrtc_native,
# pinned to a release and checked against its SHA-256.
set -eu
VERSION="1.2.2-stable"
SHA256="98e9446921740d995bd9ca1be48798dc3c2ceed51e044a25ce18b3cff11f56e5"
URL="https://github.com/godotengine/webrtc-native/releases/download/$VERSION/godot-extension-webrtc_native.zip"

here="$(cd "$(dirname "$0")/.." && pwd)"
dest="$here/example"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

curl -fsSL -o "$tmp/webrtc.zip" "$URL"
got="$(shasum -a 256 "$tmp/webrtc.zip" 2>/dev/null || sha256sum "$tmp/webrtc.zip")"
got="${got%% *}"
if [ "$got" != "$SHA256" ]; then
    echo "webrtc-native $VERSION: SHA-256 mismatch ($got)" >&2
    exit 1
fi
rm -rf "$dest/addons/webrtc_native"
unzip -q "$tmp/webrtc.zip" -d "$dest"   # the zip holds addons/webrtc_native/
echo "webrtc-native $VERSION -> $dest/addons/webrtc_native"
