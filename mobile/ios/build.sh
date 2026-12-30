#!/bin/sh
# Builds the on-device engine for iOS and opens the Xcode project.
# Usage: [TEAM=XXXXXXXXXX] mobile/ios/build.sh [--simulator] [--no-open]
# Steps: check the host and tools -> fetch llama.cpp if missing -> build libdan.a with CMake
# (Xcode generator) -> merge it with llama.cpp/ggml archives into one libdan.a -> write signing
# settings -> open the project. Output goes to mobile/build/ios/<sdk>.
# -e: stop on any error; -u: unset variables are errors.
set -eu

# Prints an error to stderr and aborts.
die() { echo "build.sh: $*" >&2; exit 1; }

# SDK: iphoneos (real device) or iphonesimulator; OPEN: whether to launch Xcode at the end.
SDK=iphoneos
OPEN=1
for arg in "$@"; do
  case "$arg" in
    --simulator) SDK=iphonesimulator ;;
    --no-open) OPEN=0 ;;
    *) die "Usage: [TEAM=XXXXXXXXXX] mobile/ios/build.sh [--simulator] [--no-open]" ;;
  esac
done

# Preconditions: macOS, a working Xcode SDK for the chosen target, and cmake.
[ "$(uname -s)" = Darwin ] || die "The iOS app has to be built on a Mac with Xcode."
command -v xcrun >/dev/null 2>&1 && xcrun --sdk "$SDK" --show-sdk-path >/dev/null 2>&1 ||
  die "Install Xcode and open it once, then run this again."
command -v cmake >/dev/null 2>&1 || die "Missing cmake. Install it with: brew install cmake"

# Resolve absolute paths regardless of the current directory: HERE = mobile/ios,
# MOBILE = mobile, REPO = repository root, OUT = build output.
HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
MOBILE=$(dirname "$HERE")
REPO=$(dirname "$MOBILE")
OUT=$MOBILE/build/ios

# llama.cpp is vendored under vendor/; clone a pinned release (override with LLAMA_TAG) when absent.
LLAMA=$REPO/vendor/llama.cpp
if [ ! -f "$LLAMA/CMakeLists.txt" ]; then
  echo "Fetching llama.cpp..."
  mkdir -p "$REPO/vendor"
  git clone --depth 1 --branch "${LLAMA_TAG:-v1.2.0}" https://github.com/ggml-org/llama.cpp "$LLAMA"
fi

# Device builds are arm64; simulator builds match the Mac's own architecture.
ARCH=arm64
if [ "$SDK" = iphonesimulator ]; then ARCH=$(uname -m); fi
NATIVE=$OUT/native-$SDK
mkdir -p "$OUT/$SDK"
# Configure mobile/engine for iOS 16.4+ with the Xcode generator, then build only the "dan" target.
# Code signing is off here; the app project signs the final bundle.
cmake -S "$MOBILE/engine" -B "$NATIVE" -G Xcode -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$SDK" -DCMAKE_OSX_ARCHITECTURES="$ARCH" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=16.4 -DCMAKE_XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS="$SDK" \
  -DCMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED=NO >/dev/null
cmake --build "$NATIVE" --config Release --target dan -j "$(sysctl -n hw.ncpu)" -- -quiet

# Combine the engine and llama.cpp into one library for Xcode.
# (Xcode puts each static library in a Release-<sdk> subfolder; the Xcode project then only has
# to link this single libdan.a.)
R=Release-$SDK
xcrun libtool -static -o "$OUT/$SDK/libdan.a" "$NATIVE/$R/libdan.a" "$NATIVE/llama/src/$R/libllama.a" \
  "$NATIVE/llama/ggml/src/$R/libggml.a" "$NATIVE/llama/ggml/src/$R/libggml-base.a" \
  "$NATIVE/llama/ggml/src/$R/libggml-cpu.a" 2>/dev/null || die "Could not combine the engine libraries."

# Free Apple accounts need a bundle identifier nobody else uses.
# Writes Signing.xcconfig (consumed by the Xcode project): a random bundle id is generated once and
# reused on later runs; the team id is added when TEAM is given. Re-generated only if the file
# is missing or TEAM is set again.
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
# Opening Xcode is skipped with --no-open (useful in scripts/CI).
if [ "$OPEN" = 1 ]; then open "$HERE/DAN.xcodeproj"; fi
