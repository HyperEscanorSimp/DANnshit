#!/bin/bash
# Deletes all but the newest prebuilt releases that the release workflow created.
# Usage: GH_REPO=owner/name release/prune.sh [KEEP]
set -euo pipefail
keep=${1:-5}
[[ "$keep" =~ ^[1-9][0-9]*$ ]] || { echo "Keep at least one release." >&2; exit 1; }
: "${GH_REPO:?}"

old=$(gh api --paginate "repos/$GH_REPO/releases?per_page=100" | jq -rs --argjson keep "$keep" '
  add // []
  | map(select(.draft == false and .prerelease == true
               and .author.login == "github-actions[bot]"
               and (.tag_name | test("^dan-[0-9a-f]{40}$"))))
  | sort_by(.published_at, .id) | reverse | .[$keep:][] | .tag_name')

for tag in $old; do
  echo "Deleting $tag"
  gh release delete "$tag" --repo "$GH_REPO" --cleanup-tag --yes
done
