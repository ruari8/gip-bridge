#!/bin/sh
# Installs (or removes) gip-bridge for one native Mac game built by nxnative or
# NX2Apple. A line in the game's env.txt loads the library when the game starts.
# env.txt lives outside the app, so it survives rebuilds.
set -eu

usage() {
    cat >&2 <<EOF2
usage: $0 --app GAME.app [--uninstall]

  --app        the game's .app
  --uninstall  stop loading gip-bridge in this game

Changes apply the next time the game starts.
EOF2
    exit 2
}

APP="" UNINSTALL=0
while [ $# -gt 0 ]; do
    case "$1" in
        --app) [ $# -ge 2 ] || usage; APP="$2"; shift 2 ;;
        --uninstall) UNINSTALL=1; shift ;;
        *) usage ;;
    esac
done
[ -n "$APP" ] || usage

TITLE_ID="$(/usr/libexec/PlistBuddy -c 'Print :DMTitleID' "$APP/Contents/Info.plist" 2>/dev/null)" || {
    echo "not a nxnative game (no DMTitleID in its Info.plist): $APP" >&2
    exit 1
}
if codesign -dv "$APP/Contents/MacOS/dmhost" 2>&1 | grep -q 'flags=.*runtime'; then
    echo "this app uses the hardened runtime, which would refuse the library" >&2
    exit 1
fi

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILT="$ROOT/build/native/libgipbridge.dylib"
INSTALLED="$HOME/.local/lib/libgipbridge.dylib"
SUPPORT="$HOME/Library/Application Support/nxnative"
ENV_FILE="$SUPPORT/$TITLE_ID/env.txt"
LINE="DYLD_INSERT_LIBRARIES=$INSTALLED"

if [ "$UNINSTALL" = 1 ]; then
    if [ -f "$ENV_FILE" ]; then
        grep -vxF "$LINE" "$ENV_FILE" > "$ENV_FILE.gip-bridge" || true
        if [ -s "$ENV_FILE.gip-bridge" ]; then
            mv "$ENV_FILE.gip-bridge" "$ENV_FILE"
        else
            rm -f "$ENV_FILE.gip-bridge" "$ENV_FILE"
        fi
    fi
    # Another game may still load the library, and it won't start without it.
    if ! grep -qsxF "$LINE" "$SUPPORT"/*/env.txt; then
        rm -f "$INSTALLED"
    fi
    echo "Removed gip-bridge from $TITLE_ID"
    exit 0
fi

[ -f "$BUILT" ] || { echo "run 'make native' first" >&2; exit 1; }
if grep -s '^[[:space:]]*DYLD_INSERT_LIBRARIES[[:space:]]*=' "$ENV_FILE" | grep -qvxF "$LINE"; then
    echo "$ENV_FILE already loads another library; not changing it" >&2
    exit 1
fi

# Renamed into place so a game that's running keeps the copy it loaded.
mkdir -p "$(dirname "$INSTALLED")"
cp "$BUILT" "$INSTALLED.new"
xattr -c "$INSTALLED.new"
codesign --force --sign - "$INSTALLED.new" 2>/dev/null
mv "$INSTALLED.new" "$INSTALLED"

mkdir -p "$(dirname "$ENV_FILE")"
if ! grep -qsxF "$LINE" "$ENV_FILE"; then
    # A file that doesn't end in a newline would run the two lines together.
    if [ -s "$ENV_FILE" ] && [ -n "$(tail -c 1 "$ENV_FILE")" ]; then
        echo >> "$ENV_FILE"
    fi
    echo "$LINE" >> "$ENV_FILE"
fi
echo "Installed gip-bridge for $TITLE_ID. It loads the next time the game starts."
