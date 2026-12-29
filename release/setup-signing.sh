#!/bin/bash
# Creates the key that signs prebuilt updates. Run this once from your clone of the repository.
# The private key goes to the GitHub Actions secret DAN_SIGNING_KEY and is never printed.
# The public key is written to release/public-key.pem, which then has to be committed.
set -euo pipefail
set +x
cd "$(dirname "$0")/.."
repo=HyperEscanorSimp/DANnshit
command -v openssl >/dev/null || { echo "Install openssl first." >&2; exit 1; }
if grep -q 'BEGIN PUBLIC KEY' release/public-key.pem && [ "${1:-}" != --replace ]; then
  echo "A signing key already exists. Run with --replace to make a new one." >&2
  exit 1
fi

umask 077
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
openssl genpkey -algorithm EC -pkeyopt ec_paramgen_curve:P-256 -out "$tmp/key.pem" 2>/dev/null
openssl pkey -in "$tmp/key.pem" -pubout -out "$tmp/pub.pem"

if command -v gh >/dev/null && gh auth status >/dev/null 2>&1; then
  gh secret set DAN_SIGNING_KEY --repo "$repo" < "$tmp/key.pem" >/dev/null
  echo "Saved the private key as the GitHub secret DAN_SIGNING_KEY."
else
  keep="$HOME/.dan-signing-key.pem"
  [ ! -e "$keep" ] || { echo "$keep already exists. Move or delete it first." >&2; exit 1; }
  cp "$tmp/key.pem" "$keep"
  chmod 600 "$keep"
  cat <<EOF
The GitHub CLI is not signed in, so the private key was saved to $keep.
1. Open https://github.com/$repo/settings/secrets/actions/new
2. Name: DAN_SIGNING_KEY
3. Secret: paste the whole contents of $keep, including the BEGIN and END lines.
4. Click "Add secret", then delete the file: rm $keep
EOF
fi

cat "$tmp/pub.pem" > release/public-key.pem
echo
echo "Wrote the public key to release/public-key.pem. It is safe to share:"
cat release/public-key.pem
echo
echo "To finish, commit and push it:"
echo "  git add release/public-key.pem && git commit -m 'Add the release signing public key' && git pull --rebase && git push"
