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

    job = {
        "Label": LABEL,
        "ProgramArguments": ["/private/var/ngpu/bin/liuqin-wifi", "--daemon"],
        "UserName": "root",
        "Umask": 0o077,
        "RunAtLoad": True,
        "KeepAlive": {"SuccessfulExit": False},
        "ThrottleInterval": 10,
        "WatchPaths": ["/private/etc/liuqin-wifi.conf"],
    }
    plist = out / "daemons" / (LABEL + ".plist")
    plist.write_bytes(plistlib.dumps(job))
    report.write_text(json.dumps({
        "built": True, "target": args.target, "hardware_verified": False,
        "cdhash": digest[1], "daemons_prefix": "Library/LaunchDaemons",
        "files": {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in (binary, plist)},
    }, indent=2) + "\n")
    print(f"Staged signed liuqin-wifi for en0 in {out}")


if __name__ == "__main__":
    main()
