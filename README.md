# DIM Link (`0x000000D6`) — Bidirectional 12.3" DIM ↔ IHU 3.2 Telemetry & Cluster Bridge

Zero-flash, RAM-resident Windows CE 7 ARMv7 Homebrew app for **Volvo SPA Sensus IHU 3.2** and the **12.3" Digital Instrument Module (`0x1801`)**.

> [!CAUTION]
> **Experimental LLM-built software — use entirely at your own risk.** The code and documentation in this repository were built with an LLM (AI-assisted) and have only been tested on **IHU 3.2** (`R-Car H2` / WinCE 7) with the **12.3" driver display** on a single 2020 Volvo V90 T8. Installing unofficial software or touching display/gateway interfaces on an automotive head unit can cause unexpected behavior or permanent damage. Do **not** install on IHU 3.0 or 3.1, test diagnostic features **while parked**, and read [Homebrew / SPAppstore's safety warnings](https://github.com/aaayd/SPAppstore#readme) first. Not affiliated with or endorsed by Volvo Cars.

---

## What It Does (`v0.2.2`)

1. **4-Page Strict-Live Telemetry on Sensus Tile & Fullscreen (`qml/main.qml`):**
   - Renders `--` until real vehicle signals arrive (with an optional **Demo** toggle for bench preview):
     - **66 Hz `SHCORE` (`0xE80AF000` / `0xE80AF380`, zero DoIP):** Live Engine RPM, Crank Torque (`Nm` + session peak), Propulsion Shaft Speed, and Drive/Park state via `PhysicalMemory.dll`, gated by FNV-1a (`0x7567C013`) code verification.
     - **`QtVictoriaIF.dll` (`QVICIFCarStat` + `QVICIFCarSignal`, zero DoIP):** Live vehicle speed, longitudinal G-force, compass heading, Distance-to-Empty (`km`/`mi`), instant/average consumption, trip average speed, climate sensor raw, door/sunroof states, tyre status, and day/night cluster illumination.
     - **Raw-`0x8001` Multi-Packet VCM DoIP (`198.18.32.1:13400`) + Optional UDP `:55555` Bridge:** Polite, strictly read-only UDS `0x22` poller decoding ECM (`0x1630` coolant, oil temp, boost, 12V), TCM (`0x1632` gear, ATF temp), BECM (`0x1635` T8 HV battery SoC/V/A), and DIM (`0x1801` odometer `0xDD01`), with automatic backoff when `0x62` replies are unavailable.
2. **Native 12.3" `DIM` Right-Menu + `SoundArea` Gauge Card (`host/host.cpp`, `device/dim_bridge.c`):**
   - Registers as `Category = 1` (Media) and claims `QVICIFResourceStat` Entertainment audio focus (with a toggleable silent 48 kHz PCM keepalive) so `QtArbiter.exe` routes `QIVIBuiltInDIM` (`IVIExtension.dll`) to the cluster.
   - Pushes **8 live interactive telemetry rows** into the native right-hand `DIM` App Menu (`SOME/IP` service `0x00BA` over `198.18.24.1:50000`) using a non-recursive `onGetItems` state machine, plus a live `160×160` 24-bit `.bmp` gauge card and 4 telemetry lines into the `DIM` `SoundArea`.
   - **Reverse `DIM` → `IHU` Steering-Wheel Control:** Right-keypad clicks inside the `DIM` menu (`notifySelectAppItem`) and steering-wheel media `Next`/`Prev` keys (`0x01000080..0x01000086`) switch gauge pages, toggle the center HUD, drop CSV markers, or trigger USB snapshots hands-free.
