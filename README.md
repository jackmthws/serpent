# Serpent

Bootloader unlock and re-lock tool for the **onn. 8 Core** tablet (`onn8Core` / model `36018340` / `bengal`).

> **WARNING:** Unlocking or re-locking the bootloader **erases all personal data** on your tablet and may void your warranty or brick your device. Back up everything important before proceeding. Serpent is provided **"AS IS"** with no warranty or guarantee.

## Supported Devices & Firmware

- **Device**: onn. 8 Core (`ro.product.device=onn8Core`, `ro.product.model=36018340`, `ro.product.board=bengal`)
- **Supported stock builds** (`ro.build.version.incremental`):
  - `29_user` (`1766852184`)
  - `31_user` (`1769528376`)
  - `34_user` (`1777009190`)
  - `37_user` (`1784611930`)

Stage 1 checks your device properties and stock recovery hash before modifying anything and will refuse to run on unsupported devices or firmware builds.

## Prerequisites

- A **pre-rooted** tablet with working `su` (follow the rooting guide for your device first)
- At least **20% battery**
- At least **400 MB free space** in `/data/local/tmp`
- No pending Virtual A/B OTA merge (if you just updated, wait a few minutes after reboot)
- For PC launch: [Android Platform Tools (`adb`)](https://developer.android.com/tools/releases/platform-tools) installed and USB Debugging enabled

## Usage

### Option A: From a PC over ADB

Extract the release zip and run the launcher for your OS:

**Windows (Command Prompt / PowerShell):**
```bat
serpent-adb.bat            :: unlock bootloader
serpent-adb.bat lock       :: re-lock bootloader
```

**macOS / Linux:**
```sh
./serpent-adb.sh           # unlock bootloader
./serpent-adb.sh lock      # re-lock bootloader
```

### Option B: Directly on the tablet (no PC)

Download `serpent.sh` onto the tablet (for example into `/sdcard/Download`) and run it from a root shell (e.g., Termux):

```sh
su -c "sh /sdcard/Download/serpent.sh"        # unlock bootloader
su -c "sh /sdcard/Download/serpent.sh lock"   # re-lock bootloader
```

`serpent.sh` verifies its own SHA-256 checksum, extracts to `/data/local/tmp`, and cleans up after itself.

## What Happens During the Process

1. **Stage 1 (Android)**: Runs preflight checks (device/firmware, lock state, battery, Virtual A/B state, free space, stock recovery hash), backs up your GPT and stock recovery, prepares a single-use recovery payload, and reboots into recovery.
2. **Stage 2 (Recovery)**:
   - Immediately restores your **stock GPT**, clears the **BCB**, and restores your **stock recovery** before showing any UI.
   - Displays the confirmation prompt on screen. Use the **Volume keys** to choose an option and the **Power button** to confirm (defaults to **DO NOT UNLOCK/LOCK** and auto-cancels after 120 seconds).
   - If you cancel or let it time out, your bootloader state and data remain untouched and the tablet reboots into Android.
   - If you confirm, Serpent updates Keymaster DeviceInfo in RPMB and hands off to stock recovery to factory-reset `/data` and reboot.

## Re-locking (`lock`)

Locking a bootloader on modified partitions can permanently brick the device. In `lock` mode, Serpent verifies **every partition on both slots** (static partitions on both slots + dynamic partitions on the active slot in Android, re-verified against physical partitions in recovery) against known-stock firmware hashes:

- If any partition does not match a known-stock build, stage 1 refuses before flashing anything.
- If recovery verification fails, Serpent displays **BOOTLOADER LOCK ABORTED** and reboots without modifying the lock state or erasing data.

## Environment Overrides

- `SERPENT_FORCE=1` — bypass the lock-state and minimum-battery preflight checks
- `SERPENT_MIN_BATTERY=N` — override minimum battery percentage (default `20`)
- `LOG_LEVEL=DEBUG|INFO|WARN|ERROR` — control log verbosity (default `INFO`)
- `NO_COLOR=1` or `SERPENT_COLOR=0` — disable ANSI colors

## Building from Source

Requires the Android NDK (`ANDROID_NDK_HOME`, auto-detects `darwin-x86_64` and `linux-x86_64`), `curl`, `unzip`, and `zip`:

```sh
./build.sh            # builds serpent.tar.gz, serpent.sh, and release/serpent-v<ver>.zip
./build.sh --hold     # diagnostic build: keeps recovery alive with ADB (no wipe/reboot)
```

## Credits

Serpent was made possible by:
- **[jackmthws](https://github.com/jackmthws)** (Developer)
- **[R0rt1z2](https://github.com/R0rt1z2)** (Packaging assistance)
- **[drakeerv](https://github.com/drakeerv)** (NoAVB PoC adaptation)
- **[LittlenineEnnea](https://github.com/LittlenineEnnea)** (NoAVB PoC)

### AI Usage

Serpent was developed with Google's Gemini 4 Neon and Tencent's Hy4 in order to take the unlock from a proof-of-concept to an end-to-end solution for bootloader unlocking the onn 8.1" Core.

## License

Serpent is licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE) for the full text and [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) for third-party component notices (`magiskboot` v31.1 and Android NDK).
