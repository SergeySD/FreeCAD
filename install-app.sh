#!/usr/bin/env bash
# Create ~/Applications/FreeCAD Mine.app, which starts `fc-crash app` without a terminal.
set -euo pipefail

TOOLS="$(cd "$(dirname "$0")" && pwd)"
APP="$HOME/Applications/FreeCAD Mine.app"
RES="$APP/Contents/Resources"

mkdir -p "$APP/Contents/MacOS" "$RES"
cp "$TOOLS/../FreeCAD-mine/src/MacAppBundle/FreeCAD.app/Contents/Resources/freecad.icns" "$RES/"

cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>FreeCAD Mine</string>
<key>CFBundleIdentifier</key><string>local.freecad-mine</string>
<key>CFBundleExecutable</key><string>launch</string>
<key>CFBundleIconFile</key><string>freecad.icns</string>
<key>CFBundlePackageType</key><string>APPL</string>
</dict></plist>
PLIST

# This script stays open until FreeCAD ends and its crash report is done. If it ended early,
# macOS would stop the processes that it left.
# The Dock gives a short PATH, so add the folders of pixi, gh, python3 and claude
cat > "$APP/Contents/MacOS/launch" <<SH
#!/bin/sh
export PATH="/opt/homebrew/bin:\$HOME/.local/bin:\$PATH" PYTHONUNBUFFERED=1
exec $(printf %q "$TOOLS/fc-crash") app </dev/null >>"\$HOME/Library/Logs/fc-crash.log" 2>&1
SH
chmod +x "$APP/Contents/MacOS/launch"
rm -rf "$RES/Runner.app"

echo "Created: $APP"
