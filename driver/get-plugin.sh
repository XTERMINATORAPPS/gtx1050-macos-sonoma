#!/bin/bash
# get-plugin.sh - downloads NullMoth's Metal plugin 3.4.1 from its own GitHub release and prepares it for this driver.
# The files are not in this repository: release 3.4.1 is under the PolyForm Noncommercial License 1.0.0
# (LICENSE in the download). Running this means you accept that licence. SPDX-License-Identifier: GPL-3.0-only
set -uo pipefail
cd "$(dirname "$0")" || exit 1
URL=https://github.com/nullmoth/nvidia-macos-driver/releases/download/v3.4.1/nullmoth-nvidia-legacy-14-3.4.1.tar.gz
OUT=Library/GPUBundles; B=NVMTLDriver.bundle/Contents
LIST="8c850b3d307bbdd9aa0568428c6447fe181a5b45c64fe264666c6af2d269f0a0  $B/Info.plist
df2003b8b135e50a1318b3eeaa534cf963f58cce206c619a467573cd14a66d8f  $B/MacOS/NVMTLDriver
5b21ecf66aa22e44ddf857009c175df6aa9e6642b34f028d13b273760e6cc9d4  $B/MacOS/libnvmtl_translate.dylib
452589c42c8c166b82e9d547c1b9d863193c8e7f77e75a52fa2593c2b8d48ed9  $B/MacOS/libnvencvt.dylib
ab2fcbb38fe2012cd4ad8574253dbc41a0e7e5ee990924e25a17cd87eb1a5038  $B/MacOS/nvmtl-air-dis
ac329fc105ae598dbe8566ce18e1aee341922b6b427070a1a08484716f01e05f  nvmtl/libnvmtl_osver.dylib
2e0c42d95dc7b28162003b910b179921279867b8f59ee143f540d3e189526a2f  nvmtl/nvrm610.conf
c05265f755006adcc34abcd2cb6def1eeb95d46a6246c3f207d76fae16c17448  nvmtl/nvk_icd.json"
ORIGINAL=d0d6dfcc80acb54a92c6a0ce1b4ad9037d29cfeedc9c797b760604baea30c650
fail() { echo "   STOP: $*" >&2; exit 1; }
sum() { shasum -a 256 "$1" 2>/dev/null | cut -d' ' -f1; }
all() { local h f; while read -r h f; do [ "$(sum "$1/$f")" = "$h" ] || return 1; done <<<"$LIST"; }
if all "$OUT"; then echo "PLUGIN_OK  already here"; exit 0; fi
W=$(mktemp -d "${TMPDIR:-/tmp}/plugin.XXXXXX") || fail "mktemp"
trap '[ -n "$W" ] && rm -rf "$W"' EXIT
echo "== downloading NullMoth's plugin 3.4.1 (23 MB, PolyForm Noncommercial License)"
curl -fL --progress-bar -o "$W/k.tgz" "$URL" || fail "the download failed: $URL"
tar xzf "$W/k.tgz" -C "$W" || fail "the download is damaged"
S="$W/nullmoth-nvidia-legacy-14-3.4.1/userland/payload/Library/GPUBundles"
[ "$(sum "$S/$B/MacOS/NVMTLDriver")" = $ORIGINAL ] || fail "the plugin is not the expected file"
# one jump at 0x4bed: WindowServer follows the list nvmtl-allow.txt like any other program (0f 84 rel32 -> e9 rel32, nop)
printf '\xe9\xf3\xfd\xff\xff\x90' | dd of="$S/$B/MacOS/NVMTLDriver" bs=1 seek=$((0x4bed)) conv=notrunc 2>/dev/null || fail "patch"
all "$S" || fail "a file is not the expected one. Nothing was copied"
while read -r _ f; do mkdir -p "$OUT/$(dirname "$f")" && cp "$S/$f" "$OUT/$f" || fail "copy $f"; done <<<"$LIST"
chmod 755 "$OUT/$B/MacOS/"NVMTLDriver "$OUT/$B/MacOS/"*.dylib "$OUT/$B/MacOS/nvmtl-air-dis" "$OUT/nvmtl/"*.dylib
all "$OUT" || fail "the copy is not right"
echo "PLUGIN_OK"
