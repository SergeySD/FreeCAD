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

# macOS ends the child processes of an app when its launcher ends, so Runner.app stays open
# without an icon. `open -n` starts a new one for each click.
RUN="$RES/Runner.app/Contents"
mkdir -p "$RUN/MacOS"
cp "$APP/Contents/Info.plist" "$RUN/"
plutil -replace CFBundleIdentifier -string local.freecad-mine.runner "$RUN/Info.plist"
plutil -insert LSUIElement -bool true "$RUN/Info.plist"

cat > "$APP/Contents/MacOS/launch" <<'SH'
#!/bin/sh
exec open -n "$(dirname "$0")/../Resources/Runner.app"
SH
# The Dock gives a short PATH, so add the folders of pixi, gh, python3 and claude
cat > "$RUN/MacOS/launch" <<SH
#!/bin/sh
export PATH="/opt/homebrew/bin:\$HOME/.local/bin:\$PATH" PYTHONUNBUFFERED=1
exec $(printf %q "$TOOLS/fc-crash") app </dev/null >>"\$HOME/Library/Logs/fc-crash.log" 2>&1
SH
chmod +x "$APP/Contents/MacOS/launch" "$RUN/MacOS/launch"
rm -f "$RES/FreeCAD Mine.command"

echo "Created: $APP"
