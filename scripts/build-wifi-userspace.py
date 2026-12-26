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

    # Enable macOS Remote Login (sshd) on boot and install any staged SSH public keys idempotently.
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

    report.write_text(json.dumps({
        "built": True, "target": args.target, "hardware_verified": False,
        "cdhash": digest[1], "daemons_prefix": "Library/LaunchDaemons",
        "files": {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in (binary, plist, ssh_plist)},
    }, indent=2) + "\n")
    print(f"Staged signed liuqin-wifi and sshd LaunchDaemon in {out}")


if __name__ == "__main__":
    main()
