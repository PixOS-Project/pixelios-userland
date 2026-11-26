#!/bin/bash
# Link sweetcomputetest (iOS arm64) from the static Mesa of build.sh + sweet_drm_csf.c, then ad-hoc sign it (launchd panics on unsigned
# jobs; SWEET AMFI marks only signed root-fs binaries as platform binaries, kernel patch 0035).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
A=${PIXELIOS_ARTIFACTS:-$HOME/pixelios-artifacts}; M=$A/mesa; B=$M/build-ios; S=$M/src-ios
CC=(/usr/bin/clang-21 -target arm64-apple-ios16.0 -isysroot "$A/localbuild/sdk/MacOSX14.0.sdk" -B "$A/localbuild/theos/toolchain/linux/iphone/bin" -Wno-incompatible-sysroot)
INC=(-I"$S/include" -I"$S/src" -I"$B/src" -I"$S/src/gallium/include" -I"$S/src/gallium/auxiliary" -I"$S/src/compiler/nir" -I"$B/src/compiler/nir"
     -I"$S/src/panfrost/darwin_drm" -I"$S/src/mapi" -I"$S/src/mesa")
PATH="$M/host-bin:$PATH" ninja -C "$B" $(ninja -C "$B" -t targets all | grep -E '\.a: ' | sed 's/: .*//' | grep -v 'gtest\|standalone\|galliumvl\|isaspec\|libloader\|pipe_loader') >/dev/null
O=$M/test; mkdir -p "$O"
# Mesa's own defines and include dirs, taken from the compile command of a gallium panfrost file (same configuration as the libraries)
MESAFLAGS=$(python3 -c '
import json, shlex, sys
for c in json.load(open(sys.argv[1])):
    if c["file"].endswith("gallium/drivers/panfrost/pan_screen.c"):
        a = shlex.split(c["command"]); out = []
        for i, x in enumerate(a):
            if x.startswith(("-D", "-I")) or x.startswith("-std="):
                out.append(x if not x.startswith("-I") or x[2:].startswith("/") else "-I" + sys.argv[2] + "/" + x[2:])
        print(" ".join(shlex.quote(x) for x in out)); break
' "$B/compile_commands.json" "$B")
eval "MF=($MESAFLAGS)"
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" -o "$O/sweet_drm_csf.o" "$here/sweet_drm_csf.c"
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" -o "$O/sweetcomputetest.o" "$here/sweetcomputetest.c"
# stage d5: GLES through sweetgl-eagl's Mesa backend (eagl_core + eagl_mesa), screen from the CSF emulation (eagl_csf_compat.c)
EAGL=$here/../sweetgl-eagl
GINC=(-DSWEETGL_NO_GET_PARAM -I"$EAGL" -I"$here/../sweetgl-mali" -I"$S/src/gallium/drivers" -I"$S/src/gallium/frontends")
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" "${GINC[@]}" -o "$O/sweetgltest.o" "$here/sweetgltest.c"
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" "${GINC[@]}" -o "$O/eagl_core.o" "$EAGL/eagl_core.c"
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" "${GINC[@]}" -o "$O/eagl_mesa.o" "$EAGL/eagl_mesa.c"
"${CC[@]}" -O2 -Wall -c -o "$O/eagl_csf_compat.o" "$here/eagl_csf_compat.c"
LIBS=$(find "$B/src" -name '*.a' | grep -v 'gtest\|standalone\|galliumvl\|isaspec\|libloader\|pipe_loader\|libws_null\|libwsw' | sort)
"${CC[@]}" -fuse-ld="$A/localbuild/theos/toolchain/linux/iphone/bin/ld" -o "$O/sweetcomputetest" "$O/sweetcomputetest.o" "$O/sweet_drm_csf.o" "$O/sweetgltest.o" "$O/eagl_core.o" "$O/eagl_mesa.o" "$O/eagl_csf_compat.o" $LIBS -lc++ -lz -Wl,-dead_strip
"$A/localbuild/theos/toolchain/linux/iphone/bin/ldid" -S "$O/sweetcomputetest"
cp "$O/sweetcomputetest" "$here/sweetcomputetest"
echo "RESULT: PASS built $here/sweetcomputetest ($(stat -c%s "$here/sweetcomputetest") bytes)"
