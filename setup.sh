#!/bin/sh
# Installs build dependencies, fetches llama.cpp and a default model,
# builds DAN, and installs it for the current user.
set -eu

die() {
  echo "setup.sh: $*" >&2
  exit 1
}

usage() {
  cat <<'EOF'
Usage: ./setup.sh [--uninstall [--purge]]

  (no option)          Install dependencies, download the model, build and install DAN.
  --uninstall          Remove the installed binary and menu entry. Keeps settings and models.
  --uninstall --purge  Also remove DAN settings, user data and models.

Environment:
  MODEL_URL=URL        Download a different .gguf model.
  SKIP_MODEL=1         Do not download a model.
  GPU=auto|vulkan|cuda|off  GPU support (default auto: Vulkan when a GPU is found).
  LLAMA_TAG=TAG        llama.cpp version to fetch (default v1.2.0).
EOF
}

# Downloads a model, resuming after interruptions, and checks it before keeping it.
fetch_model() {
  url=$1 dest=$2 part=$2.part
  hdr() { printf '%s\n' "$headers" | tr -d '\r' | awk -v k="$1:" 'tolower($1) == k { v = $2 } END { gsub(/"/, "", v); print v }'; }
  size_of() { if [ -f "$1" ]; then wc -c < "$1" | tr -d ' '; else echo 0; fi; }
  tries=0
  while ! headers=$(curl -fsSLI --connect-timeout 20 --max-time 30 "$url" 2>&1); do
    case $headers in
      *"error: 401"*|*"error: 404"*|*"error: 410"*) die "Could not download $url: $(printf '%s\n' "$headers" | grep '^curl:' || true)" ;;
      *"error: 408"*|*"error: 429"*) ;;
      *"error: 4"*) headers=; break ;;
    esac
    tries=$((tries + 1))
    [ "$tries" -lt 6 ] || die "Could not reach $url. Check the network connection and run setup again."
    sleep $((tries * 2))
  done
  total=$(hdr content-length)
  sha=
  case $url in
    https://huggingface.co/*|https://hf.co/*)
      linked=$(hdr x-linked-size)
      [ -z "$linked" ] || total=$linked
      sha=$(hdr x-linked-etag | tr 'A-F' 'a-f')
      case $sha in *[!0-9a-f]*) sha= ;; esac
      [ "${#sha}" -eq 64 ] || sha=
      ;;
  esac
  total=${total:-0}
  id="$url $total $sha"
  if [ -f "$part" ]; then
    if [ -f "$part.info" ] && [ "$(cat "$part.info")" != "$id" ]; then rm -f "$part"; fi
    if [ "$total" -gt 0 ] && [ "$(size_of "$part")" -gt "$total" ]; then rm -f "$part"; fi
  fi
  printf '%s\n' "$id" > "$part.info"
  round=0
  while :; do
    tries=0
    while [ "$total" -eq 0 ] || [ "$(size_of "$part")" -lt "$total" ]; do
      before=$(size_of "$part")
      rc=0
      curl -fL --connect-timeout 20 --speed-limit 1000 --speed-time 60 -C - -o "$part" "$url" || rc=$?
      after=$(size_of "$part")
      if [ "$rc" -eq 0 ] && { [ "$total" -eq 0 ] || [ "$after" -ge "$total" ]; }; then break; fi
      case $rc in
        33|36) if [ "$before" -gt 0 ]; then rm -f "$part"; continue; fi ;;
        23) die "Could not write $part. The disk may be full." ;;
      esac
      [ "$after" -le $((before + 1048576)) ] || tries=0
      tries=$((tries + 1))
      [ "$tries" -lt 6 ] || die "The download failed. Run setup again to resume it."
      echo "The download was interrupted. Resuming in $((tries * 2)) seconds..."
      sleep $((tries * 2))
    done
    bad=
    [ "$total" -eq 0 ] || [ "$(size_of "$part")" -eq "$total" ] || bad="it has the wrong size"
    [ "$(head -c 4 "$part" 2>/dev/null)" = GGUF ] || bad="it is not a GGUF model"
    if [ -z "$bad" ] && [ -n "$sha" ] && command -v sha256sum >/dev/null 2>&1; then
      echo "Checking the download..."
      [ "$(sha256sum < "$part" | cut -c1-64)" = "$sha" ] || bad="it did not match its checksum"
    fi
    [ -n "$bad" ] || break
    rm -f "$part"
    round=$((round + 1))
    if [ "$round" -ge 2 ]; then rm -f "$part.info"; die "The download from $url was damaged: $bad."; fi
    echo "The download was damaged ($bad). Downloading it again..."
  done
  mv "$part" "$dest"
  rm -f "$part.info"
}

