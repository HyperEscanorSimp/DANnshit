#!/bin/sh
# Builds mobile/build/DAN.apk. Usage: mobile/android/build.sh [--install]
#
# Overview of the pipeline (each stage feeds the next):
#   1. check host tools, find or download the Android SDK, build-tools and NDK;
#   2. fetch llama.cpp and stable-diffusion.cpp sources if they are not already in vendor/;
#   3. cross-compile the chat engine (libdan.so) and the image engine (libdanimg.so) with the NDK;
#   4. assemble an APK by hand (aapt2 for resources, javac + d8 for code, zip for the libraries
#      and the UI page), align it and sign it;
#   5. write update.txt beside the APK for the in-app updater, and optionally install over adb.
# It is deliberately written without Gradle so it needs only command-line tools.
#
# --install also needs adb (platform-tools) and a connected device with USB debugging on.
# Environment overrides: ANDROID_HOME / ANDROID_SDK_ROOT, ABI (default arm64-v8a), LLAMA_TAG,
# DAN_KEYSTORE and DAN_KEYSTORE_PASS.
# -e: stop at the first failing command; -u: treat use of an unset variable as an error.
set -eu

# Print a message to stderr and stop with a failure status.
die() { echo "build.sh: $*" >&2; exit 1; }
# True if a command exists on PATH.
have() { command -v "$1" >/dev/null 2>&1; }

# INSTALL=1 means push the finished APK to a connected phone at the end.
INSTALL=0
case "${1:-}" in
  --install) INSTALL=1 ;;
  '') ;;
  *) die "Usage: mobile/android/build.sh [--install]" ;;
esac

# Locate things relative to this script so it works from any directory. CDPATH is cleared so
# `cd` cannot print or jump somewhere unexpected; pwd -P resolves symlinks.
#   HERE = mobile/android, MOBILE = mobile, REPO = repository root.
HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
MOBILE=$(dirname "$HERE")
REPO=$(dirname "$MOBILE")
# OUT holds all intermediate build files (under mobile/build, which is not committed).
OUT=$MOBILE/build/android
APK=$MOBILE/build/DAN.apk
# Where the SDK and the signing key live if the user has not configured them.
HOME_DIR=${XDG_DATA_HOME:-$HOME/.local/share}/dan-mobile

# Fail early, with install advice, if a needed host tool is missing.
for t in cmake git curl javac keytool zip unzip; do
  have "$t" || die "Missing $t. On Linux Mint: sudo apt install cmake git curl default-jdk zip unzip"
done

# Android SDK
# Use ANDROID_HOME or ANDROID_SDK_ROOT if set; otherwise look in the usual Android Studio
# locations; otherwise fall back to a private SDK under HOME_DIR that is downloaded below.
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
if [ -z "$SDK" ]; then
  for d in "$HOME/Android/Sdk" "$HOME/Library/Android/sdk"; do
    if [ -d "$d" ]; then SDK=$d; break; fi
  done
fi
SDK=${SDK:-$HOME_DIR/android-sdk}
# Pinned versions, so every build uses the same tools: the platform whose android.jar the code
# compiles against, the build-tools (aapt2, d8, zipalign, apksigner) and the NDK compilers.
PLATFORM=android-35
TOOLS=35.0.0
NDK_VER=27.2.12479018
JAR=$SDK/platforms/$PLATFORM/android.jar
BT=$SDK/build-tools/$TOOLS
NDK=$SDK/ndk/$NDK_VER

# If any required SDK piece is missing (adb only matters for --install), install it with
# sdkmanager, first downloading Google's command-line tools if even sdkmanager is absent.
if [ ! -f "$JAR" ] || [ ! -x "$BT/aapt2" ] || [ ! -d "$NDK" ] || { [ "$INSTALL" = 1 ] && [ ! -x "$SDK/platform-tools/adb" ]; }; then
  MGR=$SDK/cmdline-tools/latest/bin/sdkmanager
  if [ ! -x "$MGR" ]; then
    # The download is named per host operating system.
    case "$(uname -s)" in
      Linux) os=linux ;;
      Darwin) os=mac ;;
      *) die "Build on Linux or macOS." ;;
    esac
    echo "Downloading the Android command-line tools into $SDK..."
    mkdir -p "$SDK/cmdline-tools"
    curl -fL --retry 3 -o "$SDK/cmdline-tools.zip" \
      "https://dl.google.com/android/repository/commandlinetools-$os-13114758_latest.zip"
    unzip -q -o "$SDK/cmdline-tools.zip" -d "$SDK/cmdline-tools"
    # sdkmanager expects to live in cmdline-tools/latest, but the zip unpacks to cmdline-tools/cmdline-tools.
    mv "$SDK/cmdline-tools/cmdline-tools" "$SDK/cmdline-tools/latest"
    rm -f "$SDK/cmdline-tools.zip"
  fi
  # sdkmanager asks interactively for licence acceptance; this script does not auto-accept.
  echo "Accept the Android SDK licenses when asked."
  "$MGR" --sdk_root="$SDK" "platforms;$PLATFORM" "build-tools;$TOOLS" "ndk;$NDK_VER" platform-tools