3. **Optional Tear-Free `640×480` `DTD1:` Center-Cluster Multi-Gauge HUD (`device/dim_plane.c`):**
   - **Dormant (`OFF`) by default** so stock Navigation / CarPlay maps are untouched until explicitly enabled.
   - Renders into a 64-byte-aligned cached RAM backbuffer and burst-copies visible scanlines (`y = 34..414`) into `NUGMAccess` surfaces, atomically pointing both `DTD1:` scanout registers (`0x1B6` & `0x1B7`) at the completed frame to eliminate flicker.
   - Restores Volvo's original `DTD1:` addresses on toggle-off, exit, crash (`AddVectoredExceptionHandler`), or next launch (`data\plane.own`), and yields cleanly if another projection app claims `DTD1:`.
4. **Read-Only USB Diagnostics & Snapshot Tools (`\UH*\dim-link\`):**
   - **Drop Marker:** Appends timestamped telemetry snapshots to `markers.csv`.
   - **SHCORE + CarSignal Probe:** Saves 4 KB `0xE80AF000` shared-memory snapshots (`shcore_af000_N.bin`), decoded mailbox tables (`dim_probe.txt`), and `view.log` for diffing idle vs. driving Sub-CPU mailboxes.
   - **Parked Multi-Packet VCM DoIP Check (`device/vcm_exp.c`):** Safety-gated on parked/zero speed; tests raw-`0x8001` multi-packet TCP framing, socket reuse, `0x0008` Alive-Check pulses, and alternate DoIP source addresses, writing `vcm_experiment.txt` to USB.

### Safety Design
- **Zero permanent modifications:** Writes only inside its own app `data\` directory and (when requested) `\UH*\dim-link\` on a FAT32 USB stick.
- **Cannot boot-loop the IHU:** `ServiceProcess` is intentionally omitted in [`app.conf`](app.conf), so `dimlink.exe` never autostarts at boot.
- **Strictly read-only vehicle queries:** Only UDS `0x22` (`ReadDataByIdentifier`) is ever sent—no `0x10` diagnostic session changes, `0x27` security access, `0x2E` writes, or `0x31` routines.

---

## Repository Layout

| Path | Description |
|---|---|
| [`app.conf`](app.conf) | Homebrew package metadata (`PackageID = 0x000000D6`, `Category = 1`, `IHU = 3.2`) |
| [`host/`](host/) | Freestanding WinCE 7 ARMv7 Qt 5.1 tile shell, `QIVIBuiltInDIM` bridge, and ARM division shims |
| [`device/`](device/) | `SHCORE` + `QtVictoriaIF` telemetry engine, `DTD1:` tear-free HUD plane, and raw-`0x8001` DoIP poller/probe |
| [`qml/`](qml/) | QtQuick 2.0 4-page telemetry UI (`768×1024` portrait tile & fullscreen) |
| [`icons/`](icons/) | Pillow generator (`make-icons.py`) and Sensus tile/pane PNG assets |
| [`test_qml.py`](test_qml.py) | Offscreen desktop PySide6 UI & property-binding test suite |
| [`test_arm_sim.py`](test_arm_sim.py) | Headless Unicorn ARMv7 Cortex-A15 full-binary integration test suite |

---

## Build & Offline Verification

### Prerequisites
1. **LLVM / Clang + `lld-link`** with ARMv7 Windows/MSVC target support (e.g. `brew install llvm lld` on macOS) and **Python 3** (plus [`uv`](https://docs.astral.sh/uv/) or `PySide6` / `unicorn` / `Pillow` for tests and icon generation).
2. A sibling clone of **[elliotnash/ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** at `../ihu-emmc-dump` (or pass `IHU_DUMP=/path/to/ihu-emmc-dump`), which provides the vendored [OpenIHU SDK](https://github.com/x119/OpenIHU), VBF packager, and Unicorn `ihu-tile-sim.py` simulator.

```sh
# 1. Cross-compile dimlink.exe, assemble build/pkg, and pack packages/0x000000D6-0.2.2.vbf
make
# (or: make IHU_DUMP=/path/to/ihu-emmc-dump)

# 2. Verify QML layout, strict-live "--" defaults, and signal bindings (offscreen PySide6)
QT_QPA_PLATFORM=offscreen uv run --no-project --with PySide6 python3 test_qml.py build/pkg

# 3. Run full ARMv7 Cortex-A15 binary simulation (SHCORE, QtVictoriaIF, DIM menu, and multi-packet DoIP)
uv run --script ../ihu-emmc-dump/test/sim/ihu-tile-sim.py -- --help >/dev/null 2>&1 || true
uv run --with unicorn --with capstone python3 test_arm_sim.py
```

---

## Install on Vehicle (IHU 3.2)

1. Install **[Homebrew / SPAppstore](https://github.com/aaayd/SPAppstore)** on your IHU 3.2 if not already installed.
2. Copy `packages/0x000000D6-0.2.2.vbf` into the `/vbf/` folder on a FAT32 USB drive.
3. Plug the USB drive into the car's white-outlined USB port, open **Homebrew** → **Repositories** → **Install from USB**, and install **DIM Link**.

---

## Credits & Acknowledgements

This app stands on the shoulders of the OpenIHU / Volvo SPA Sensus reverse-engineering community:

- **[x119 / OpenIHU](https://github.com/x119/OpenIHU)** & **[sls13n / sensus-sdk](https://github.com/sls13n/sensus-sdk)** — Freestanding WinCE 7 ARMv7 C runtime (`crt0`, `ihulib`) and PE/C++ import toolchain.
- **[AYastrebov (`aaayd`)](https://github.com/aaayd)** ([`SPAppstore`](https://github.com/aaayd/SPAppstore), [`sensus-apps`](https://github.com/aaayd/sensus-apps), [`sensus-slint`](https://github.com/AYastrebov/sensus-slint), `SensusAndroidAutoPlus`) — Homebrew app store & VBF installer ecosystem, Qt 5.1 `TileShell` host & ARM division runtime, and the original `DTD1:` driver-display plane technique.
- **[klusekP / SensusCarPlay-Source](https://github.com/klusekP/SensusCarPlay-Source)** — Tear-free `DTD1:` dual-register (`0x1B6`/`0x1B7`) presentation, `plane.own` crash-recovery design, and `QVICIFResourceStat` Entertainment audio-focus handling.
- **[elliotnash / ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** — SDK build/packaging integration and the Unicorn ARMv7 `ihu-tile-sim.py` simulator extended by `test_arm_sim.py`.
- **[Enzo-Amorim / sensus-apps](https://github.com/Enzo-Amorim/sensus-apps)** (`Dash`, `Ask the Car`) & **[Apex](https://github.com/Enzo-Amorim/apex)** — `0xE80AF000` `SHCORE` 66 Hz RPM/torque telemetry + FNV-1a verification, `QtVictoriaIF` (`QVICIFCarStat` / `QVICIFCarSignal`) struct layouts, and internal VCM DoIP investigation.
- **[pengee / sensus-ihu-architecture](https://github.com/pengee/sensus-ihu-architecture)**, **[sls13n / aoihu](https://github.com/sls13n/aoihu)** (`venraij` / `sls13n`), **[sls13n / sensus-ihu](https://github.com/sls13n/sensus-ihu)**, **[madboydwg / vbf-usb-pack](https://github.com/madboydwg/vbf-usb-pack)**, **[toyomsk / sensus-probe](https://github.com/toyomsk/sensus-probe)**, and **[OBDb / Volvo-V60](https://github.com/OBDb/Volvo-V60)** — Sensus IHU 3.2 architecture reference, `QIVIBuiltInDIM` / `SOME/IP` `0x00BA` documentation, VBF format research, and SPA UDS `0x22` DID documentation.

See **[`THIRD-PARTY.md`](THIRD-PARTY.md)** for component-by-component provenance and preserved upstream license notices.

---

## License

Distributed under the **GNU General Public License v3.0 or later** — see [`LICENSE`](LICENSE), [`NOTICE.txt`](NOTICE.txt), and [`THIRD-PARTY.md`](THIRD-PARTY.md).
