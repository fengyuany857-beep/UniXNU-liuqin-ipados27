# UniXNU-liuqin (Xiaomi Pad 6 Pro)

## macOS 27.3 Port (`macos-27.3-26C5035r`)

Alongside the device-verified iPadOS 27.0.1 target documented below, this branch carries a **macOS 27.3 (`26C5035r`, `arm64e`)** port profile for `liuqin` (`board.toml` `os_overrides."macos-27.3-26C5035r"`). Current status: the macOS **kernel and full `boot.img` have been built**, the **Wi-Fi `en0` path has been ported** (`ShengEthernet` over the original `IONetworkingFamily`, enabled with `ethernet=1`), and the GPU addon follows liuqin's **AdrenoMetal/Turnip** route (`Adreno740`/`AdrenoMetal`/`AirNir`, not sheng's `NativeMetal`/`QcomIris` components). Stage **S5** (real-device boot and hardware validation) is still pending, so no macOS hardware result is claimed yet. All iPadOS 27.0.1 documentation below is retained unchanged.

Official **UniXNU Format 2** device repository for **Xiaomi Pad 6 Pro** (`liuqin`, Qualcomm SM8475 / Snapdragon 8+ Gen 1, 12GB + 512GB) running **standalone iPadOS 27.0.1 (`24A446`, `arm64e`, `xnu-12377.121.6`)**.

For full hardware inputs, technical findings, and device-verified evidence, see the authoritative porting record in [porting.toml](porting.toml) and [reports/build73-daily-driver.md](reports/build73-daily-driver.md).

For the macOS WPA2-Personal profile, scan command and DHCP checks, see [Wi-Fi setup](WIFIPORT.md#macos-wpa2-personal-service).

## Hardware Status (`ipados-27.0.1-24A446`)

| Subsystem | Status | Notes |
| --- | --- | --- |
| **UEFI & Standalone Boot** | Verified | `uefi-sheng` (`WaipioPkg`) + `SimpleFbDxe`, Android v4 `boot.img` (161 MiB, fits 192 MiB `boot_a`), works on HyperOS without vendor DXE blobs |
| **CPU & Scheduler** | Verified | 8-core SMP (`smp=7`), 2.02 GHz E / 2.75 GHz Gold / 3.19 GHz Prime / 1.80 GHz L3, `armcpu-edge=1` + `armcpu-self-ipi=1`, screen-off standby cap |
| **Memory** | Verified | **~9.37 GiB (~10.06 GB)** usable RAM on 12 GB LPDDR5 (`6 GiB` managed + `darwinboot-memory-outside` adoption across `0x800000000..0xA80000000`) |
| **Storage (UFS 3.1)** | Verified | `ShengUfs` LUN 0, verified OS/SystemOS/App Cryptex + **440 GiB persistent APFS Data** (`data-persist=2`) |
| **Display & Backlight** | Verified | 1800×2880 flicker-free GPU presentation (`dpu-scanout=0`, `fb-gpu=1`, ~62 FPS) + KTZ8866 brightness slider & automatic wake backlight restore |
| **GPU (Adreno 730)** | Verified | GMU 730.1 + ZAP + Turnip/Metal + **13-level GPU DCVS (`gpu-dcvs=1`, 220–900 MHz + 220 MHz screen-off floor)** |
| **Fast Boot (`SoftwareAES`)** | Verified | 24A446 `IOAESAccelerator` unblocks `AppleImage4` on `/defaults` (`IOKit busy 0` at 50 s, eliminates 240 s boot stall) |
| **Touch & Buttons** | Verified | Novatek NT36532 dual-cascade 16-bit full-screen multi-touch (`touch-fw=0` CSOT / `touch-fw=1` Tianma) + PMIC power/volume buttons |
| **Wi-Fi (QCA6490)** | Verified | PCIe0 + MHI + `ath11k`, **Wi-Fi 5 (802.11ac 80 MHz, 866 Mbps)**, 2.4/5 GHz scan, WPA2, DHCP IPv4, 0 drops |
| **Bluetooth (QCA6490)** | Verified | **QCA6490 UART20 (`QcaBluetooth`, 3.2 Mbps + IBS + `hpbtfw21.tlv`/`hpnv21g.bin`)**, `bluetoothd` + `BlueTool`, BLE & Classic discovery verified |
| **Audio (Speakers + Mic)** | Verified | **4×CS35L41 quad speakers + WCD938x SoundWire v1.7.0 onboard microphone (`audio=5`)** + ADSP AudioReach + `ShengAudio.driver` HAL |
| **Thermal, Battery & USB** | Verified | **SM8475 TSENS dual-controller thermal pressure (`thermal=1 thermal-level=1`)** + ADSP PMIC GLINK battery telemetry (idle draw down to -457 mA) + DWC3 USB OTG |
| **Video Decode / IMU** | Planned / Unsupported | SM8475 VPU2 (Iris HFI Gen1) VideoToolbox & deep `platform-sleep=1` pending; no ADSP SSC gyroscope driver (use AssistiveTouch Rotate) |

## Panel Vendor Note (`touch-fw`)

Xiaomi Pad 6 Pro ships with two NT36532 dual-chip cascade LCD panels:
- **Tianma (天马, `pid=0x5974`)**: `touch-fw=1` (default in `board.toml`)
- **CSOT (华星, `pid=0x5973`)**: `touch-fw=0`

Using the wrong vendor firmware causes left/right half-screen touch inversion; simply switch `touch-fw=0` or `touch-fw=1` in `board.toml`.

## Building (`macos-26` GitHub Actions)

1. Fork or clone this repository and add the repository secret `UNIXNU_UNIQUE_CHIP_ID` (8 hex digits).
2. Adjust `[userdata]` (`last_lba`) and `data_gib` in `board.toml` if your tablet is the 128 GB or 256 GB SKU (default is 512 GB, `data_gib = 440`).
3. Trigger `.github/workflows/macos-build.yml` (`workflow_dispatch`) and download the `liuqin-ipados27-bootimg` artifact.

## Safe Testing & Standalone Installation

1. **Test non-destructively in RAM first** (never overwrites any partition):
   ```bash
   fastboot --set-active=a
   fastboot boot boot.img
   ```
2. **Initialize the persistent APFS Data volume once**: pass `data-reset=1` on the first boot (or use the UEFI menu reset option), then boot normally with `data-persist=2`.
3. **Standalone PC-free installation (optional)**: back up your stock `boot_a` partition first, verify its SHA-256, and then flash:
   ```bash
   fastboot --set-active=a
   fastboot flash boot_a boot.img
   fastboot reboot
   ```
   To restore stock HyperOS at any time, flash your backed-up stock `boot_a.img` back to `boot_a`.

## References

- [UniXNU Documentation](https://unixnu.com/)
- [Device Porting Record (`porting.toml`)](porting.toml)
- [Build 73 Verification Report](reports/build73-daily-driver.md)
