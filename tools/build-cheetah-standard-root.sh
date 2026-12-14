#!/bin/bash
# Build the standard Pixel 7 Pro (cheetah) iOS root: tools/build-ios-root-rootless.sh with PIXOS_BOARD=cheetah and the inputs the cheetah
# root of 2026-11-29 was built with, so that state is what a plain build gives.
#
#   tools/build-cheetah-standard-root.sh OUT.img [IPSW_DIR]      (IPSW_DIR default ~/pixelios-artifacts/ipsw-20H392)
#
#   PIXOS_BOARD=cheetah      cheetah tweaks (tools/sweet-root-tweaks.py: device name "Pixel 7 Pro", migration preference) and the cheetah
#                            userdata limit (tools/userdata-limits.json)
#   PIXOS_CHEETAH_BT=1       keeps com.apple.bluetoothd (the gs201 BT port runs with the kernel's boot-arg sweetbt=1; without it bluetoothd
#                            dies at once and launchd relaunches it, so boot this root only with sweetbt=1)
#   PIXOS_BLUETOOL_BIN       signed pixos-bluetool in place of com.apple.BlueTool (as on bluejay)
#   PIXOS_SWEETGL_DYLIB      signed /usr/lib/libsweetgl.dylib, the Mesa renderer backboardd loads on the Mali-G710
# The two binaries are built outside git and never committed; the defaults below are local paths, override them with the names above.
# The image is flashed by the human only (kernel repo tools/fflash-userdata.sh, with a stated reason).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:?usage: $0 OUT.img [IPSW_DIR]}
A=${PIXELIOS_ARTIFACTS:-$HOME/pixelios-artifacts}
ipsw=${2:-$A/ipsw-20H392}
export PIXOS_BOARD=cheetah
export PIXOS_CHEETAH_BT=1
export PIXOS_BLUETOOL_BIN=${PIXOS_BLUETOOL_BIN:-$A/bluetool/pixos-bluetool}
export PIXOS_SWEETGL_DYLIB=${PIXOS_SWEETGL_DYLIB:-$here/mesa-csf/libsweetgl.dylib}	# where the Mesa build step puts it (ignored by git)
for f in "$PIXOS_BLUETOOL_BIN" "$PIXOS_SWEETGL_DYLIB"; do
	[[ -f $f ]] || { echo "RESULT: FAIL cheetah-standard-root: missing $f"; exit 1; }
done
[[ -d $ipsw ]] || { echo "RESULT: FAIL cheetah-standard-root: no IPSW dir $ipsw"; exit 1; }
echo "cheetah-standard-root: bluetool $(sha256sum "$PIXOS_BLUETOOL_BIN" | cut -c1-12) sweetgl $(sha256sum "$PIXOS_SWEETGL_DYLIB" | cut -c1-12)"
"$here/build-ios-root-rootless.sh" "$ipsw" "$out"
echo "RESULT: PASS cheetah-standard-root $out"
