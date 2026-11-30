#!/bin/bash
# Build Mesa 26.3.1 (panfrost/panthor + GL state tracker) as static libraries for iOS arm64 on this Linux host (stage d3 of
# pixelios-kernel device/google/cheetah/docs/GPU-G710-2026-11-21.md). Nothing here is Apple code; the tarball and the trees live in
# ~/pixelios-artifacts/mesa (never in git).
#   1. host tools (mesa_clc, panfrost_compile, vtn_bindgen2) built natively with LLVM 21 + SPIRV-LLVM-Translator 21.1 + libclc 21
#      (apt: meson ninja-build python3-mako python3-ply python3-pycparser bison flex glslang-tools spirv-tools spirv-tools-dev
#      spirv-headers libclang-21-dev libclc-21-dev libllvmspirvlib-21-dev libzstd-dev libdrm-dev)
#   2. the iOS tree = pristine 26.3.1 + 0001-darwin-ios-fake-libdrm-and-kmod-hooks.patch, cross-built with clang-21
#      (-target arm64-apple-ios16.0, macOS 14 SDK, theos ld64, llvm-ar-21); every static library except loader/pipe-loader/vl/tests.
# Do NOT add -Wl,-undefined,dynamic_lookup to the cross file: meson's has_function checks then all pass and Linux-only paths
# (sched_getaffinity, secure_getenv, __builtin_*_overflow_p) get compiled. It belongs to the final dylib link only.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
A=${PIXELIOS_ARTIFACTS:-$HOME/pixelios-artifacts}; M=$A/mesa; V=26.3.1
SHA=4e4e438eac7b840a9383988cbb7c08dad8041da544b9319fc26d319fa7348961
mkdir -p "$M" && cd "$M"
[ -f mesa-$V.tar.xz ] || curl -sSfL -o mesa-$V.tar.xz https://archive.mesa3d.org/mesa-$V.tar.xz
echo "$SHA  mesa-$V.tar.xz" | sha256sum -c -
[ -d mesa-$V ] || tar -xJf mesa-$V.tar.xz
if [ ! -x build-host/src/panfrost/clc/panfrost_compile ]; then
	(cd mesa-$V && meson setup ../build-host --prefix="$M/host-tools" -Dbuildtype=release -Dgallium-drivers=panfrost -Dvulkan-drivers= -Dplatforms= \
		-Dglx=disabled -Degl=disabled -Dgles1=disabled -Dgles2=disabled -Dopengl=false -Dgbm=disabled -Dllvm=enabled -Dmesa-clc=enabled \
		-Dinstall-mesa-clc=true -Dprecomp-compiler=enabled -Dinstall-precomp-compiler=true -Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=enabled)
	ninja -C build-host src/compiler/clc/mesa_clc src/panfrost/clc/panfrost_compile src/compiler/spirv/vtn_bindgen2
fi
mkdir -p host-bin && ln -sf "$M"/build-host/src/compiler/clc/mesa_clc "$M"/build-host/src/panfrost/clc/panfrost_compile "$M"/build-host/src/compiler/spirv/vtn_bindgen2 host-bin/
if [ ! -d src-ios ]; then
	cp -a mesa-$V src-ios && (cd src-ios && git init -q && git add -A && git -c user.name=pixos -c user.email=pixos@localhost commit -qm "mesa $V pristine" &&
		git apply "$here"/0001-darwin-ios-fake-libdrm-and-kmod-hooks.patch && git add -A && git -c user.name=pixos -c user.email=pixos@localhost commit -qm darwin &&
		git apply "$here"/0002-panfrost-model-Mali-G710.patch && git add -A && git -c user.name=pixos -c user.email=pixos@localhost commit -qm g710 &&
		git apply "$here"/0003-panfrost-disk-cache-macho-uuid.patch && git add -A && git -c user.name=pixos -c user.email=pixos@localhost commit -qm diskcache)
fi
mkdir -p cross && sed "s#@ARTIFACTS@#$A#g" "$here"/ios-arm64.ini.in > cross/ios-arm64.ini
[ -f build-ios/build.ninja ] || (cd src-ios && PATH="$M/host-bin:$PATH" meson setup ../build-ios --cross-file ../cross/ios-arm64.ini -Ddarwin-drm=true \
	-Dbuildtype=debugoptimized -Ddefault_library=static -Dgallium-drivers=panfrost -Dvulkan-drivers= -Dplatforms= -Dglx=disabled -Degl=disabled \
	-Dgles1=disabled -Dgles2=enabled -Dopengl=true -Dgbm=disabled -Dllvm=disabled -Dshared-glapi=disabled -Dmesa-clc=system -Dprecomp-compiler=system \
	-Dvalgrind=disabled -Dlibunwind=disabled -Dzstd=disabled -Dexpat=disabled -Dshader-cache=enabled)
# shader-cache: pan_disk_cache.c asserted on an ELF build-id note, which a Mach-O has none of (observed: SIGABRT in panfrost_disk_cache_init, run csf9);
# 0003 keys the cache by the image's LC_UUID instead (cheetah 2026-11-27). The cache directory comes from MESA_SHADER_CACHE_DIR (sweetenv).
(cd build-ios && meson configure -Dshader-cache=enabled -Db_ndebug=true >/dev/null)   # 2026-11-28: no Mesa asserts in the per-draw path (stutter)
T=$(ninja -C build-ios -t targets all | grep -E '\.a: ' | sed 's/: .*//' | grep -v 'gtest\|standalone\|galliumvl\|isaspec\|libloader\|pipe_loader')
PATH="$M/host-bin:$PATH" ninja -C build-ios $T
echo "RESULT: PASS mesa $V iOS static libraries in $M/build-ios"
