#!/usr/bin/env bash
# Move the version for daily use (FreeCAD-stable, branch my/stable) to a tested commit.
#   ./update-stable.sh                 # to my/freecad
#   ./update-stable.sh my/stable@{1}   # back to the previous version
set -euo pipefail

STABLE="${STABLE:-$(cd "$(dirname "$0")" && pwd)/../FreeCAD-stable}"
cd "$STABLE"
STABLE="$PWD"
commit=$(git rev-parse --verify "${1:-my/freecad}^{commit}")

# Started through pixi the command line is relative, so look at the program file of each process
for pid in $(pgrep -x FreeCAD || true); do
  files=$(lsof -a -p "$pid" -d txt -Fn 2>/dev/null || true)
  if [[ "$files" == *"n$STABLE/"* ]]; then
    echo "Close the FreeCAD that runs from $STABLE first."
    exit 1
  fi
done
[ -z "$(git status --porcelain --untracked-files=no)" ] || { echo "$STABLE has local changes."; exit 1; }

git switch -q -C my/stable "$commit"
pixi run configure
pixi run build
echo "FreeCAD-stable is now $(git log -1 --format='%h %s')"