if [ "$(id -u)" -eq 0 ]; then
  die "Do not run setup.sh as root or with sudo. Run ./setup.sh as your normal user; it will ask for sudo only when packages are needed."
fi

MODE=install
PURGE=0
for arg in "$@"; do
  case "$arg" in
    --uninstall) MODE=uninstall ;;
    --purge) PURGE=1 ;;
    -h|--help) usage; exit 0 ;;
    *) usage >&2; die "Unknown option: $arg" ;;
  esac
done
if [ "$PURGE" -eq 1 ] && [ "$MODE" != uninstall ]; then
  die "--purge can only be used with --uninstall."
fi

[ -n "${HOME:-}" ] || die "HOME is not set."

REPO_DIR=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd -P)
cd "$REPO_DIR"

DATA_HOME=${XDG_DATA_HOME:-$HOME/.local/share}
CONFIG_HOME=${XDG_CONFIG_HOME:-$HOME/.config}
case "$DATA_HOME" in /*) ;; *) DATA_HOME=$PWD/$DATA_HOME ;; esac
case "$CONFIG_HOME" in /*) ;; *) CONFIG_HOME=$PWD/$CONFIG_HOME ;; esac

DATA_DIR=$DATA_HOME/matrixchat
CONFIG_DIR=$CONFIG_HOME/matrixchat
MODEL_DIR=$DATA_DIR/models
BIN_DIR=$HOME/.local/bin
BIN=$BIN_DIR/matrixchat
APP_DIR=$HOME/.local/share/applications
DESKTOP=$APP_DIR/matrixchat.desktop
ICON=$HOME/.local/share/icons/hicolor/256x256/apps/matrixchat.png

refresh_menu() {
  if command -v update-desktop-database >/dev/null 2>&1 && [ -d "$APP_DIR" ]; then
    update-desktop-database "$APP_DIR" >/dev/null 2>&1 || true
  fi
}

if [ "$MODE" = uninstall ]; then
  rm -f "$BIN" "$BIN.previous" "$DESKTOP" "$ICON" "$DATA_DIR/install"
  refresh_menu
  echo "Removed $BIN and $DESKTOP."
  if [ "$PURGE" -eq 1 ]; then
    if [ -L models ] && [ -d "$MODEL_DIR" ] && [ -d models ] &&
       [ "$(CDPATH='' cd -- models && pwd -P)" = "$(CDPATH='' cd -- "$MODEL_DIR" && pwd -P)" ]; then
      rm -f models
    fi
    rm -rf "$DATA_DIR" "$CONFIG_DIR"
    echo "Removed $DATA_DIR and $CONFIG_DIR."
  else
    echo "Settings and models were kept in $CONFIG_DIR and $DATA_DIR."
    echo "To remove them too, run: ./setup.sh --uninstall --purge"
  fi
  exit 0
fi

LLAMA_TAG=${LLAMA_TAG:-v1.2.0}
CUSTOM_MODEL=${MODEL_URL:+1}
MODEL_URL=${MODEL_URL:-https://huggingface.co/LiquidAI/LFM3-1.7B-GGUF/resolve/main/LFM3-1.7B-Q4_K_M.gguf}

have() {
  command -v "$1" >/dev/null 2>&1
}

pkg_installed() {
  status=$(dpkg-query -W -f='${Status}' "$1" 2>/dev/null) || return 1
  case "$status" in
    *" ok installed") return 0 ;;
    *) return 1 ;;
  esac
}

if have apt-get && have dpkg-query; then
  missing=
  for pkg in build-essential cmake git curl ca-certificates libx11-dev libxext-dev libfreetype-dev fonts-dejavu-core xdg-utils zenity hunspell hunspell-en-us; do
    pkg_installed "$pkg" || missing="$missing $pkg"
  done
  if [ "${GPU:-}" = vulkan ]; then
    for pkg in libvulkan1 python3; do
      pkg_installed "$pkg" || missing="$missing $pkg"
    done
  fi
  if ! have wpctl && ! have pactl && ! have amixer && ! pkg_installed pulseaudio-utils; then
    missing="$missing pulseaudio-utils"
  fi
  if [ -n "$missing" ]; then
    have sudo || die "sudo is needed to install:$missing"
    echo "Installing missing packages:$missing"
    sudo apt-get update
    # shellcheck disable=SC2086
    sudo apt-get install -y $missing
  fi
fi

for tool in git cmake curl; do
  have "$tool" || die "Missing $tool. Install it and rerun ./setup.sh."
done

if [ ! -f vendor/llama.cpp/CMakeLists.txt ]; then
  echo "Fetching llama.cpp $LLAMA_TAG..."
  mkdir -p vendor
  git clone --depth 1 --branch "$LLAMA_TAG" https://github.com/ggml-org/llama.cpp vendor/llama.cpp
fi

# Keep models in the user's data directory so the installed binary finds them
# from the menu and from any terminal. The repo's models/ links there.
mkdir -p "$MODEL_DIR"
MODEL_DIR=$(CDPATH='' cd -- "$MODEL_DIR" && pwd -P)
DATA_DIR=${MODEL_DIR%/models}

if [ -L models ]; then
  if [ ! -e models ]; then
    rm -f models
  elif [ ! -d models ] || [ "$(CDPATH='' cd -- models && pwd -P)" != "$MODEL_DIR" ]; then
    die "models/ is a link to $(readlink models). Move its models into $MODEL_DIR, remove the link, and rerun ./setup.sh."
  fi
elif [ -d models ]; then
  case "$MODEL_DIR/" in
    "$REPO_DIR/models/"*) die "The data directory cannot be inside $REPO_DIR/models." ;;
  esac
  for entry in models/* models/.[!.]* models/..?*; do
    [ -e "$entry" ] || [ -L "$entry" ] || continue
    name=${entry#models/}
    if [ -e "$MODEL_DIR/$name" ] || [ -L "$MODEL_DIR/$name" ]; then
      die "Both $REPO_DIR/models/$name and $MODEL_DIR/$name exist. Remove one and rerun ./setup.sh."
    fi
  done
  for entry in models/* models/.[!.]* models/..?*; do
    [ -e "$entry" ] || [ -L "$entry" ] || continue
    echo "Moving $entry to $MODEL_DIR/..."
    mv -- "$entry" "$MODEL_DIR/"
  done
  rmdir models
elif [ -e models ]; then
  die "$REPO_DIR/models exists and is not a directory."
fi
[ -L models ] || ln -s "$MODEL_DIR" models

MODEL_NAME=${MODEL_URL%%[?#]*}
MODEL_NAME=${MODEL_NAME##*/}
MODEL_FILE=$MODEL_DIR/$MODEL_NAME

