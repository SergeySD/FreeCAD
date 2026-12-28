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

# Dependent patches replay only the commits above their immediate parent.
# "stack" means all patches listed before: for a patch that needs several of them.
patch_parent() {
  case "$1" in
    patch/occt-worker|patch/occt-compound-cut-history) echo patch/occt-signal-guards ;;
    patch/occt-fillet-validity|patch/occt-worker-persistent) echo patch/occt-worker ;;
    patch/occt-worker-defaults) echo patch/occt-worker-persistent ;;
    patch/occt-worker-part-dressup) echo patch/occt-worker-defaults ;;
    patch/occt-worker-part-boolean|patch/occt-8-only) echo patch/occt-worker-part-dressup ;;
    patch/occt-worker-wire-offset) echo patch/occt-worker-part-boolean ;;
    patch/occt-worker-sweeps) echo patch/occt-worker-wire-offset ;;
    patch/occt-worker-projections) echo patch/occt-worker-sweeps ;;
    patch/occt-worker-geometry) echo stack ;;
    patch/quit-failed-save) echo patch/macos-quit-unsaved ;;
    patch/dressup-outside-body-tests) echo patch/dressup-outside-body ;;
    *) echo "$new" ;;
  esac
}

parent_ref() {
  case "$1" in
    patch/occt-worker) echo refs/mine/worker-base ;;
    *) echo "refs/mine/${1#patch/}-base" ;;
  esac
}

# Snapshot all parents before rebasing any of them. Keep these refs on failure
# so that a resumed run still knows where each branch's own changes begin.
seen=" "
for b in $patches; do
  parent=$(patch_parent "$b")
  if [ "$parent" != "$new" ] && [ "$parent" != stack ]; then
    [[ "$seen" == *" $parent "* ]] || { echo "Place $parent before $b."; exit 1; }
    ref=$(parent_ref "$b")
    if ! git rev-parse -q --verify "$ref" >/dev/null; then
      git update-ref "$ref" "$(git merge-base "$parent" "$b")"
    fi
  fi
  seen="$seen$b "
done

for b in $patches; do
  parent=$(patch_parent "$b")
  [ "$parent" != stack ] || continue
  target=$(git rev-parse "$parent")
  previous=$old
  if [ "$parent" != "$new" ]; then
    previous=$(git rev-parse "$(parent_ref "$b")")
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
  target=$(patch_parent "$b")
  if [ "$target" = stack ]; then
    ref=$(parent_ref "$b")
    previous=$(git rev-parse --verify "$ref")
    # After a resolved conflict the branch already sits on the stack of the failed run.
    try=$(git rev-parse -q --verify "$ref-try" || true)
    if [ -n "$try" ] && git merge-base --is-ancestor "$try" "$b"; then previous=$try; fi
    target=$(git rev-parse my/freecad)
    git update-ref "$ref-try" "$target"
    echo "> rebase $b onto the stack"
    git rebase --onto "$target" "$previous" "$b"
    git update-ref "$ref" "$target"
    [ "$(git rev-list --count "$target..$b")" -gt 0 ] || echo "! $b is empty now: upstream may have merged it. Remove it from patches.txt."
    git switch -q -C my/freecad "$b"
    continue
  fi
  if [ "$(git rev-list --count "$target..$b")" -gt 0 ]; then
    git cherry-pick "$target..$b" >/dev/null
  fi
done
git update-ref "$OLD_REF" "$new"
for b in $patches; do
  parent=$(patch_parent "$b")
  if [ "$parent" != "$new" ] && [ "$parent" != stack ]; then
    git update-ref "$(parent_ref "$b")" "$parent"
  fi
done

echo
echo "my/freecad = $BASE ($(git rev-parse --short "$new")) + patches:"
git log --oneline "$new..my/freecad"
