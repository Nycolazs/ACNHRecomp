#!/bin/bash
# libvpx (BSD 3-clause) for the Android app, its VP8 and VP9 decoders only: the game's movies (ACNH's opening and the
# flight to the island, runtime/src/hle_movie.cpp) are black without it. A pinned release, checked against its SHA-256,
# built as a static library with the NDK, where CMakeLists.txt looks for it (NX_VPX_ANDROID).
#
# usage: tools/build_libvpx_android.sh     -> private/third_party/libvpx-android/{include,lib/libvpx.a,LICENSE,PATENTS}
#   (the new library is used by tools/build_android.sh's next build; already built: nothing is done)
#   needs: the Android NDK (as tools/build_android.sh), curl, make and perl
cd "$(dirname "$0")/.." || exit 1
set -e
VERSION=1.17.0
SHA256=1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a
DEST=$PWD/private/third_party/libvpx-android
if [ -f "$DEST/lib/libvpx.a" ] && [ "$(cat "$DEST/version.txt" 2>/dev/null)" = "$VERSION" ]; then
  echo "libvpx $VERSION is in $DEST"
  exit 0
fi
if [ "$(uname)" = Darwin ]; then HOST=darwin-x86_64; DEF_SDK=$HOME/Library/Android/sdk; else HOST=linux-x86_64; DEF_SDK=$HOME/Android/Sdk; fi
NDK=${ANDROID_SDK_ROOT:-${ANDROID_HOME:-$DEF_SDK}}/ndk/28.2.13676358
TC=$NDK/toolchains/llvm/prebuilt/$HOST/bin
[ -x "$TC/aarch64-linux-android29-clang" ] || { echo "NDK not found: $NDK"; exit 1; }
for tool in curl make perl; do
  command -v $tool >/dev/null || { echo "$tool not found: libvpx is built with it"; exit 1; }
done

mkdir -p private/third_party
WORK=$(mktemp -d "$PWD/private/third_party/libvpx-build.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
URL=https://github.com/webmproject/libvpx/archive/refs/tags/v$VERSION.tar.gz
echo "== downloading $URL"
curl -fsSL --retry 2 -o "$WORK/libvpx.tar.gz" "$URL"
if command -v sha256sum >/dev/null; then GOT=$(sha256sum "$WORK/libvpx.tar.gz"); else GOT=$(shasum -a 256 "$WORK/libvpx.tar.gz"); fi
if [ "${GOT%% *}" != "$SHA256" ]; then
  echo "$URL: SHA-256 ${GOT%% *}, expected $SHA256 (a damaged or changed download): not built"
  exit 1
fi
tar -xzf "$WORK/libvpx.tar.gz" -C "$WORK"

echo "== building libvpx $VERSION (decoders only)"
LOG=$PWD/private/third_party/libvpx-android.log
mkdir "$WORK/build"
(  # (chained: bash ignores set -e in a command that || follows)
  # Which NEON code runs (dot product, i8mm) is chosen on the phone (runtime CPU detection, on by default).
  export CC=$TC/aarch64-linux-android29-clang CXX=$TC/aarch64-linux-android29-clang++
  export LD=$CXX AS=$CC AR=$TC/llvm-ar NM=$TC/llvm-nm STRIP=$TC/llvm-strip
  cd "$WORK/build" &&
  "../libvpx-$VERSION/configure" --target=arm64-android-gcc --prefix="$WORK/out" --enable-pic \
    --enable-static --disable-shared --disable-vp8-encoder --disable-vp9-encoder --disable-examples --disable-tools \
    --disable-docs --disable-unit-tests --disable-webm-io --disable-libyuv &&
  make -j"$(getconf _NPROCESSORS_ONLN)" &&
  make install
) > "$LOG" 2>&1 || { tail -20 "$LOG"; echo "libvpx did not build (log: $LOG)"; exit 1; }
[ -f "$WORK/out/lib/libvpx.a" ] || { echo "libvpx did not build: no libvpx.a (log: $LOG)"; exit 1; }
cp "$WORK/libvpx-$VERSION/LICENSE" "$WORK/libvpx-$VERSION/PATENTS" "$WORK/out/"
echo "$VERSION" > "$WORK/out/version.txt"
rm -rf "$DEST"
mv "$WORK/out" "$DEST"
ls -la "$DEST/lib/libvpx.a"
