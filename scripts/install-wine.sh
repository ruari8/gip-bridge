#!/bin/sh
# Installs (or removes) the gip-bridge XInput DLLs for one Windows game in a
# Wine prefix. The DLLs go next to the game's .exe and a per-game DllOverride
# makes Wine prefer them, so nothing else in the prefix is affected.
set -eu

usage() {
    cat >&2 <<EOF
usage: $0 --prefix WINEPREFIX --wine WINE_BINARY --game GAME_EXE [--uninstall]

  --prefix     the Wine prefix (bottle) the game is installed in
  --wine       the wine binary that runs that prefix
  --game       path to the game's .exe inside the prefix
  --uninstall  remove the DLLs and overrides again

Changes apply the next time the game starts. If the launcher is running and
the script cannot reach Wine, quit the launcher and run it again (Highball
users can instead prefix the command with WINEMSYNC=1).
EOF
    exit 2
}

PREFIX="" WINE="" GAME="" UNINSTALL=0
while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX="$2"; shift 2 ;;
        --wine) WINE="$2"; shift 2 ;;
        --game) GAME="$2"; shift 2 ;;
        --uninstall) UNINSTALL=1; shift ;;
        *) usage ;;
    esac
done
[ -n "$PREFIX" ] && [ -n "$WINE" ] && [ -n "$GAME" ] || usage
[ -d "$PREFIX/drive_c" ] || { echo "not a Wine prefix: $PREFIX" >&2; exit 1; }
[ -x "$WINE" ] || { echo "not executable: $WINE" >&2; exit 1; }
[ -f "$GAME" ] || { echo "game not found: $GAME" >&2; exit 1; }

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GAME_DIR="$(dirname "$GAME")"
EXE="$(basename "$GAME")"
KEY="HKCU\\Software\\Wine\\AppDefaults\\$EXE\\DllOverrides"
DLLS="xinput1_4 xinput1_3 xinput9_1_0"

reg() {
    WINEPREFIX="$PREFIX" WINEDEBUG=-all "$WINE" reg "$@" >/dev/null 2>&1
}

reg_add() {
    if ! reg add "$KEY" /v "$1" /d native,builtin /f; then
        echo "could not write the Wine registry; quit the game launcher and try again" >&2
        exit 1
    fi
}

if [ "$UNINSTALL" = 1 ]; then
    for dll in $DLLS; do
        # Only remove files we installed
        if [ -f "$GAME_DIR/$dll.dll" ] && grep -q GIPBRIDGE_STATE "$GAME_DIR/$dll.dll"; then
            rm "$GAME_DIR/$dll.dll"
        fi
        reg delete "$KEY" /v "$dll" /f || true
    done
    echo "Removed gip-bridge from $EXE"
    exit 0
fi

for dll in $DLLS; do
    [ -f "$ROOT/build/wine/$dll.dll" ] || { echo "run 'make' first" >&2; exit 1; }
    if [ -f "$GAME_DIR/$dll.dll" ] && ! grep -q GIPBRIDGE_STATE "$GAME_DIR/$dll.dll"; then
        echo "$GAME_DIR/$dll.dll belongs to the game; not overwriting it" >&2
        exit 1
    fi
done
for dll in $DLLS; do
    cp "$ROOT/build/wine/$dll.dll" "$GAME_DIR/$dll.dll"
    reg_add "$dll"
done
echo "Installed gip-bridge for $EXE"
