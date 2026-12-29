#!/bin/bash
# Builds DAN for every CPU level in release/cpu-levels.txt.
# Usage: release/build.sh off|vulkan OUTPUT_DIR
# Only ggml's CPU kernels differ between levels, so everything else is compiled once.
set -euo pipefail
gpu=${1:?off or vulkan}
out=$(realpath -m "${2:?output folder}")
cd "$(dirname "$0")/.."
mkdir -p "$out"
build=${BUILD_DIR:-build}
jobs=${JOBS:-$(nproc)}

declare -A option=([sse4_2]=SSE42 [avx]=AVX [f16c]=F16C [fma]=FMA [avx2]=AVX2 [bmi2]=BMI2 [avx_vnni]=AVX_VNNI
  [avx512f]=AVX512 [avx512_vnni]=AVX512_VNNI [avx512vbmi]=AVX512_VBMI [avx512_bf16]=AVX512_BF16)

if [ ! -f vendor/llama.cpp/CMakeLists.txt ]; then
  tag=$(sed -n 's/^LLAMA_TAG=${LLAMA_TAG:-\(.*\)}$/\1/p' setup.sh)
  mkdir -p vendor
  git clone --quiet --depth 1 --branch "$tag" https://github.com/ggml-org/llama.cpp vendor/llama.cpp
fi

glibc=0
: > "$out/$gpu.list"
while read -r level feats; do
  case "$level" in ''|'#'*) continue ;; esac
  if [ -n "${LEVELS:-}" ] && [[ " $LEVELS " != *" $level "* ]]; then continue; fi
  args=()
  for f in "${!option[@]}"; do
    v=OFF
    [[ " $feats " == *" $f "* ]] && v=ON
    args+=("-DGGML_${option[$f]}=$v")
  done
  need=()
  for f in $feats; do
    [ -n "${option[$f]:-}" ] || { echo "Unknown CPU feature $f" >&2; exit 1; }
    need+=("$f")
    # Features the compiler turns on along with these.
    [ "$f" = sse4_2 ] && need+=(pni ssse3 sse4_1 popcnt)
    [ "$f" = avx512f ] && need+=(avx512cd avx512vl avx512dq avx512bw)
  done
  echo "== $gpu $level"
  cmake -S . -B "$build" -DCMAKE_BUILD_TYPE=Release -DMATRIXCHAT_GPU="$gpu" -DDAN_PARALLEL_UI=OFF \
    -DGGML_NATIVE=OFF "${args[@]}" > "$out/$gpu-cmake.log" 2>&1 || { cat "$out/$gpu-cmake.log"; exit 1; }
  cmake --build "$build" --target matrixchat -j "$jobs" > "$out/$gpu-build.log" 2>&1 || { tail -50 "$out/$gpu-build.log"; exit 1; }
  v=$(objdump -T "$build/matrixchat" | grep -o 'GLIBC_[0-9.]*' | sed 's/GLIBC_//' | sort -V | tail -1)
  glibc=$(printf '%s\n%s\n' "$glibc" "$v" | sort -V | tail -1)
  file="dan-linux-x86_64-$gpu-$level.gz"
  gzip -9 -n -c "$build/matrixchat" > "$out/$file"
  cp "$build/matrixchat" "$out/check-$gpu-$level"
  list=$(IFS=,; echo "${need[*]}")
  echo "build $gpu $level $file $(stat -c %s "$out/$file") $(sha256sum "$out/$file" | cut -d' ' -f1) ${list:--}" >> "$out/$gpu.list"
done < release/cpu-levels.txt
echo "$glibc" > "$out/$gpu.glibc"
rm -f "$out/$gpu-cmake.log" "$out/$gpu-build.log"