fi

# llama.cpp, shared with the desktop build
# The chat engine compiles against this source tree. A shallow clone of a pinned tag keeps the
# download small; set LLAMA_TAG to try another version.
LLAMA=$REPO/vendor/llama.cpp
if [ ! -f "$LLAMA/CMakeLists.txt" ]; then
  echo "Fetching llama.cpp..."
  mkdir -p "$REPO/vendor"
  git clone --depth 1 --branch "${LLAMA_TAG:-v1.2.0}" https://github.com/ggml-org/llama.cpp "$LLAMA"
fi

# ABI is the CPU architecture to build for; nearly all current phones are arm64-v8a.
ABI=${ABI:-arm64-v8a}
# Parallel compile jobs: Linux nproc, then macOS sysctl, then a safe 2.
JOBS=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)
mkdir -p "$OUT"
# Build the chat engine (target "dan", producing libdan.so) with the NDK toolchain. Android 8
# (API 26) is the minimum. The static C++ runtime avoids depending on a shared one on the phone,
# and -ffunction-sections/-fdata-sections let the linker drop unused code to shrink the library.
# cmake's configure output is hidden; the build output is shown.
cmake -S "$MOBILE/engine" -B "$OUT/native-$ABI" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-26 -DANDROID_STL=c++_static \
  -DCMAKE_C_FLAGS="-ffunction-sections -fdata-sections" -DCMAKE_CXX_FLAGS="-ffunction-sections -fdata-sections" >/dev/null
cmake --build "$OUT/native-$ABI" --target dan -j "$JOBS"

# stable-diffusion.cpp for image generation, the same version the desktop app uses.
# Pinned to an exact release tag. Its ggml dependency is a git submodule, fetched shallowly.
# An incomplete earlier clone (no ggml/CMakeLists.txt) is removed and cloned again.
SD=$REPO/vendor/stable-diffusion.cpp
if [ ! -f "$SD/ggml/CMakeLists.txt" ]; then
  echo "Fetching stable-diffusion.cpp..."
  rm -rf "$SD"
  git clone --depth 1 --branch master-1352-400a530 https://github.com/leejet/stable-diffusion.cpp "$SD"
  git -C "$SD" submodule update --init --depth 1 ggml
fi
# On 64-bit ARM, compile for Armv8.2 with the dot-product and half-precision extensions, which
# makes the matrix maths much faster. This is why ImageEngine.supported() refuses CPUs without them.
ARCH=
if [ "$ABI" = arm64-v8a ]; then ARCH=-DGGML_CPU_ARM_ARCH=armv8.2-a+dotprod+fp16; fi
# Build the image engine (target "danimg", producing libdanimg.so); Android 9 (API 28) minimum.
# $ARCH is deliberately unquoted so an empty value disappears from the command line.
cmake -S "$MOBILE/image" -B "$OUT/image-$ABI" -DCMAKE_BUILD_TYPE=Release $ARCH \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_static \
  -DCMAKE_C_FLAGS="-ffunction-sections -fdata-sections" -DCMAKE_CXX_FLAGS="-ffunction-sections -fdata-sections" >/dev/null
cmake --build "$OUT/image-$ABI" --target danimg -j "$JOBS"

