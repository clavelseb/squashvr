#!/usr/bin/env bash
# Squash VR native shell: the Quest app (an APK), from the built game page.
#   build_android.sh <deps (fetch_deps.sh)> <the built page> <out dir> [version code]
# Needs the Android SDK and NDK (ANDROID_HOME, ANDROID_NDK_LATEST_HOME or ANDROID_NDK_HOME), as on GitHub's runners.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="$(cd "$1" && pwd)"; PAGE="$2"; OUT="$3"; VCODE="${4:-1}"
NDK="${ANDROID_NDK_LATEST_HOME:-${ANDROID_NDK_HOME:-}}"
[ -d "$NDK" ] || { echo "no Android NDK"; exit 1; }
BT="$ANDROID_HOME/build-tools/$(ls "$ANDROID_HOME/build-tools" | sort -V | tail -1)"
PLAT="$ANDROID_HOME/platforms/$(ls "$ANDROID_HOME/platforms" | sort -V | tail -1)"
echo "NDK: $NDK"; echo "build tools: $BT"; echo "platform: $PLAT"
mkdir -p "$OUT"; OUT="$(cd "$OUT" && pwd)"
B="$OUT/build"; STAGE="$OUT/stage"; rm -rf "$STAGE"; mkdir -p "$B" "$STAGE/lib/arm64-v8a" "$STAGE/assets/js" "$STAGE/assets/fonts" "$STAGE/assets/v8" "$STAGE/assets/licenses"

# the native library
cmake -S "$HERE/android" -B "$B" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_shared \
  -DSHELL_DEPS="$DEPS" -DV8_DIR="$DEPS/v8android"
cmake --build "$B" --target squashvr openxr_loader -j "$(nproc)"
LLVM="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
cp "$B/libsquashvr.so" "$STAGE/lib/arm64-v8a/"
cp "$(find "$B" -name libopenxr_loader.so | head -1)" "$STAGE/lib/arm64-v8a/"
cp "$DEPS/v8android/libv8android.so" "$STAGE/lib/arm64-v8a/"
cp "$LLVM/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$STAGE/lib/arm64-v8a/"
"$LLVM/bin/llvm-strip" --strip-unneeded "$STAGE/lib/arm64-v8a/libsquashvr.so" "$STAGE/lib/arm64-v8a/libopenxr_loader.so"
ls -la "$STAGE/lib/arm64-v8a"

# the assets: the game, the browser it expects, fonts, V8's snapshot, licenses
node "$HERE/tools/game_js.mjs" "$PAGE" "$STAGE/assets/game.js"
cp "$HERE/js/prelude.js" "$HERE/js/worker_prelude.js" "$STAGE/assets/js/"
cp "$DEPS/fonts/"*.otf "$STAGE/assets/fonts/"
cp "$DEPS/v8android/snapshot_blob.bin" "$STAGE/assets/v8/"
cp "$HERE/NOTICE.md" "$STAGE/assets/licenses/"
cp "$DEPS/fonts/Inter-LICENSE.txt" "$STAGE/assets/licenses/Inter-OFL.txt"
cp "$DEPS/plutovg/LICENSE" "$STAGE/assets/licenses/plutovg-MIT.txt"
cp "$DEPS/opus/COPYING" "$STAGE/assets/licenses/opus-BSD.txt"
cp "$DEPS/OpenXR-SDK/LICENSE" "$STAGE/assets/licenses/openxr-loader-Apache-2.0.txt"

# the APK: manifest and assets, native libraries, aligned, signed with the test key
APK="$OUT/squashvr-native-test.apk"
base64 -d "$HERE/android/test-key.p12.b64" > "$OUT/test-key.p12"
"$BT/aapt2" link -o "$OUT/base.apk" -I "$PLAT/android.jar" --manifest "$HERE/android/AndroidManifest.xml" -A "$STAGE/assets" \
  --min-sdk-version 29 --target-sdk-version 32 --version-code "$VCODE" --version-name "0.1-native-test.$VCODE" --replace-version
(cd "$STAGE" && zip -q -r "$OUT/base.apk" lib)
"$BT/zipalign" -p -f 4 "$OUT/base.apk" "$OUT/aligned.apk"
"$BT/apksigner" sign --ks "$OUT/test-key.p12" --ks-type PKCS12 --ks-pass pass:squashvr-test --key-pass pass:squashvr-test --out "$APK" "$OUT/aligned.apk"
"$BT/apksigner" verify "$APK"
rm -f "$OUT/base.apk" "$OUT/aligned.apk"
ls -la "$APK"
