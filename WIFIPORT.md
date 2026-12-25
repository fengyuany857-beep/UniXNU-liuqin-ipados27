# WIFIPORT — ShengEthernet (en0) port to liuqin macOS 27.3 (26C5035r)

Branch `wifiport-sheng-ethernet`, base `main` = `a3682e4`. Device-repo files only; the core pin
(`8542980d02b4d2cc5c32ee3542de1760b2562aac`) is untouched. No flashing; verification is
`fastboot boot` only per AGENTS.md.

## Background (why macOS had no en0)

- `package/WifiNet.cpp` compiles with `SHENG_WIFI_ETHERNET=1` under `XNU_TARGET_OS_OSX`: on macOS it does
  **not** create its own ifnet or registry classes. It waits for a carrier —
  `sheng_ethernet_wifi_attach()` — for up to 30 s, then logs
  `"wifi-net: no Ethernet controller (ethernet=1) to carry the module's frames"` and returns
  (`package/WifiNet.cpp:1052`).
- The carrier is `ShengEthernet.cpp`, an `IOEthernetController` of the **original IONetworkingFamily**
  (sheng device repo, `package/ShengEthernet.cpp`, 791 lines). On liuqin it did not exist; the link gaps
  were papered over by `package/LiuqinMacosWifiStubs.cpp` (commit 8794652), whose three stubs answer
  "no controller". Result: no `en0`, no `IO80211Interface`, the macOS wireless framework (airportd) has no
  interface to send Apple80211 ioctls to, so the supplicant/WPA2 never associates.
- Without an `IOEthernetInterface`, IOTimeSyncFamily also has no MAC to build a TimeSync clock identifier
  from, so clocksyncd never gets a clock and WindowServer waits on it (the reason sheng starts Ethernet
  before the radio).

## What the port does (files changed)

| File | Change |
|---|---|
| `package/ShengEthernet.cpp` | **new** — copied from UniXNU-sheng `a9c02a6` `package/ShengEthernet.cpp` (791 lines), one liuqin adaptation (below) |
| `package/WifiAwdlIoucRing.h` | **new** — verbatim from sheng; compile dependency of ShengEthernet.cpp (`SHENG_AWDL_IOUC_*` ring wire types; no behavioural code on liuqin, `awdl` boot-arg stays unset) |
| `scripts/build-liuqin-gop-display-27.py` | new `if MACOS:` Ethernet block before the Wi-Fi block: compiles ShengEthernet.cpp against the macOS SDK + apple-oss-distributions `IONetworkingFamily-188` headers, verifies its vtable and `ShengWifiInterface`'s slot-for-slot against `scripts/net-ether-26C5035r.json`, emits `eth-bindings.o`/`eth-addresses.o` adapter thunks, strips `__mod_init_func` into `ShengEthernet.late.o`, and adds the three objects to the archive inputs. The macOS `LiuqinMacosWifiStubs.o` compile is removed (its symbols would collide with the real controller's). |
| `package/LegacyDisplayProbe.cpp` | declare `sheng_ethernet_probe` (weak) and call it under `XNU_TARGET_OS_OSX` right after `liuqin_wifi_start_optional()` in `native_legacy_display_late_probe()` — en0 starts before the radio, matching sheng's ordering. |
| `board.toml` | macOS 27.3 override `kernel_args`: added `"ethernet=1"` (gated: `sheng_ethernet_probe` returns without it; iPadOS line untouched). |

The liuqin adaptation in `ShengEthernet.cpp` is `radioAddress()`: sheng derives en0's MAC by FNV-1a of
`/chosen/unique-chip-id`; liuqin instead reads **`/chosen/mac-address-wifi0`** — the station address
`LiuqinWifiPlatform.cpp` already publishes from the QCA6490 firmware (`wlan_mac.bin` / installation
identity). en0 therefore carries the same address WifiNet reports to airportd (MobileGestalt
`WifiAddressData` consistency); the FNV-1a path stays as fallback so the controller still starts if the
radio has not published yet.

## Why the fixture works without regenerating it

`scripts/net-ether-26C5035r.json` was **already present** in this repo (staged with the other 26C5035r
fixtures) and is byte-identical to sheng's (sha256
`60026416c10909af0d814ad142aeb6c31c51cec029a8c46fc58b683e2745ee22`); its `kernelcache_sha256` and
`collection_slide` match this repo's `legacy-display-26C5035r.json`. It pins the 26C5035r
IONetworkingFamily vtable diversities — device-independent, since it describes the *original collection*,
not the board. No `gen-board-abi.py` run is needed.

## Binding chain (how WPA2 becomes reachable)

1. Late probe (`ethernet=1`) → `ShengEthernet::start()` loads `com.apple.iokit.IONetworkingFamily`,
   registers `ShengEthernet` (IOClassNameOverride=IO80211Controller) + `ShengWifiInterface`
   (IO80211InterfaceRole=Infrastructure) → the interface namer names it **en0**.
2. `LiuqinWifiPlatform` worker brings up QCA6490 (ath11k) and calls `sheng_wifi_net_start(mac)`;
   `WifiNet.cpp`'s 30 s wait now finds the controller via `sheng_ethernet_wifi_attach` — frames, Apple80211
   ioctl dispatch and link state are wired to en0.
3. airportd (granted by `NativeSandboxGrantProcess` on the interface) enumerates en0 as a Wi-Fi interface,
   scans, and performs the **WPA2 Personal** join through the ioctl path; DHCP then leases on en0.
4. `post_link()` → `sheng_ethernet_wifi_link(up)` raises the family's link events; configd gets LINK_ON.

