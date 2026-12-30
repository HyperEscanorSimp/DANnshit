#!/bin/sh
# Builds mobile/build/DAN.apk. Usage: mobile/android/build.sh [--install]
set -eu

die() { echo "build.sh: $*" >&2; exit 1; }
have() { command -v "$1" >/dev/null 2>&1; }

INSTALL=0
case "${1:-}" in
  --install) INSTALL=1 ;;
  '') ;;
  *) die "Usage: mobile/android/build.sh [--install]" ;;
esac

HERE=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
MOBILE=$(dirname "$HERE")
REPO=$(dirname "$MOBILE")
OUT=$MOBILE/build/android
APK=$MOBILE/build/DAN.apk
HOME_DIR=${XDG_DATA_HOME:-$HOME/.local/share}/dan-mobile

for t in cmake git curl javac keytool zip unzip; do
  have "$t" || die "Missing $t. On Linux Mint: sudo apt install cmake git curl default-jdk zip unzip"
done

# Android SDK
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
if [ -z "$SDK" ]; then
  for d in "$HOME/Android/Sdk" "$HOME/Library/Android/sdk"; do
    if [ -d "$d" ]; then SDK=$d; break; fi
  done
fi
SDK=${SDK:-$HOME_DIR/android-sdk}
PLATFORM=android-35
TOOLS=35.0.0
NDK_VER=27.2.12479018
JAR=$SDK/platforms/$PLATFORM/android.jar
BT=$SDK/build-tools/$TOOLS
NDK=$SDK/ndk/$NDK_VER

if [ ! -f "$JAR" ] || [ ! -x "$BT/aapt2" ] || [ ! -d "$NDK" ] || { [ "$INSTALL" = 1 ] && [ ! -x "$SDK/platform-tools/adb" ]; }; then
  MGR=$SDK/cmdline-tools/latest/bin/sdkmanager
  if [ ! -x "$MGR" ]; then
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
    mv "$SDK/cmdline-tools/cmdline-tools" "$SDK/cmdline-tools/latest"
    rm -f "$SDK/cmdline-tools.zip"
  fi
  echo "Accept the Android SDK licenses when asked."
  "$MGR" --sdk_root="$SDK" "platforms;$PLATFORM" "build-tools;$TOOLS" "ndk;$NDK_VER" platform-tools
fi

# llama.cpp, shared with the desktop build
LLAMA=$REPO/vendor/llama.cpp
if [ ! -f "$LLAMA/CMakeLists.txt" ]; then
  echo "Fetching llama.cpp..."
  mkdir -p "$REPO/vendor"
  git clone --depth 1 --branch "${LLAMA_TAG:-v1.2.0}" https://github.com/ggml-org/llama.cpp "$LLAMA"
fi

ABI=${ABI:-arm64-v8a}
JOBS=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)
mkdir -p "$OUT"
cmake -S "$MOBILE/engine" -B "$OUT/native-$ABI" -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-26 -DANDROID_STL=c++_static \
  -DCMAKE_C_FLAGS="-ffunction-sections -fdata-sections" -DCMAKE_CXX_FLAGS="-ffunction-sections -fdata-sections" >/dev/null
cmake --build "$OUT/native-$ABI" --target dan -j "$JOBS"

# stable-diffusion.cpp for image generation, the same version the desktop app uses.
SD=$REPO/vendor/stable-diffusion.cpp
if [ ! -f "$SD/ggml/CMakeLists.txt" ]; then
  echo "Fetching stable-diffusion.cpp..."
  rm -rf "$SD"
  git clone --depth 1 --branch master-1352-400a530 https://github.com/leejet/stable-diffusion.cpp "$SD"
  git -C "$SD" submodule update --init --depth 1 ggml
fi
ARCH=
if [ "$ABI" = arm64-v8a ]; then ARCH=-DGGML_CPU_ARM_ARCH=armv8.2-a+dotprod+fp16; fi
cmake -S "$MOBILE/image" -B "$OUT/image-$ABI" -DCMAKE_BUILD_TYPE=Release $ARCH \
  -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM=android-28 -DANDROID_STL=c++_static \
  -DCMAKE_C_FLAGS="-ffunction-sections -fdata-sections" -DCMAKE_CXX_FLAGS="-ffunction-sections -fdata-sections" >/dev/null
cmake --build "$OUT/image-$ABI" --target danimg -j "$JOBS"

PKG=$OUT/pkg
rm -rf "$PKG"
mkdir -p "$PKG/classes" "$PKG/dex" "$PKG/assets" "$PKG/lib/$ABI"
cp "$MOBILE/ui/index.html" "$PKG/assets/"
cp "$OUT/native-$ABI/libdan.so" "$OUT/image-$ABI/libdanimg.so" "$PKG/lib/$ABI/"

"$BT/aapt2" compile --dir "$HERE/res" -o "$PKG/res.zip"
"$BT/aapt2" link -o "$PKG/unsigned.apk" -I "$JAR" --manifest "$HERE/AndroidManifest.xml" \
  -A "$PKG/assets" "$PKG/res.zip"
find "$HERE/src" -name '*.java' > "$PKG/sources"
javac -nowarn -Xlint:-options --release 11 -cp "$JAR" -d "$PKG/classes" @"$PKG/sources"
# shellcheck disable=SC2046
"$BT/d8" --release --min-api 26 --lib "$JAR" --output "$PKG/dex" $(find "$PKG/classes" -name '*.class')
(cd "$PKG/dex" && zip -q "$PKG/unsigned.apk" classes.dex)
(cd "$PKG" && zip -q -9 "$PKG/unsigned.apk" "lib/$ABI/libdan.so" "lib/$ABI/libdanimg.so")
"$BT/zipalign" -f -P 16 4 "$PKG/unsigned.apk" "$PKG/aligned.apk"

# A personal signing key, kept so later builds can update the installed app.
KEY=${DAN_KEYSTORE:-$HOME_DIR/android.keystore}
DAN_KEYSTORE_PASS=${DAN_KEYSTORE_PASS:-danmobile}
export DAN_KEYSTORE_PASS
if [ ! -f "$KEY" ]; then
  mkdir -p "$(dirname "$KEY")"
  (umask 077 && keytool -genkeypair -keystore "$KEY" -storepass:env DAN_KEYSTORE_PASS -keypass:env DAN_KEYSTORE_PASS \
    -alias dan -keyalg RSA -keysize 3072 -validity 10000 -dname "CN=DAN" >/dev/null 2>&1)
fi
"$BT/apksigner" sign --ks "$KEY" --ks-pass env:DAN_KEYSTORE_PASS --out "$APK" "$PKG/aligned.apk"
rm -f "$APK.idsig"

# The in-app updater reads this file from beside the published APK.
CODE=$(sed -n 's/.*android:versionCode="\([0-9]*\)".*/\1/p' "$HERE/AndroidManifest.xml")
NAME=$(sed -n 's/.*android:versionName="\([^"]*\)".*/\1/p' "$HERE/AndroidManifest.xml")
echo "$CODE $NAME $(sha256sum "$APK" | cut -d' ' -f1)" > "$(dirname "$APK")/update.txt"

echo "Built $APK"
if [ "$INSTALL" = 1 ]; then
  "$SDK/platform-tools/adb" install -r "$APK"
fi
