#!/bin/bash
# Link libsweetgl.dylib for cheetah (gs201, Mali-G710, CSF): the EAGL shim (tools/sweetgl-eagl) + the CSF DRM emulation (sweet_drm_csf.c)
# + the static Mesa 26.3.1 of build.sh, ad-hoc signed. Linux port of the CI recipe (tools/ci/mesa-panfrost-ios.yml.draft stage 5, which
# linked the gs101/JM variant on a macOS runner): Mesa-facing files are compiled exactly like build-test.sh, the ObjC files and the link use
# theos' iPhoneOS 16.5 SDK (it has OpenGLES/IOSurface/Foundation .tbd files; the macOS SDK has no OpenGLES).
# gs101 pieces are replaced by eagl_csf_compat.c (sweet_drm_mali_* and sweet_gl_kernel_import); sweetgl-mali/sweet_drm_mali.c is NOT linked.
# Output: tools/mesa-csf/libsweetgl.dylib. Stage e1 (2026-11-27). Userland only; publication review 2026-11-29 (kernel repo docs/reviews/cheetah-pub-userland-r1.md).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
A=${PIXELIOS_ARTIFACTS:-$HOME/pixelios-artifacts}; M=$A/mesa; B=$M/build-ios; S=$M/src-ios
TC=$A/localbuild/theos/toolchain/linux/iphone/bin
IOS=$A/localbuild/theos/sdks/iPhoneOS16.5.sdk
CC=(/usr/bin/clang-21 -target arm64-apple-ios16.0 -isysroot "$A/localbuild/sdk/MacOSX14.0.sdk" -B "$TC" -Wno-incompatible-sysroot)
ICC=(/usr/bin/clang-21 -target arm64-apple-ios16.0 -isysroot "$IOS" -B "$TC")
INC=(-I"$S/include" -I"$S/src" -I"$B/src" -I"$S/src/gallium/include" -I"$S/src/gallium/auxiliary" -I"$S/src/compiler/nir" -I"$B/src/compiler/nir"
     -I"$S/src/panfrost/darwin_drm" -I"$S/src/mapi" -I"$S/src/mesa")
E=$here/../sweetgl-eagl
GINC=(-DSWEETGL_NO_GET_PARAM -I"$E" -I"$here/../sweetgl-mali" -I"$S/src/gallium/drivers" -I"$S/src/gallium/frontends")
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
O=$M/dylib; rm -rf "$O"; mkdir -p "$O"
# Mesa-facing C (Mesa's own flags and visibility)
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" -o "$O/sweet_drm_csf.o" "$here/sweet_drm_csf.c"
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" "${GINC[@]}" -o "$O/eagl_core.o" "$E/eagl_core.c"
"${CC[@]}" -O2 -Wall -c "${MF[@]}" "${INC[@]}" "${GINC[@]}" -o "$O/eagl_mesa.o" "$E/eagl_mesa.c"
# panfrost-internal probe for the panel twins (writer table by BO); the panfrost driver's own include dirs, as in compile_commands
PF=$(python3 -c '
import json, shlex, sys
for c in json.load(open(sys.argv[1])):
    if c["file"].endswith("gallium/drivers/panfrost/pan_job.c"):
        a = shlex.split(c["command"]); out = []
        for x in a:
            if x.startswith(("-D", "-I")) or x.startswith("-std="):
                out.append(x if not x.startswith("-I") or x[2:].startswith("/") else "-I" + sys.argv[2] + "/" + x[2:])
        print(" ".join(shlex.quote(x) for x in out)); break
' "$B/compile_commands.json" "$B")
eval "PFA=($PF)"
"${CC[@]}" -O2 -Wall -c "${PFA[@]}" "${INC[@]}" -I"$S/src/gallium/drivers/panfrost" -o "$O/pan_writer_probe.o" "$here/pan_writer_probe.c"
# our own files: hidden visibility, only sweetgl_state is exported (dylib_main.m), as in CI
PL=("${ICC[@]}" -O2 -Wall -Wextra -Wno-unused-parameter -fvisibility=hidden -I"$E" -I"$here/../sweetgl-mali")
"${PL[@]}" -c -o "$O/eagl_csf_compat.o" "$here/eagl_csf_compat.c"
"${PL[@]}" -fno-objc-arc -c "$E/eagl_objc.m" -o "$O/eagl_objc.o"
"${PL[@]}" -fno-objc-arc -c "$E/dylib_main.m" -o "$O/dylib_main.o"
for f in gli_table gli_table_gen gli_special; do "${PL[@]}" -std=c11 -c "$E/$f.c" -o "$O/$f.o"; done
printf '_sweetgl_state\n' > "$O/exports.txt"
LIBS=$(find "$B/src" -name '*.a' | grep -v 'gtest\|standalone\|galliumvl\|isaspec\|libloader\|pipe_loader\|libws_null\|libwsw' | sort)
"${ICC[@]}" -fuse-ld="$TC/ld" -dynamiclib -install_name /usr/lib/libsweetgl.dylib -exported_symbols_list "$O/exports.txt" \
	-o "$O/libsweetgl.dylib" "$O"/*.o $LIBS \
	-framework IOKit -framework CoreFoundation -framework Foundation -framework IOSurface -framework OpenGLES -lobjc -lc++ -lz
"$TC/ldid" -S "$O/libsweetgl.dylib"
cp "$O/libsweetgl.dylib" "$here/libsweetgl.dylib"
echo "RESULT: PASS built $here/libsweetgl.dylib ($(stat -c%s "$here/libsweetgl.dylib") bytes)"
