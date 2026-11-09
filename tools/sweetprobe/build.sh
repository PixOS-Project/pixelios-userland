#!/bin/bash
# Rebuild sweetprobe.dylib (arm64 iOS) from probe.c.
# Uses the local XNU build's iOS toolchain and macOS SDK: the probe only calls libc, the ObjC
# runtime and dlopen/dlsym, so no iOS SDK headers are needed. Undefined symbols are bound at
# runtime by dyld inside the target process.
set -euo pipefail
cd "$(dirname "$0")"
A=${PIXELIOS_ARTIFACTS:-$HOME/pixelios-artifacts}
CCT=${CCT:-$A/localbuild/theos/toolchain/linux/iphone/bin}
SDK=${SDK:-$A/localbuild/sdk/MacOSX14.0.sdk}
"$CCT/clang" -target arm64-apple-ios16.0 -isysroot "$SDK" -dynamiclib \
	-undefined dynamic_lookup -O2 -o sweetprobe.dylib probe.c
echo "built $(pwd)/sweetprobe.dylib ($(stat -c%s sweetprobe.dylib) bytes)"