if [ "${SKIP_MODEL:-0}" != 1 ]; then
  [ -n "$MODEL_NAME" ] || die "Cannot determine a file name from MODEL_URL=$MODEL_URL"
  installed=
  if [ -z "$CUSTOM_MODEL" ]; then
    for f in "$MODEL_DIR"/*.gguf "$MODEL_DIR"/*.GGUF; do
      if [ -f "$f" ]; then installed=$f; break; fi
    done
  fi
  if [ -f "$MODEL_FILE" ]; then
    echo "Using existing model $MODEL_FILE"
  elif [ -n "$installed" ]; then
    echo "Using existing model $installed"
  else
    echo "Downloading $MODEL_URL..."
    fetch_model "$MODEL_URL" "$MODEL_FILE"
  fi
fi

if [ -z "${CXX:-}" ] && [ ! -f build/CMakeCache.txt ] && command -v g++ >/dev/null 2>&1; then
  if ! echo 'int main(){}' | c++ -x c++ - -o /dev/null 2>/dev/null; then
    CC=gcc CXX=g++
    export CC CXX
  fi
fi

case "${GPU:-auto}" in
  auto|off|vulkan|cuda) ;;
  *) die "GPU must be auto, off, vulkan or cuda." ;;
esac

# Whether an NVIDIA, AMD or Intel GPU has a Vulkan driver.
has_gpu() {
  card=
  for v in /sys/class/drm/renderD*/device/vendor; do
    [ -r "$v" ] || continue
    case "$(cat "$v")" in 0x10de|0x1002|0x8086) card=1 ;; esac
  done
  [ -n "$card" ] || [ -e /dev/nvidia0 ] || return 1
  icd=
  for f in /usr/share/vulkan/icd.d/*.json /etc/vulkan/icd.d/*.json /usr/local/share/vulkan/icd.d/*.json; do
    [ -e "$f" ] || continue
    case "${f##*/}" in lvp*) ;; *) icd=1 ;; esac
  done
  [ -n "$icd" ] || return 1
  have python3 || return 1
  for lib in /usr/lib/*/libvulkan.so.1 /usr/lib64/libvulkan.so.1 /usr/lib/libvulkan.so.1 /lib/*/libvulkan.so.1; do
    [ -e "$lib" ] && return 0
  done
  return 1
}

