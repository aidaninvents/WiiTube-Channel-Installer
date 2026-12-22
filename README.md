# Wii Tube Channel Installer

Safe Homebrew Channel installer and uninstaller for the **Wii Tube Forwarder Channel** (`WTUB`).

## Features
- Detects and **blocks Wii U vWii** automatically (prevents bricking vWii with a Wii channel WAD)
- Verifies that any WAD being installed matches Title ID **`WTUB`** (`0x0001000157545542`)
- Checks whether Wii Tube (`sd:/apps/wiitube/boot.dol` or `usb:/apps/wiitube/boot.dol`) and `WTUB` are present
- **Install** and **Uninstall** `WTUB` with explicit `[A]` / `[B]` confirmation
- Contains **no Wii Common Key** (IOS performs all content decryption natively)

## Usage
1. Always have **BootMii** and **Priiloader** installed on your Wii before installing any channel WAD.
2. Copy `apps/wiitube-installer/` to your SD card (`sd:/apps/wiitube-installer/`).
3. Place your Dolphin-verified `WiiTube_Forwarder_WTUB.wad` at:
   - `sd:/wad/WiiTube_Forwarder_WTUB.wad` (or `usb:/wad/WiiTube_Forwarder_WTUB.wad`)
4. Launch **Wii Tube Channel Installer** from the Homebrew Channel.

## Building
Compiled in GitHub Actions using `ghcr.io/extremscorner/libogc2:latest` via [`.github/workflows/build.yml`](.github/workflows/build.yml).

## Open Shop Channel (OSC)
See [`osc/wiitube-installer.json`](osc/wiitube-installer.json) for the `RiftWii/apps` submission manifest.
