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

# Worker edits the same guard sites as patch 3. Replay only its own commits.
worker=patch/occt-worker
guards=patch/occt-signal-guards
if grep -Fxq "$worker" <<< "$patches"; then
  printf '%s\n' "$patches" | awk -v g="$guards" -v w="$worker" '
    $0 == g { seen=1 }
    $0 == w && !seen { exit 1 }
  ' || { echo "Place $guards before $worker."; exit 1; }
  # Keep the old parent across a failed rebase of another patch.
  guard_tip=$(git rev-parse -q --verify refs/mine/worker-base || git rev-parse "$guards")
  git update-ref refs/mine/worker-base "$guard_tip"
fi

for b in $patches; do
  target=$new
  previous=$old
  if [ "$b" = "$worker" ]; then
    target=$(git rev-parse "$guards")
    previous=$guard_tip
  fi
  if git merge-base --is-ancestor "$target" "$b"; then
    echo "= $b already on $target"
  else
    echo "> rebase $b"
    git rebase --onto "$target" "$previous" "$b"
  fi
  [ "$(git rev-list --count "$target..$b")" -gt 0 ] || echo "! $b is empty now: upstream may have merged it. Remove it from patches.txt."
done

git switch -q -C my/freecad "$new"
for b in $patches; do
  target=$new
  if [ "$b" = "$worker" ]; then target=$guards; fi
  git cherry-pick "$target..$b" >/dev/null
done
git update-ref "$OLD_REF" "$new"
if grep -Fxq "$worker" <<< "$patches"; then
  git update-ref refs/mine/worker-base "$guards"
fi

echo
echo "my/freecad = $BASE ($(git rev-parse --short "$new")) + patches:"
git log --oneline "$new..my/freecad"
