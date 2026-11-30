#!/bin/bash
# Build the STANDARD cheetah (Pixel 7 Pro) iOS root: the state that works on the phone as of 2026-11-28 becomes the default
# (user request 2026-11-28: "standards für das pixel 7 pro, sodass die funktionalität wie wir sie haben einmal der standard zustand ist").
#
#   tools/build-cheetah-standard-root.sh OUT.img [IPSW_DIR]      (IPSW_DIR default ~/pixelios-artifacts/ipsw-20H392)
#
# What it bakes in, on top of tools/build-ios-root-rootless.sh's cheetah root:
#   PIXOS_BOARD=cheetah             cheetah job list and tweaks
#   PIXOS_CHEETAH_BT=1              keeps com.apple.bluetoothd (BT runs on gs201; without it mediaserverd floods launchd, ~1.2 cores idle load)
#   PIXOS_BLUETOOL_BIN              pixos-bluetool replaces com.apple.BlueTool (stock BlueTool never opens the transport; pixelios-userland bluetool/)
#   PIXOS_SWEETGL_DYLIB             /usr/lib/libsweetgl.dylib (GPU renderer loaded by backboardd through the boot-arg sweetenv)
#   PIXOS_WEBKIT_NOACCEL=0          off: WebKit ignored it (root 26); Safari needs the sRGB display gamut of the kernel repo's mkadt (cheetah default)
#   PIXOS_DEVICE_NAME="Pixel 7 Pro" Settings > About > Name
# No dev overlay is needed at boot any more: an overlay that carries launchd.plist replaces the root's whole job list.
# Inputs outside git: the IPSW, the signed pixos-bluetool and libsweetgl builds (default paths below, override with the env names above).
# The image is flashed by the human only: tools/fflash-userdata.sh (kernel repo) with a stated reason.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: $0 OUT.img [IPSW_DIR]}
ipsw=${2:-$HOME/pixelios-artifacts/ipsw-20H392}
A=$HOME/pixelios-artifacts
export PIXOS_BOARD=cheetah
export PIXOS_CHEETAH_BT=1
export PIXOS_BLUETOOL_BIN=${PIXOS_BLUETOOL_BIN:-$A/bluetool/pixos-bluetool}
export PIXOS_SWEETGL_DYLIB=${PIXOS_SWEETGL_DYLIB:-$here/mesa-csf/libsweetgl.dylib}
export PIXOS_WEBKIT_NOACCEL=${PIXOS_WEBKIT_NOACCEL:-0}   # root 26 test: not honoured by WebKit; the fix was the sRGB ADT gamut
export PIXOS_DEVICE_NAME=${PIXOS_DEVICE_NAME:-Pixel 7 Pro}
export APFS_FUSE=${APFS_FUSE:-$A/tools/apfs-fuse/build/apfs-fuse}
for f in "$PIXOS_BLUETOOL_BIN" "$PIXOS_SWEETGL_DYLIB" "$APFS_FUSE"; do
	[ -f "$f" ] || { echo "RESULT: FAIL cheetah-standard-root: missing $f"; exit 1; }
done
[ -d "$ipsw" ] || { echo "RESULT: FAIL cheetah-standard-root: no IPSW dir $ipsw"; exit 1; }
echo "cheetah-standard-root: bluetool $(sha256sum "$PIXOS_BLUETOOL_BIN" | cut -c1-12) sweetgl $(sha256sum "$PIXOS_SWEETGL_DYLIB" | cut -c1-12) webkit_noaccel=$PIXOS_WEBKIT_NOACCEL"
"$here/build-ios-root-rootless.sh" "$ipsw" "$out"
echo "RESULT: PASS cheetah-standard-root $out"
