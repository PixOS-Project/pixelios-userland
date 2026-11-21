#!/bin/bash
# Build sweetcsftest (arm64 iOS) with the local XNU build's iOS toolchain and the macOS SDK (libc only; IOKit via dlopen), as tools/sweetprobe/build.sh.
set -euo pipefail
cd "$(dirname "$0")"
A=${PIXELIOS_ARTIFACTS:-$HOME/pixelios-artifacts}
CCT=${CCT:-$A/localbuild/theos/toolchain/linux/iphone/bin}
SDK=${SDK:-$A/localbuild/sdk/MacOSX14.0.sdk}
"$CCT/clang" -target arm64-apple-ios16.0 -isysroot "$SDK" -undefined dynamic_lookup -O2 -Wall -Wextra -o sweetcsftest sweetcsftest.c
# ad-hoc signature: unsigned binaries get no CS_PLATFORM_BINARY from the kernel's SWEET AMFI (xnu patch 0035 marks every SIGNED binary
# on the root fs), and launchd panics on a non-platform job from its cache ("unexpected exec of non-platform binary", cheetah 2026-11-21)
"$CCT/ldid" -S sweetcsftest
echo "built $(pwd)/sweetcsftest ($(stat -c%s sweetcsftest) bytes)"