## Risks / limits

- **vtable verification is build-time**: if the core pin moves or the 26C5035r collection changes, the
  `require()` checks fail loudly (by design). The fixture is collection-bound, not board-bound.
- **AWDL path compiled in but off**: `WifiAwdlIoucRing.h` and the awdl0 controller code compile, but
  `awdl=1` is not set; `gAwdlEnabled` stays false and the en0 caps/VIF hooks are inert.
- **MAC identity**: macOS resolves the board address or a local address derived from the unique chip ID
  before starting either worker. Confirm en0 and the QCA6490 station report the same address.
- **First-boot only after real-device test**: per porting.toml discipline, update
  `[area] network`/macOS evidence after the test and re-run
  `python3 ../UniXNU/scripts/porting-record.py check --device .`.
- **Boot image budget**: three extra objects (controller + 2 thunk objects, roughly the size sheng adds)
  go into the 256 MiB macOS payload; the `202375168`-byte bootimg cap unchanged. Watch the build log.

## macOS WPA2-Personal service

The macOS runtime builds and signs `liuqin-wifi` and installs its LaunchDaemon through the
[sheng Data addon path](https://github.com/UniXNU/UniXNU-sheng/blob/main/scripts/build-wifi-userspace.py).
The [OnePlus service](https://github.com/yzddmr6/onepluspad-2pro-macos/tree/HEAD/userland/wifi-services/sm8750-wifi-supplicant)
inspired the root-only profile. Liuqin uses the existing Apple80211 ioctl path. Its shared
`nw_sta.c` owns EAPOL, key installation and link authorization. The daemon requests a directed
scan, selects the strongest matching WPA2-PSK/CCMP BSSID and leaves existing associations alone.
It checks the SSID, BSSID, WPA2 mode, association result and link state before DHCP. If configd
has no lease after four seconds it requests DHCP via `ipconfig` and checks again every 30 seconds.

On the tablet, after a full macOS payload build and temporary boot, list networks with
`sudo /private/var/ngpu/bin/liuqin-wifi --scan`. To enable automatic join, create the profile
on the tablet only. Use a single SSID of 1–32 bytes and a printable ASCII passphrase of
8–63 bytes, two LF-terminated lines with no quotes.

```sh
sudo install -o root -g wheel -m 600 /dev/null /private/etc/liuqin-wifi.conf
sudo vi /private/etc/liuqin-wifi.conf
```

```text
ssid=YOUR_NETWORK
psk=YOUR_PASSPHRASE
```

Start or reload with `sudo launchctl kickstart -k system/org.unixnu.liuqin.wifi`.
The daemon retries after link loss. A rejected key delays the next attempt by 60 seconds.
To stop automatic joins, remove the profile and kickstart the service again. Disconnect in
Settings to end the current association. With no profile the job exits successfully.

Check `log show --last 5m --predicate 'process == "liuqin-wifi"'`, then
`ipconfig getpacket en0` and `ipconfig getifaddr en0`. Verify a lease and gateway reachability.
The profile requires DHCP and supports networks with optional or disabled protected management frames.
Device verification on 26C5035r is pending.

## How to verify

Offline (this patch set):
- `git apply --check wifiport.patch` and byte-readback of every touched file (`wc -c`).
- `python3 -m py_compile scripts/build-liuqin-gop-display-27.py`.
- Fixture identity: sha256 of `scripts/net-ether-26C5035r.json` equals sheng's, and
  `kernelcache_sha256` equals `scripts/legacy-display-26C5035r.json`'s.

CI (Codemagic `liuqin-macos-full` or GH `macos-build-liuqin.yml` steps=full):
- Build log must contain
  `Ethernet (liuqin en0): N original bindings, __ZTV14ShengEthernet matches the original 400 diversities, __ZTV19ShengWifiInterface the 346 of IOEthernetInterface`.
- kernel.json `mapping_complete: true`, no new `stubbed`/`missing` targets.

Real device (non-destructive, `fastboot boot` only):
1. Boot the macOS payload with `ethernet=1 wifi=5` (now in the override).
2. Boot log (SHLOG / `log=1` session) must show, in order:
   `ShengEthernet` started (no `ShengEthernet: not started (n)`), then
   `wifi-net: carried by en0 (ShengEthernet), hardware address <radio MAC>, ifnet attached`.
   Absence of `wifi-net: no Ethernet controller` is the Phase-1 gate.
3. `sudo bash /Library/UnixNU/Diagnostics/boot-diag.sh` (see DIAG.md) → network interfaces section must
   list `en0` with the radio's MAC; report read-back byte counts recorded below.
4. Settings → Wi-Fi: scan 2.4/5 GHz, join a WPA2 network, verify DHCP lease and traffic
   (`wifi-net: en0 address ... packets in ... out ...` line, `input stalls 0`).

## Verification byte counts (this patch, offline checks actually run)

- `git apply --check wifiport.patch`: **passes** (exit 0), patch = 68836 bytes.
- `python3 -m py_compile scripts/build-liuqin-gop-display-27.py`: exit 0.
- `porting-record.py check --device .`: 14 structured areas checked, pass.
- Full files after applying the patch (bytes): `package/ShengEthernet.cpp` 41817,
  `package/WifiAwdlIoucRing.h` 3749, `package/LegacyDisplayProbe.cpp` 53324,
  `scripts/build-liuqin-gop-display-27.py` 67728, `board.toml` 19181, `WIFIPORT.md` 8638.
- `scripts/net-ether-26C5035r.json`: 74048 bytes, sha256 as above, unchanged.
