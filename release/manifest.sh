#!/bin/bash
# Writes the manifest for the builds in a folder.
# Usage: release/manifest.sh FOLDER COMMIT
set -euo pipefail
dir=${1:?folder}
commit=${2:?commit}
[[ "$commit" =~ ^[0-9a-f]{40}$ ]] || { echo "Bad commit." >&2; exit 1; }

{
  echo "dan-prebuilt 1"
  echo "commit $commit"
  echo "glibc $(sort -V "$dir"/*.glibc | tail -1)"
  cat "$dir"/*.list
} > "$dir/manifest.txt"
grep -q '^build ' "$dir/manifest.txt" || { echo "No builds to publish." >&2; exit 1; }
echo "Listed $(grep -c '^build ' "$dir/manifest.txt") builds for $commit."
