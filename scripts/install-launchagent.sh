#!/bin/sh
# Installs gipbridged as a per-user LaunchAgent so it starts at login and
# restarts if it exits. Any arguments are passed on to gipbridged, e.g.
#   ./scripts/install-launchagent.sh --lt-deadzone 60
# Pass --uninstall to remove it.
set -eu

LABEL="io.github.gip-bridge.gipbridged"
BIN_DIR="$HOME/.local/bin"
PLIST="$HOME/Library/LaunchAgents/$LABEL.plist"
LOG="$HOME/Library/Logs/gipbridged.log"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

launchctl bootout "gui/$(id -u)/$LABEL" 2>/dev/null || true
# bootout returns before the old job is gone; bootstrap fails until it is
for _ in 1 2 3 4 5 6 7 8 9 10; do
    launchctl print "gui/$(id -u)/$LABEL" >/dev/null 2>&1 || break
    sleep 0.5
done

if [ "${1:-}" = "--uninstall" ]; then
    rm -f "$PLIST" "$BIN_DIR/gipbridged"
    echo "Removed $LABEL"
    exit 0
fi

[ -x "$ROOT/build/gipbridged" ] || { echo "run 'make' first" >&2; exit 1; }
mkdir -p "$BIN_DIR" "$(dirname "$PLIST")"
install -m 755 "$ROOT/build/gipbridged" "$BIN_DIR/gipbridged"

ARGS=""
for arg in "$@"; do
    ARGS="$ARGS
        <string>$arg</string>"
done

cat > "$PLIST" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>Label</key>
    <string>$LABEL</string>
    <key>ProgramArguments</key>
    <array>
        <string>$BIN_DIR/gipbridged</string>$ARGS
    </array>
    <key>RunAtLoad</key>
    <true/>
    <key>KeepAlive</key>
    <true/>
    <key>StandardErrorPath</key>
    <string>$LOG</string>
</dict>
</plist>
EOF

launchctl bootstrap "gui/$(id -u)" "$PLIST"
echo "Installed $LABEL (log: $LOG)"
