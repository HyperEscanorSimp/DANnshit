#!/bin/bash
# Writes and signs the manifest for the builds in a folder.
# Usage: DAN_SIGNING_KEY=... release/sign.sh FOLDER COMMIT [PUBLIC_KEY_FILE]
set -euo pipefail
set +x
dir=${1:?folder}
commit=${2:?commit}
pub=${3:-$(dirname "$0")/public-key.pem}
[ -n "${DAN_SIGNING_KEY:-}" ] || { echo "DAN_SIGNING_KEY is not set." >&2; exit 1; }
[[ "$commit" =~ ^[0-9a-f]{40}$ ]] || { echo "Bad commit." >&2; exit 1; }

{
  echo "dan-prebuilt 1"
  echo "commit $commit"
  echo "glibc $(sort -V "$dir"/*.glibc | tail -1)"
  cat "$dir"/*.list
} > "$dir/manifest.txt"
grep -q '^build ' "$dir/manifest.txt" || { echo "No builds to sign." >&2; exit 1; }

# The key stays in a pipe and is never written to disk or printed.
printf '%s\n' "$DAN_SIGNING_KEY" | openssl dgst -sha256 -sign /dev/stdin -out "$dir/manifest.sig" "$dir/manifest.txt" 2>/dev/null ||
  { echo "Could not sign with DAN_SIGNING_KEY." >&2; exit 1; }
openssl dgst -sha256 -verify "$pub" -signature "$dir/manifest.sig" "$dir/manifest.txt" >/dev/null 2>&1 ||
  { echo "DAN_SIGNING_KEY does not match $pub." >&2; exit 1; }
echo "Signed $(grep -c '^build ' "$dir/manifest.txt") builds for $commit."
