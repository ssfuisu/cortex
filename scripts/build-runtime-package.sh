#!/usr/bin/env bash
# The runtime of Cortex as files for other Android apps (docs/embedding.md, #124):
#
#     scripts/build-runtime-package.sh VERSION OUT.zip ARM64.apk ARMV7.apk
#
# libcortex-exec.so, libcortex-pty.so and libcortex-hook.so are taken from the given APKs of Cortex, so
# they are the ones of that release. libcortex-run.so is built here with the NDK (ANDROID_NDK_HOME, or
# the version of app/build.gradle.kts in the Android SDK). Needs javac and jar for the AAR.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
[ $# -eq 4 ] || { sed -n '2,8s/^# \{0,1\}//p' "$0"; exit 2; }
version=$1 out=$(realpath -m "$2") apk64=$(realpath "$3") apk32=$(realpath "$4")

ndk=${ANDROID_NDK_HOME:-}
if [ -z "$ndk" ]; then
  ndk="${ANDROID_HOME:?set ANDROID_HOME or ANDROID_NDK_HOME}/ndk/$(sed -n 's/.*ndkVersion = "\(.*\)".*/\1/p' "$here/app/build.gradle.kts")"
fi
clang=$ndk/toolchains/llvm/prebuilt/linux-x86_64/bin
[ -x "$clang/clang" ] || { echo "no NDK in $ndk" >&2; exit 1; }

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pkg=$work/cortex-runtime-$version
mkdir -p "$pkg/jniLibs/arm64-v8a" "$pkg/jniLibs/armeabi-v7a" "$work/aar" "$work/classes"

take() { # APK, its file, the file here
  unzip -p "$1" "$2" > "$3"
  [ -s "$3" ] || { echo "$1 has no $2" >&2; exit 1; }
}
build() { # target, the file here
  "$clang/$1-clang" -std=gnu11 -O2 -Wall -Wextra -Werror -fPIE -pie -s -Wl,-z,max-page-size=16384 -Wl,--build-id=sha1 \
    -DCORTEX_VERSION="\"$version\"" -o "$2" "$here/app/src/main/cpp/cortex-run.c"
}
for lib in exec pty; do
  take "$apk64" "lib/arm64-v8a/libcortex-$lib.so" "$pkg/jniLibs/arm64-v8a/libcortex-$lib.so"
  take "$apk32" "lib/armeabi-v7a/libcortex-$lib.so" "$pkg/jniLibs/armeabi-v7a/libcortex-$lib.so"
done
take "$apk64" assets/libcortex-hook-arm64.so "$pkg/jniLibs/arm64-v8a/libcortex-hook.so"
take "$apk32" assets/libcortex-hook-arm.so "$pkg/jniLibs/armeabi-v7a/libcortex-hook.so"
build aarch64-linux-android24 "$pkg/jniLibs/arm64-v8a/libcortex-run.so"
build armv7a-linux-androideabi24 "$pkg/jniLibs/armeabi-v7a/libcortex-run.so"
chmod 755 "$pkg"/jniLibs/*/*.so

# 16 KB pages: every loadable segment of the 64-bit files
for so in "$pkg"/jniLibs/arm64-v8a/*.so; do
  aligns=$(readelf -lW "$so" | awk '$1 == "LOAD" { print $NF }')
  [ -n "$aligns" ] || { echo "$so: not a program or library" >&2; exit 1; }
  for a in $aligns; do
    [ $((a)) -ge 16384 ] || { echo "$so: not aligned for 16 KB pages ($a)" >&2; exit 1; }
  done
done

# The same as an Android library, with the Java class of the terminal's functions
cp -r "$pkg/jniLibs" "$work/aar/jni"
cp "$here/runtime/AndroidManifest.xml" "$work/aar/"
: > "$work/aar/R.txt"
echo '-keep class org.cortex.terminal.pty.PtyNative { native <methods>; }' > "$work/aar/proguard.txt"
javac -nowarn -Xlint:-options --release 8 -d "$work/classes" "$here/runtime/java/org/cortex/terminal/pty/PtyNative.java"
jar --create --file "$work/aar/classes.jar" -C "$work/classes" org
(cd "$work/aar" && zip -qrX "$pkg/cortex-runtime.aar" .)

cp "$here/docs/embedding.md" "$pkg/README.md"
cp "$here/LICENSE" "$pkg/LICENSE"
cp "$here/app/src/main/cpp/zstd/LICENSE" "$pkg/LICENSE.zstd"
cp -r "$here/runtime/java" "$pkg/java"
mkdir -p "$(dirname "$out")"
rm -f "$out"
(cd "$work" && zip -qrX "$out" "cortex-runtime-$version")
unzip -l "$out"
