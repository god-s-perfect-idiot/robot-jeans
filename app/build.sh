#!/bin/bash
# Builds Robot Jeans: the Android app, the Mac command-line runner and our test program. Usage: ./build.sh [guest|host|apk|all]
# All tools, caches and intermediates live in the disk image on samdisk.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(dirname "$HERE")
T=/Volumes/rjtools
[ -d "$T" ] || hdiutil attach "$ROOT/.toolchain/tools.sparseimage" >/dev/null
export TMPDIR=$T/tmp

NDK=$T/android-ndk-r27d
LLVM=$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin
CMAKE=$T/cmake/bin/cmake
SDK=${ANDROID_HOME:-$HOME/Library/Android/sdk}   # existing install, read only
BT=$SDK/build-tools/35.0.0
PLATFORM=$SDK/platforms/android-35/android.jar
OUT=$T/build-robotjeans
mkdir -p "$OUT" "$HERE/out"

COMMON=(-G Ninja -DCMAKE_MAKE_PROGRAM="$T/cmake/bin/ninja" -DCMAKE_BUILD_TYPE=Release
        -DDYNARMIC_DIR="$T/dynarmic" -DBoost_INCLUDE_DIR="$T/boost_1_88_0"
        -DCMAKE_POLICY_DEFAULT_CMP0167=OLD)

guest() {
    "$LLVM/clang" --target=thumbv7-pc-windows-msvc -O2 -ffreestanding -fno-builtin -fno-stack-protector \
        -c "$ROOT/testing/programs/hello.c" -o "$OUT/hello.obj"
    "$LLVM/llvm-dlltool" -m arm -d "$ROOT/testing/programs/ntdll.def" -l "$OUT/ntdll.lib"
    "$LLVM/lld-link" /machine:arm /subsystem:native /entry:NtProcessStartup /nodefaultlib \
        /base:0x400000 /out:"$OUT/hello.exe" "$OUT/hello.obj" "$OUT/ntdll.lib"
    "$LLVM/clang" --target=thumbv7-pc-windows-msvc -O2 -ffreestanding -fno-builtin -fno-stack-protector \
        -c "$ROOT/testing/programs/draw.c" -o "$OUT/draw.obj"
    "$LLVM/llvm-dlltool" -m arm -d "$ROOT/testing/programs/gdi32.def" -l "$OUT/gdi32.lib"
    "$LLVM/lld-link" /machine:arm /subsystem:windows /entry:NtProcessStartup /nodefaultlib \
        /base:0x400000 /out:"$OUT/draw.exe" "$OUT/draw.obj" "$OUT/ntdll.lib" "$OUT/gdi32.lib"
    "$LLVM/clang" --target=thumbv7-pc-windows-msvc -O2 -ffreestanding -fno-builtin -fno-stack-protector \
        -c "$ROOT/testing/programs/gpu.c" -o "$OUT/gpu.obj"
    "$LLVM/llvm-dlltool" -m arm -d "$ROOT/testing/programs/d3d11.def" -l "$OUT/d3d11.lib"
    "$LLVM/llvm-dlltool" -m arm -d "$ROOT/testing/programs/minuser.def" -l "$OUT/minuser.lib"
    "$LLVM/lld-link" /machine:arm /subsystem:windows /entry:NtProcessStartup /nodefaultlib \
        /base:0x400000 /out:"$OUT/gpu.exe" "$OUT/gpu.obj" "$OUT/ntdll.lib" "$OUT/d3d11.lib" "$OUT/minuser.lib"
    "$LLVM/clang" --target=thumbv7-pc-windows-msvc -O2 -ffreestanding -fno-builtin -fno-stack-protector \
        -c "$ROOT/testing/programs/rjumd.c" -o "$OUT/rjumd.obj"
    "$LLVM/lld-link" /machine:arm /dll /noentry /nodefaultlib /def:"$ROOT/testing/programs/rjumd.def" \
        /out:"$OUT/rjumd.dll" "$OUT/rjumd.obj" "$OUT/ntdll.lib"
}

host() {
    guest
    "$CMAKE" -S "$HERE" -B "$OUT/host" "${COMMON[@]}" >"$OUT/host-configure.log"
    "$CMAKE" --build "$OUT/host" --target rjrun
}

apk() {
    guest
    "$CMAKE" -S "$HERE" -B "$OUT/android" "${COMMON[@]}" \
        -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static \
        -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=BOTH >"$OUT/android-configure.log"
    "$CMAKE" --build "$OUT/android" --target robotjeans

    local A=$OUT/apk
    rm -rf "$A"
    mkdir -p "$A/assets" "$A/lib/arm64-v8a" "$A/classes" "$A/dex"
    cp "$OUT/hello.exe" "$OUT/draw.exe" "$OUT/gpu.exe" "$OUT/rjumd.dll" "$A/assets/"
    "$LLVM/llvm-strip" "$OUT/android/librobotjeans.so" -o "$A/lib/arm64-v8a/librobotjeans.so"
    # samdisk is ExFAT: skip macOS "._" files.
    find "$HERE/java" -name '*.java' ! -name '._*' -print0 |
        xargs -0 javac --release 11 -classpath "$PLATFORM" -d "$A/classes"
    find "$A/classes" -name '*.class' -print0 |
        xargs -0 "$BT/d8" --min-api 29 --lib "$PLATFORM" --output "$A/dex"
    cp "$HERE/AndroidManifest.xml" "$A/AndroidManifest.xml"
    "$BT/aapt2" link -o "$A/base.apk" -I "$PLATFORM" --manifest "$A/AndroidManifest.xml" -A "$A/assets"
    (cd "$A" && cp dex/classes.dex . && zip -q base.apk classes.dex lib/arm64-v8a/librobotjeans.so)
    "$BT/zipalign" -f -p 4 "$A/base.apk" "$A/aligned.apk"
    # A throwaway key for local test installs only.
    [ -f "$T/debug.keystore" ] || keytool -genkeypair -keystore "$T/debug.keystore" -alias debug \
        -storepass android -keypass android -keyalg RSA -keysize 2048 -validity 10000 \
        -dname "CN=Robot Jeans Debug"
    "$BT/apksigner" sign --ks "$T/debug.keystore" --ks-pass pass:android \
        --out "$HERE/out/robotjeans.apk" "$A/aligned.apk"
    echo "built $HERE/out/robotjeans.apk"
}

case "${1:-all}" in
    guest) guest ;;
    host) host ;;
    apk) apk ;;
    all) host; apk ;;
    *) echo "usage: $0 [guest|host|apk|all]" >&2; exit 2 ;;
esac