GPU_BUILD=${GPU:-auto}
AUTO_GPU=
if [ "$GPU_BUILD" = auto ]; then
  GPU_BUILD=off
  if grep -qs '^x\.gpu=off$' "$CONFIG_DIR/config"; then
    :
  elif grep -qs '^MATRIXCHAT_GPU:STRING=cuda$' build/CMakeCache.txt; then
    GPU_BUILD=cuda
  elif has_gpu; then
    GPU_BUILD=vulkan
    AUTO_GPU=1
    echo "Found a GPU. Building DAN with GPU support..."
  fi
fi

build_dan() {
  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DMATRIXCHAT_GPU="$1" &&
    cmake --build build --target matrixchat -j "$(nproc 2>/dev/null || echo 2)"
}
if ! build_dan "$GPU_BUILD"; then
  if [ -n "$AUTO_GPU" ]; then
    echo "Could not build GPU support. Building DAN for the CPU instead..."
    build_dan off || die "The build failed."
  else
    echo "Build failed. You need a C/C++ compiler, libx11-dev, libxext-dev and libfreetype-dev" >&2
    echo "(Debian/Ubuntu/Mint: sudo apt install build-essential cmake libx11-dev libxext-dev libfreetype-dev)." >&2
    exit 1
  fi
fi
# DAN does not need to try adding GPU support on its own after this.
: > "$DATA_DIR/gpu-build"

[ -x build/matrixchat ] || die "Build did not produce build/matrixchat."

mkdir -p "$BIN_DIR" "$APP_DIR"
cp build/matrixchat "$BIN.new"
chmod 755 "$BIN.new"
mv -f "$BIN.new" "$BIN"
rm -f "$BIN.previous"

# Remember where this copy came from so /update can follow the same branch.
rm -f "$DATA_DIR/install"
branch=$(git symbolic-ref --quiet --short HEAD 2>/dev/null || true)
commit=$(git rev-parse HEAD 2>/dev/null || true)
if [ -n "$branch" ] && [ -n "$commit" ]; then
  remote=$(git config --get "branch.$branch.remote" || true)
  upstream=$(git config --get "branch.$branch.merge" || true)
  upstream=${upstream#refs/heads/}
  case "$remote" in ''|.) remote=origin; upstream=$branch ;; esac
  [ -n "$upstream" ] || upstream=$branch
  printf 'repo=%s\nbranch=%s\nremote=%s\nupstream=%s\ncommit=%s\nprevious=\n' \
    "$REPO_DIR" "$branch" "$remote" "$upstream" "$commit" > "$DATA_DIR/install"
fi

# Quote a path for a desktop entry Exec key.
exec_path=$(printf '%s' "$BIN" | sed -e 's/\\/\\\\\\\\/g' -e 's/["`$]/\\\\&/g' -e 's/%/%%/g')
work_path=$(printf '%s' "$DATA_DIR" | sed -e 's/\\/\\\\/g')

# The menu icon: green DAN over a still of the rain. Fall back to the stock icon if it cannot be installed.
icon=utilities-terminal
if [ -f "$REPO_DIR/assets/dan.png" ] && mkdir -p "$(dirname "$ICON")" && cp "$REPO_DIR/assets/dan.png" "$ICON" 2>/dev/null; then
  icon=$ICON
fi

cat > "$DESKTOP" <<EOF
[Desktop Entry]
Type=Application
Version=1.0
Name=DAN
Comment=Local AI chat
Exec="$exec_path"
Path=$work_path
Icon=$icon
Terminal=false
Categories=Utility;
StartupNotify=false
StartupWMClass=DAN
EOF
chmod 644 "$DESKTOP"
refresh_menu

echo
echo "DAN is installed."
echo "Models are stored in $MODEL_DIR (linked from $REPO_DIR/models)."
echo "Open DAN from the applications menu, or run:"
echo "  $BIN"
