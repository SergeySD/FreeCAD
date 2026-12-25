#!/usr/bin/env bash
# Create ~/Applications/FreeCAD Mine.app, which starts `fc-crash run` in Terminal.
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

# Terminal gives fc-crash the login PATH and a place for its "Start Claude?" question
cat > "$APP/Contents/MacOS/launch" <<'SH'
#!/bin/sh
exec open -a Terminal "$(dirname "$0")/../Resources/FreeCAD Mine.command"
SH
printf '#!/bin/sh\nexec %q run\n' "$TOOLS/fc-crash" > "$RES/FreeCAD Mine.command"
chmod +x "$APP/Contents/MacOS/launch" "$RES/FreeCAD Mine.command"

echo "Created: $APP"
