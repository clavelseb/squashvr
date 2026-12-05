#!/usr/bin/env bash
# Squash VR native shell: the dependencies, at the versions the shell is tested with, into $1 (default ../deps).
#   plutovg (2D canvas), libopus (sound decoding), the OpenXR SDK (loader and headers), the EGL and OpenGL ES
#   registries (headers), and V8 for Android (npm: v8-android-jit, V8 10.0 with its JIT).
set -euo pipefail
SHELL_DIR="$(cd "$(dirname "$0")/.." && pwd)"
DEPS="${1:-$(cd "$(dirname "$0")/../.." && pwd)/deps}"
mkdir -p "$DEPS"
cd "$DEPS"
get() {   # get <dir> <repo> <commit>
  if [ ! -d "$1/.git" ]; then git clone -q "$2" "$1"; fi
  git -C "$1" fetch -q --depth 1 origin "$3" 2>/dev/null || git -C "$1" fetch -q origin
  git -C "$1" -c advice.detachedHead=false checkout -q "$3"
  echo "$1 at $(git -C "$1" rev-parse --short HEAD)"
}
get plutovg https://github.com/sammycage/plutovg.git 557a81886f082cd57532cab0a9880e8393ecf52c
get opus https://github.com/xiph/opus.git ddbe48383984d56acd9e1ab6a090c54ca6b735a6
get OpenXR-SDK https://github.com/KhronosGroup/OpenXR-SDK.git 24a1f2b92d212501a2b1b8d30ffd53abf55fcfa8
get EGL-Registry https://github.com/KhronosGroup/EGL-Registry.git aa39a34729e6d20b0b982e279c351976a5c91075
get OpenGL-Registry https://github.com/KhronosGroup/OpenGL-Registry.git 6af574a14089ccfee87efe230ebcdd8742859813
# Inter (the menus' font): Ubuntu's fonts-inter package (4.0), the files the shell was tested with
if [ ! -f fonts/Inter-Regular.otf ]; then
  F=/usr/share/fonts/opentype/inter
  [ -f "$F/Inter-Regular.otf" ] || { echo "Inter: install the fonts-inter package (apt)"; exit 1; }
  mkdir -p fonts
  for w in Regular Medium SemiBold Bold ExtraBold Black; do cp "$F/Inter-$w.otf" fonts/; done
  cp /usr/share/doc/fonts-inter/copyright fonts/Inter-LICENSE.txt
  echo "Inter: $(sha256sum fonts/Inter-Regular.otf | cut -c1-16) (tested: be6d709dcb730dda)"
fi
mkdir -p "$SHELL_DIR/assets/fonts" && cp -n fonts/*.otf "$SHELL_DIR/assets/fonts/" 2>/dev/null || true
if [ ! -f v8android/libv8android.so ]; then
  rm -rf v8pkg v8android && mkdir -p v8pkg v8android
  (cd v8pkg && npm pack -q v8-android-jit@11.1000.4 >/dev/null && tar xzf v8-android-jit-11.1000.4.tgz)
  cp -r v8pkg/package/dist/include v8android/include
  cp v8pkg/package/dist/snapshot_blob/arm64-v8a/snapshot_blob.bin v8android/
  (cd v8pkg && unzip -q -o package/dist/org/chromium/v8-android/11.1000.4/v8-android-11.1000.4.aar 'jni/arm64-v8a/*' -d aar)
  cp v8pkg/aar/jni/arm64-v8a/libv8android.so v8android/
  echo "V8 for Android: $(grep -m1 'define V8_MAJOR_VERSION' v8android/include/v8-version.h | awk '{print $3}').$(grep -m1 'define V8_MINOR_VERSION' v8android/include/v8-version.h | awk '{print $3}')"
fi
