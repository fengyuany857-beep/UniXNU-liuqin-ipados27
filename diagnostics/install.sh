#!/bin/bash
# Argument is mounted Data volume root, or payload root preserving Data paths.
set -eu
[ "$#" -eq 1 ] || { echo "usage: sudo $0 DATA_MOUNT_OR_PAYLOAD_ROOT" >&2; exit 2; }
[ "$(id -u)" -eq 0 ] || { echo 'requires root to preserve LaunchDaemon ownership' >&2; exit 1; }
BASE=$(cd "$(dirname "$0")" && pwd)
DEST=$(cd "$1" && pwd)
install -d -o 0 -g 0 -m 755 "$DEST/Library/UnixNU/Diagnostics" "$DEST/Library/LaunchDaemons"
install -o 0 -g 0 -m 755 "$BASE/boot-diag.sh" "$DEST/Library/UnixNU/Diagnostics/boot-diag.sh"
install -o 0 -g 0 -m 644 "$BASE/org.unixnu.boot-diag.plist" "$DEST/Library/LaunchDaemons/org.unixnu.boot-diag.plist"
