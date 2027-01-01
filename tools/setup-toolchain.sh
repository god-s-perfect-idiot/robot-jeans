#!/bin/bash
# Downloads the build tools into a disk image under .toolchain/ (macOS only; about 5 GB).
# The image is needed because the NDK uses symlinks and case-sensitive names, which the project
# drive may not support. The Android SDK (platform 35, build-tools 35.0.0) and a JDK must already
# be installed.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=/Volumes/rjtools
mkdir -p "$ROOT/.toolchain"
[ -f "$ROOT/.toolchain/tools.sparseimage" ] ||
    hdiutil create -type SPARSE -fs "Case-sensitive APFS" -size 30g -volname rjtools \
        "$ROOT/.toolchain/tools.sparseimage"
[ -d "$T" ] || hdiutil attach "$ROOT/.toolchain/tools.sparseimage" >/dev/null
mkdir -p "$T/dl" "$T/tmp" "$T/cmake"
cd "$T/dl"

fetch() {  # url file algorithm checksum
    [ -f "$2" ] || curl -fL --retry 5 -o "$2" "$1/$2"
    echo "$4  $2" | shasum -a "$3" -c -
}
GOOGLE=https://dl.google.com/android/repository
fetch $GOOGLE android-ndk-r27d-darwin.zip 1 2970926d705988f79baa9b04c51b4f7914dd8c56
fetch $GOOGLE cmake-3.31.6-darwin.zip 1 78c3bf819d7bf6144783aeef06c5f9cbd3f8f5a9
fetch https://archives.boost.io/release/1.88.0/source boost_1_88_0.tar.bz2 256 \
    46d9d2c06637b219270877c9e16155cbd015b6dc84349af064c088e9b5b12f7b

[ -d "$T/android-ndk-r27d" ] || unzip -q android-ndk-r27d-darwin.zip -d "$T"
[ -x "$T/cmake/bin/cmake" ] || unzip -q cmake-3.31.6-darwin.zip -d "$T/cmake"
[ -d "$T/boost_1_88_0" ] || tar -xjf boost_1_88_0.tar.bz2 -C "$T" boost_1_88_0/boost

DYNARMIC=a46601580d5512d324104f985b5f0209dc980ddc
if [ ! -d "$T/dynarmic" ]; then
    git clone https://github.com/azahar-emu/dynarmic.git "$T/dynarmic"
    git -C "$T/dynarmic" checkout -q $DYNARMIC
    git -C "$T/dynarmic" submodule update --init --recursive
fi
echo "toolchain ready in $T"
