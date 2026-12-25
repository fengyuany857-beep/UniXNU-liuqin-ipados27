#!/bin/bash
# macOS /bin/bash 3.2 compatible; root LaunchDaemon, read-only probes.
set -u
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 077
ROOT=/private/var/log/unixnu-diag
mkdir -p "$ROOT" || exit 1
STAMP=$(date -u +%Y%m%dT%H%M%SZ)-$$
WORK="$ROOT/.${STAMP}.partial"
mkdir "$WORK" || exit 1
printf 'section\texit\ttimeout\ttruncated\tfile\n' > "$WORK/status.tsv"
probe() {
    local name="$1" limit="$2" pid watcher rc expired clipped
    shift 2
    ( "$@" 2>&1 | head -c 1048576; exit "${PIPESTATUS[0]}" ) > "$WORK/$name.txt" &
    pid=$!
    ( sleep "$limit"; if kill -0 "$pid" 2>/dev/null; then touch "$WORK/$name.timeout"; pkill -TERM -P "$pid" 2>/dev/null || :; kill -TERM "$pid" 2>/dev/null || :; fi ) &
    watcher=$!
    wait "$pid"; rc=$?
    pkill -TERM -P "$watcher" 2>/dev/null || :
    kill "$watcher" 2>/dev/null || :
    wait "$watcher" 2>/dev/null || :
    expired=false; clipped=false
    [ ! -f "$WORK/$name.timeout" ] || expired=true
    [ "$(wc -c < "$WORK/$name.txt")" -lt 1048576 ] || clipped=true
    printf '%s\t%s\t%s\t%s\t%s.txt\n' "$name" "$rc" "$expired" "$clipped" "$name" >> "$WORK/status.tsv"
}
printf 'schema=1\nutc=%s\nuid=%s\n' "$STAMP" "$(id -u)" > "$WORK/metadata.txt"
probe os 10 sw_vers
probe kernel 15 /bin/bash -c 'dmesg | tail -n 500'
probe kernel_log 30 log show --last 5m --style compact --predicate 'process == "kernel"'
probe kexts 20 kmutil showloaded
probe kextstat 15 kextstat
probe display_touch 20 ioreg -l -w0 -r -c IOHIDDevice
probe display 20 ioreg -l -w0 -r -c IODisplayConnect
probe wifi_bluetooth 45 system_profiler -timeout 30 SPAirPortDataType SPBluetoothDataType
probe audio 30 system_profiler -timeout 20 SPAudioDataType
probe battery 15 ioreg -l -w0 -r -c AppleSmartBattery
probe power 10 pmset -g batt
probe usb 30 system_profiler -timeout 20 SPUSBDataType
probe gpu_metal 30 system_profiler -timeout 20 SPDisplaysDataType
probe network 15 ifconfig -a
probe routes 10 netstat -rn
probe panic 20 /bin/bash -c 'for d in /Library/Logs/DiagnosticReports /private/var/db/PanicReporter; do [ ! -d "$d" ] || find "$d" -type f \( -iname "*panic*" -o -iname "*.ips" \) -mtime -7 -print; done'
# Panic contents are bounded independently; do not traverse arbitrary symlinks.
probe panic_tail 20 /bin/bash -c 'find /Library/Logs/DiagnosticReports -type f -iname "*panic*" -mtime -7 -exec tail -c 32768 {} \;'
printf 'completed_utc=%s\n' "$(date -u +%FT%TZ)" >> "$WORK/metadata.txt"
mv "$WORK" "$ROOT/$STAMP"
# Retain newest ten completed reports; partial runs remain available for debugging.
ls -1dt "$ROOT"/20* 2>/dev/null | tail -n +11 | while IFS= read -r old; do rm -rf "$old"; done
