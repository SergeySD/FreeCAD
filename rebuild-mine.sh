#!/usr/bin/env bash
# Rebase every patch branch onto BASE, then rebuild my/freecad = BASE + patches.
# On a conflict: resolve it, run `git rebase --continue`, then run this script again.
#   BASE=origin/releases/FreeCAD-27-0 ./rebuild-mine.sh   # move to a new release
set -euo pipefail

TOOLS="$(cd "$(dirname "$0")" && pwd)"
WORKTREE="${WORKTREE:-$TOOLS/../FreeCAD-mine}"
BASE="${BASE:-origin/releases/FreeCAD-26-3}"
# refs/mine/base records the base the patches sat on after the last good run
OLD_REF=refs/mine/base

cd "$WORKTREE"
[ -d "$(git rev-parse --git-path rebase-merge)" ] && { echo "Finish the rebase in progress first."; exit 1; }
git fetch origin
new=$(git rev-parse "$BASE")
old=$(git rev-parse -q --verify "$OLD_REF" || echo "$new")

patches=$(grep -v '^\s*#' "$TOOLS/patches.txt" | grep -v '^\s*$')

for b in $patches; do
  if git merge-base --is-ancestor "$new" "$b"; then
    echo "= $b already on $BASE"
  else
    echo "> rebase $b"
    git rebase --onto "$new" "$old" "$b"
  fi
  [ "$(git rev-list --count "$new..$b")" -gt 0 ] || echo "! $b is empty now: upstream may have merged it. Remove it from patches.txt."
done

git switch -q -C my/freecad "$new"
for b in $patches; do
  git cherry-pick "$new..$b" >/dev/null
done
git update-ref "$OLD_REF" "$new"

echo
echo "my/freecad = $BASE ($(git rev-parse --short "$new")) + patches:"
git log --oneline "$new..my/freecad"