# Assemble the APK in a fresh staging directory PKG:
#   classes/ compiled Java, dex/ the same as Android bytecode, assets/ the UI page,
#   lib/$ABI/ the two native libraries.
PKG=$OUT/pkg
rm -rf "$PKG"
mkdir -p "$PKG/classes" "$PKG/dex" "$PKG/assets" "$PKG/lib/$ABI"
# The whole UI is the single page in mobile/ui; the app loads it from assets (see MainActivity).
cp "$MOBILE/ui/index.html" "$PKG/assets/"
cp "$OUT/native-$ABI/libdan.so" "$OUT/image-$ABI/libdanimg.so" "$PKG/lib/$ABI/"

# Compile resources, then link them with the manifest and assets into a first, code-less APK.
"$BT/aapt2" compile --dir "$HERE/res" -o "$PKG/res.zip"
"$BT/aapt2" link -o "$PKG/unsigned.apk" -I "$JAR" --manifest "$HERE/AndroidManifest.xml" \
  -A "$PKG/assets" "$PKG/res.zip"
# Compile every Java source against the Android API. --release 11 fixes the language level and
# class-file version that d8 accepts; -nowarn and -Xlint:-options keep the output quiet.
find "$HERE/src" -name '*.java' > "$PKG/sources"
javac -nowarn -Xlint:-options --release 11 -cp "$JAR" -d "$PKG/classes" @"$PKG/sources"
# Convert the class files to dex (Android's bytecode) for Android 8 (API 26) and up. The
# unquoted $(find ...) is intentional: it expands to one argument per class file.
# shellcheck disable=SC2046
"$BT/d8" --release --min-api 26 --lib "$JAR" --output "$PKG/dex" $(find "$PKG/classes" -name '*.class')
# Add the code and the native libraries to the APK. The libraries are zipped separately with
# maximum compression from inside PKG so they get the paths lib/ABI/name.so inside the archive.
(cd "$PKG/dex" && zip -q "$PKG/unsigned.apk" classes.dex)
(cd "$PKG" && zip -q -9 "$PKG/unsigned.apk" "lib/$ABI/libdan.so" "lib/$ABI/libdanimg.so")
# Align the archive. -P 16 aligns the native libraries to 16 KiB pages, which devices that use
# 16 KiB memory pages need; 4 is the alignment for everything else. Must be done before signing.
"$BT/zipalign" -f -P 16 4 "$PKG/unsigned.apk" "$PKG/aligned.apk"

# A personal signing key, kept so later builds can update the installed app.
# Android only installs an update signed by the same key as the installed app, so this key is
# created once and reused; losing it means users would have to uninstall before updating.
# The default password protects only a key on your own machine; set DAN_KEYSTORE_PASS to change it.
KEY=${DAN_KEYSTORE:-$HOME_DIR/android.keystore}
DAN_KEYSTORE_PASS=${DAN_KEYSTORE_PASS:-danmobile}
# Exported and passed by name (env:) so the password never appears on a command line.
export DAN_KEYSTORE_PASS
if [ ! -f "$KEY" ]; then
  mkdir -p "$(dirname "$KEY")"
  # umask 077 makes the new key file readable only by the owner; output is hidden.
  (umask 077 && keytool -genkeypair -keystore "$KEY" -storepass:env DAN_KEYSTORE_PASS -keypass:env DAN_KEYSTORE_PASS \
    -alias dan -keyalg RSA -keysize 3072 -validity 10000 -dname "CN=DAN" >/dev/null 2>&1)
fi
"$BT/apksigner" sign --ks "$KEY" --ks-pass env:DAN_KEYSTORE_PASS --out "$APK" "$PKG/aligned.apk"
# apksigner leaves a signature side file that is not needed.
rm -f "$APK.idsig"

# The in-app updater reads this file from beside the published APK.
# One line "versionCode versionName sha256" (the format Update.parse expects), taken from the
# manifest and from the final signed APK, so the checksum matches exactly what gets published.
CODE=$(sed -n 's/.*android:versionCode="\([0-9]*\)".*/\1/p' "$HERE/AndroidManifest.xml")
NAME=$(sed -n 's/.*android:versionName="\([^"]*\)".*/\1/p' "$HERE/AndroidManifest.xml")
echo "$CODE $NAME $(sha256sum "$APK" | cut -d' ' -f1)" > "$(dirname "$APK")/update.txt"

echo "Built $APK"
# With --install, replace the installed app in place (-r keeps its data) on the connected device.
if [ "$INSTALL" = 1 ]; then
  "$SDK/platform-tools/adb" install -r "$APK"
fi
