#!/bin/sh
# Builds the on-device engine for iOS and opens the Xcode project.
# Usage: [TEAM=XXXXXXXXXX] mobile/ios/build.sh [--simulator] [--no-open]
set -eu

die() { echo "build.sh: $*" >&2; exit 1; }

SDK=iphoneos
OPEN=1
for arg in "$@"; do
  case "$arg" in
    --simulator) SDK=iphonesimulator ;;
    --no-open) OPEN=0 ;;
    *) die "Usage: [TEAM=XXXXXXXXXX] mobile/ios/build.sh [--simulator] [--no-open]" ;;
  esac
done

[ "$(uname -s)" = Darwin ] || die "The iOS app has to be built on a Mac with Xcode."
command -v xcrun >/dev/null 2>&1 && xcrun --sdk "$SDK" --show-sdk-path >/dev/null 2>&1 ||
  die "Install Xcode and open it once, then run this again."
command -v cmake >/dev/null 2>&1 || die "Missing cmake. Install it with: brew install cmake"

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
MOBILE=$(dirname "$HERE")
REPO=$(dirname "$MOBILE")
OUT=$MOBILE/build/ios

LLAMA=$REPO/vendor/llama.cpp
if [ ! -f "$LLAMA/CMakeLists.txt" ]; then
  echo "Fetching llama.cpp..."
  mkdir -p "$REPO/vendor"
  git clone --depth 1 --branch "${LLAMA_TAG:-v1.2.0}" https://github.com/ggml-org/llama.cpp "$LLAMA"
fi

ARCH=arm64
if [ "$SDK" = iphonesimulator ]; then ARCH=$(uname -m); fi
NATIVE=$OUT/native-$SDK
mkdir -p "$OUT/$SDK"
cmake -S "$MOBILE/engine" -B "$NATIVE" -G Xcode -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$SDK" -DCMAKE_OSX_ARCHITECTURES="$ARCH" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=16.4 -DCMAKE_XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS="$SDK" \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO >/dev/null
cmake --build "$NATIVE" --config Release --target dan -j "$(sysctl -n hw.ncpu)" -- -quiet

# Combine the engine and llama.cpp into one library for Xcode.
R=Release-$SDK
xcrun libtool -static -o "$OUT/$SDK/libdan.a" "$NATIVE/$R/libdan.a" "$NATIVE/llama/src/$R/libllama.a" \
  "$NATIVE/llama/ggml/src/$R/libggml.a" "$NATIVE/llama/ggml/src/$R/libggml-base.a" \
  "$NATIVE/llama/ggml/src/$R/libggml-cpu.a" 2>/dev/null || die "Could not combine the engine libraries."

# Free Apple accounts need a bundle identifier nobody else uses.
SIGN=$OUT/Signing.xcconfig
if [ ! -f "$SIGN" ] || [ -n "${TEAM:-}" ]; then
  ID=$(sed -n 's/^PRODUCT_BUNDLE_IDENTIFIER = //p' "$SIGN" 2>/dev/null || true)
  [ -n "$ID" ] || ID=app.dan.mobile.$(od -An -N4 -tx1 /dev/urandom | tr -d ' \n')
  {
    echo "PRODUCT_BUNDLE_IDENTIFIER = $ID"
    if [ -n "${TEAM:-}" ]; then echo "DEVELOPMENT_TEAM = $TEAM"; fi
  } > "$SIGN"
fi

echo "The iOS engine is ready in $OUT/$SDK."
if [ "$OPEN" = 1 ]; then open "$HERE/DAN.xcodeproj"; fi
