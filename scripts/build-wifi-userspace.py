#!/usr/bin/env python3
"""Build and sign liuqin's macOS en0 service for UniXNU's Data addon."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
LABEL = "org.unixnu.liuqin.wifi"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("target", choices=["macos27"])
    args = parser.parse_args()
    out = args.output.resolve()
    for folder in ("bin", "etc/wifi", "daemons"):
        (out / folder).mkdir(parents=True, exist_ok=True)
    report = out / "report.json"
    report.unlink(missing_ok=True)
    binary = out / "bin/liuqin-wifi"
    sdk = subprocess.check_output(["xcrun", "--sdk", "macosx", "--show-sdk-path"], text=True).strip()
    subprocess.run([
        "xcrun", "clang", "-target", "arm64e-apple-macos27.0", "-isysroot", sdk,
        "-Os", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "package",
        ROOT / "userspace/liuqin-wifi.c", "-o", binary,
    ], check=True)
    binary.chmod(0o755)
    subprocess.run(["codesign", "--force", "--sign", "-", "--identifier", LABEL,
                    "--pagesize", os.environ.get("UNIXNU_PAGE_SIZE", "16384"), binary], check=True)
    subprocess.run(["codesign", "--verify", "--strict", binary], check=True)
    details = subprocess.run(["codesign", "--display", "--verbose=4", binary],
                             check=True, capture_output=True, text=True).stderr
    digest = re.search(r"^CDHash=([0-9a-f]{40})$", details, re.M)
    if not digest:
        raise SystemExit("Missing liuqin-wifi CDHash")

    # Optional CI-secret Wi-Fi join.txt and SSH public key staging (never logged or hashed into report.json).
    wifi_join_env = os.environ.get("UNIXNU_WIFI_JOIN", "").strip()
    wifi_ssid_env = os.environ.get("UNIXNU_WIFI_SSID", "").strip()
    wifi_psk_env = os.environ.get("UNIXNU_WIFI_PSK", "").strip()
    if wifi_join_env:
        lines = [line.rstrip("\r") for line in wifi_join_env.splitlines() if line.strip()]
        if len(lines) == 2:
            join_file = out / "etc/wifi/join.txt"
            join_file.write_text(f"{lines[0]}\n{lines[1]}\n", encoding="utf-8")
            join_file.chmod(0o600)
    elif wifi_ssid_env and wifi_psk_env:
        join_file = out / "etc/wifi/join.txt"
        join_file.write_text(f"ssid={wifi_ssid_env}\npsk={wifi_psk_env}\n", encoding="utf-8")
        join_file.chmod(0o600)

    ssh_pubkey_env = os.environ.get("UNIXNU_SSH_PUBKEY", "").strip()
    if ssh_pubkey_env:
        auth_file = out / "etc/wifi/authorized_keys"
        auth_file.write_text(ssh_pubkey_env + "\n", encoding="utf-8")
        auth_file.chmod(0o644)

    job = {
        "Label": LABEL,
        "ProgramArguments": ["/private/var/ngpu/bin/liuqin-wifi", "--daemon"],
        "UserName": "root",
        "Umask": 0o077,
        "RunAtLoad": True,
        "KeepAlive": {"SuccessfulExit": False},
        "ThrottleInterval": 10,
        "WatchPaths": [
            "/private/etc/liuqin-wifi.conf",
            "/private/etc/liuqin-wifi-join.txt",
            "/private/var/ngpu/etc/wifi/join.txt",
        ],
    }
    plist = out / "daemons" / (LABEL + ".plist")
    plist.write_bytes(plistlib.dumps(job))

    # Enable macOS Remote Login (sshd), passwordless sudo, Asia/Singapore TZ, Spotlight off,
    # one-time icon cache rebuild (for E-011 CPU RenderBox iconservicesagent), and liuqin CLI helpers.
    ssh_label = "org.unixnu.liuqin.ssh"
    ssh_script = (
        'set -u\n'
        'for attempt in 1 2 3 4 5 6 7 8 9 10; do\n'
        '  [ -d /Users/unixnu ] && break\n'
        '  /bin/sleep 1\n'
        'done\n'
        'if [ -d /Users/unixnu ]; then\n'
        '  /bin/mkdir -p /Users/unixnu/.ssh\n'
        '  /bin/chmod 700 /Users/unixnu/.ssh\n'
        '  /usr/sbin/chown unixnu:staff /Users/unixnu/.ssh\n'
        '  ak=/Users/unixnu/.ssh/authorized_keys\n'
        '  for src in /private/var/ngpu/etc/wifi/authorized_keys /private/etc/liuqin-authorized-keys; do\n'
        '    [ -f "$src" ] || continue\n'
        '    /usr/bin/touch "$ak"\n'
        '    while IFS= read -r keyline; do\n'
        '      [ -n "$keyline" ] || continue\n'
        '      /usr/bin/grep -Fqx "$keyline" "$ak" 2>/dev/null || printf \'%s\\n\' "$keyline" >> "$ak"\n'
        '    done < "$src"\n'
        '  done\n'
        '  if [ -f "$ak" ]; then\n'
        '    /bin/chmod 600 "$ak"\n'
        '    /usr/sbin/chown unixnu:staff "$ak"\n'
        '  fi\n'
        'fi\n'
        '[ -f /private/etc/ssh/ssh_host_ed25519_key ] || /usr/bin/ssh-keygen -A >/dev/null 2>&1 || true\n'
        '/bin/launchctl enable system/com.openssh.sshd >/dev/null 2>&1 || true\n'
        '/bin/launchctl bootstrap system /System/Library/LaunchDaemons/ssh.plist >/dev/null 2>&1 || '
        '/bin/launchctl load -w /System/Library/LaunchDaemons/ssh.plist >/dev/null 2>&1 || true\n'
        # Passwordless sudo for unixnu (opt-out via /private/var/db/.unixnu-sudoers-disabled)
        'if [ ! -f /private/var/db/.unixnu-sudoers-disabled ]; then\n'
        '  /bin/mkdir -p /private/etc/sudoers.d\n'
        '  if [ ! -f /private/etc/sudoers.d/unixnu ]; then\n'
        '    printf \'unixnu ALL=(ALL) NOPASSWD: ALL\\n\' > /private/etc/sudoers.d/unixnu\n'
        '    /usr/sbin/chown root:wheel /private/etc/sudoers.d/unixnu\n'
        '    /bin/chmod 440 /private/etc/sudoers.d/unixnu\n'
        '  fi\n'
        'fi\n'
        # Singapore timezone (UTC+8)
        'if [ -f /var/db/timezone/zoneinfo/Asia/Singapore ] && [ ! -f /private/var/db/.unixnu-tz-custom ]; then\n'
        '  /bin/ln -sf /var/db/timezone/zoneinfo/Asia/Singapore /private/etc/localtime 2>/dev/null || true\n'
        'fi\n'
        # Disable Spotlight indexing (immediate + delayed retry once mds is up; opt-out via .unixnu-spotlight-enable)
        'if [ ! -f /private/var/db/.unixnu-spotlight-enable ]; then\n'
        '  /usr/bin/mdutil -a -i off >/dev/null 2>&1 || true\n'
        '  (/bin/sleep 45; /usr/bin/mdutil -i off /System/Volumes/Data >/dev/null 2>&1; /usr/bin/mdutil -a -i off >/dev/null 2>&1) &\n'
        'fi\n'
        # One-time icon cache purge so CPU-rendered iconservicesagent rebuilds clean System Settings & Dock icons
        'if [ ! -f /private/var/db/.liuqin-iconcache-e011-v1 ]; then\n'
        '  /bin/rm -rf /Library/Caches/com.apple.iconservices.store/* 2>/dev/null || true\n'
        '  /bin/rm -rf /private/var/folders/*/*/C/com.apple.iconservices* /private/var/folders/*/*/C/com.apple.dock.iconcache 2>/dev/null || true\n'
        '  /usr/bin/killall iconservicesagent iconservicesd >/dev/null 2>&1 || true\n'
        '  /usr/bin/touch /private/var/db/.liuqin-iconcache-e011-v1 2>/dev/null || true\n'
        'fi\n'
        # Install handy liuqin CLI tools in /usr/local/bin
        '/bin/mkdir -p /usr/local/bin\n'
        'cat <<\'EOF\' > /usr/local/bin/reboot-fastboot\n'
        '#!/bin/sh\n'
        'set -eu\n'
        'if [ "$(id -u)" -ne 0 ]; then exec /usr/bin/sudo "$0" "$@"; fi\n'
        '/usr/sbin/sysctl -w kern.liuqin_reboot_mode=1\n'
        '/bin/sync\n'
        'exec /sbin/reboot\n'
        'EOF\n'
        'cat <<\'EOF\' > /usr/local/bin/reboot-recovery\n'
        '#!/bin/sh\n'
        'set -eu\n'
        'if [ "$(id -u)" -ne 0 ]; then exec /usr/bin/sudo "$0" "$@"; fi\n'
        '/usr/sbin/sysctl -w kern.liuqin_reboot_mode=2\n'
        '/bin/sync\n'
        'exec /sbin/reboot\n'
        'EOF\n'
        'cat <<\'EOF\' > /usr/local/bin/brightness\n'
        '#!/bin/sh\n'
        'set -eu\n'
        'cur=$(/usr/sbin/sysctl -n kern.liuqin_brightness)\n'
        'pct=$(( (cur * 100 + 1023) / 2047 ))\n'
        'if [ $# -eq 0 ]; then\n'
        '  echo "${pct}% (raw ${cur}/2047)"\n'
        '  exit 0\n'
        'fi\n'
        'arg="$1"\n'
        'case "$arg" in\n'
        '  min) npct=1 ;;\n'
        '  max) npct=100 ;;\n'
        '  +*) npct=$(( pct + ${arg#+} )) ;;\n'
        '  -*) npct=$(( pct - ${arg#-} )) ;;\n'
        '  *) npct="${arg%%%}" ;;\n'
        'esac\n'
        '[ "$npct" -lt 0 ] && npct=0\n'
        '[ "$npct" -gt 100 ] && npct=100\n'
        'raw=$(( (npct * 2047 + 50) / 100 ))\n'
        'if [ "$(id -u)" -ne 0 ]; then\n'
        '  /usr/bin/sudo /usr/sbin/sysctl -w kern.liuqin_brightness="$raw" >/dev/null\n'
        'else\n'
        '  /usr/sbin/sysctl -w kern.liuqin_brightness="$raw" >/dev/null\n'
        'fi\n'
        'echo "brightness: ${npct}% (raw ${raw}/2047)"\n'
        'EOF\n'
        'cat <<\'EOF\' > /usr/local/bin/screen-sleep\n'
        '#!/bin/sh\n'
        'set -eu\n'
        'if [ "$(id -u)" -ne 0 ]; then exec /usr/bin/sudo "$0" "$@"; fi\n'
        'cur=$(/usr/sbin/sysctl -n kern.liuqin_screen_off)\n'
        'cmd="${1:-status}"\n'
        'case "$cmd" in\n'
        '  status) echo "screen_off=$cur"; exit 0 ;;\n'
        '  on|sleep|1) tgt=1 ;;\n'
        '  off|wake|0) tgt=0 ;;\n'
        '  toggle) tgt=$(( 1 - cur )) ;;\n'
        '  *) echo "usage: screen-sleep [status|on|off|toggle]" >&2; exit 2 ;;\n'
        'esac\n'
        '/usr/sbin/sysctl -w kern.liuqin_screen_off="$tgt" >/dev/null\n'
        'if [ "$tgt" -eq 1 ]; then\n'
        '  /usr/bin/pmset displaysleepnow >/dev/null 2>&1 || true\n'
        'else\n'
        '  /usr/bin/caffeinate -u -t 2 >/dev/null 2>&1 || true\n'
        'fi\n'
        'echo "screen_off=$tgt"\n'
        'EOF\n'
        '/bin/chmod 755 /usr/local/bin/reboot-fastboot /usr/local/bin/reboot-recovery /usr/local/bin/brightness /usr/local/bin/screen-sleep\n'
        '/usr/sbin/chown root:wheel /usr/local/bin/reboot-fastboot /usr/local/bin/reboot-recovery /usr/local/bin/brightness /usr/local/bin/screen-sleep\n'
        'exit 0\n'
    )
    ssh_job = {
        "Label": ssh_label,
        "ProgramArguments": ["/bin/sh", "-c", ssh_script],
        "UserName": "root",
        "RunAtLoad": True,
    }
    ssh_plist = out / "daemons" / (ssh_label + ".plist")
    ssh_plist.write_bytes(plistlib.dumps(ssh_job))

    # Power-button screen-sleep watcher: blanks WindowServer (0 FPS) when kernel enters true-black screen_off=1.
    power_label = "org.unixnu.liuqin.power"
    power_script = (
        'prev=0\n'
        'while /bin/sleep 1; do\n'
        '  cur=$(/usr/sbin/sysctl -n kern.liuqin_screen_off 2>/dev/null) || continue\n'
        '  if [ "$cur" = "1" ] && [ "$prev" != "1" ]; then\n'
        '    /usr/bin/pmset displaysleepnow >/dev/null 2>&1 || true\n'
        '  fi\n'
        '  prev="$cur"\n'
        'done\n'
    )
    power_job = {
        "Label": power_label,
        "ProgramArguments": ["/bin/sh", "-c", power_script],
        "UserName": "root",
        "RunAtLoad": True,
        "KeepAlive": True,
        "ThrottleInterval": 5,
    }
    power_plist = out / "daemons" / (power_label + ".plist")
    power_plist.write_bytes(plistlib.dumps(power_job))

    report.write_text(json.dumps({
        "built": True, "target": args.target, "hardware_verified": False,
        "cdhash": digest[1], "daemons_prefix": "Library/LaunchDaemons",
        "files": {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in (binary, plist, ssh_plist, power_plist)},
    }, indent=2) + "\n")
    print(f"Staged signed liuqin-wifi, sshd, and power LaunchDaemons in {out}")


if __name__ == "__main__":
    main()
