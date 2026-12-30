# DIM Link (`0x000000D6`) — Bidirectional 12.3" DIM ↔ IHU 3.2 Performance & Hybrid Telemetry

Zero-flash, RAM-resident, **100% zero-dongle** Windows CE 7 ARMv7 Homebrew app for **Volvo SPA Sensus IHU 3.2** and the **12.3" Digital Instrument Module (`0x1801`)**.

> [!CAUTION]
> **Experimental LLM-built software — use entirely at your own risk.** The code and documentation in this repository were built with an LLM (AI-assisted) and have only been tested on **IHU 3.2** (`R-Car H2` / WinCE 7) with the **12.3" driver display** on a single 2020 Volvo V90 T8. Installing unofficial software or touching display interfaces on an automotive head unit can cause unexpected behavior or permanent damage. Do **not** install on IHU 3.0 or 3.1, and read [Homebrew / SPAppstore's safety warnings](https://github.com/aaayd/SPAppstore#readme) first. Not affiliated with or endorsed by Volvo Cars.

---

## What It Does (`v0.2.3`)

1. **Zero-Dongle Strict-Live Telemetry on 9" Sensus Tile & Fullscreen (`qml/main.qml`):**
   - Renders `--` until real vehicle signals arrive (with an optional **Force Demo** toggle for bench preview), requiring **no OBD-II dongle** and **zero network sockets**:
     - **66 Hz `SHCORE` (`0xE80AF000` / `0xE80AF380`):** Live Engine RPM, Crankshaft Torque (`Nm` + session peak), computed **Mechanical Power (`HP` & `0.1 kW` + session peak)**, Propulsion Shaft Speed, Drive/Park state, and **6-state T8 Twin-Engine Propulsion Mode** (`PARK`, `ICE IDLE`, `EV READY`, `PURE EV`, `REGEN BRAKING`, `TWIN-ENGINE AWD`) via `PhysicalMemory.dll`, gated by FNV-1a (`0x7567C013`) code verification.
     - **`QtVictoriaIF.dll` (`QVICIFCarStat` + `QVICIFCarSignal` + `QVICIFLocation`):** Live vehicle speed + session **Top Speed**, **auto-armed `0–100 km/h` (`0–60 mph`) acceleration stopwatch**, **2-axis Longitudinal + Centripetal Cornering G-Meter** (with peak combined G), **precision GNSS trip distance (`0.01 km`, latitude-cosine corrected, never logging coordinates)**, compass heading, Distance-to-Empty (`km`/`mi`), instant/average fuel flow, trip average speed, climate sensor, door/tailgate/sunroof states, cluster illumination (`0..15`), and power mode.
     - **`AppSettingLib.dll` (`APS_SharedMemoryCarConfigGetter` + `APS_UserDataSetting`):** Read-only shared-memory access to Fuel Tank Capacity (`L`), Polestar Level, Driver Temp Setpoint, APS Fuel Consumption mirrors, and Tyre Pressures (when direct TPMS is fitted; `ITPMS OK` otherwise).
2. **Native 12.3" `DIM` Right-Menu + `SoundArea` Gauge Card (`host/host.cpp`, `device/dim_bridge.c`):**
   - Registers as `Category = 1` (Media) and claims `QVICIFResourceStat` Entertainment audio focus (with a toggleable silent 48 kHz PCM keepalive) so `QtArbiter.exe` routes `QIVIBuiltInDIM` (`IVIExtension.dll`) to the cluster.
   - Pushes **8 live interactive telemetry rows** into the native right-hand `DIM` App Menu using a non-recursive `onGetItems` state machine, plus a live `160×160` 24-bit `.bmp` gauge card and 4 telemetry lines into the `DIM` `SoundArea`.
   - **Reverse `DIM` → `IHU` Steering-Wheel Control:** Right-keypad clicks inside the `DIM` menu (`notifySelectAppItem`) and steering-wheel media `Next`/`Prev` keys (`0x01000080..0x01000086`) switch gauge pages, reset peaks/trip/`0–100`, toggle the center HUD, drop CSV snapshots, or save USB dumps hands-free.
3. **Optional Tear-Free `640×480` `DTD1:` Center-Cluster Multi-Gauge HUD (`device/dim_plane.c`):**
   - **Dormant (`OFF`) by default** so stock Navigation / CarPlay maps are untouched until explicitly enabled.
   - Displays **4 switchable 5-bar HUD pages** (`Powertrain`, `Performance`, `Hybrid & Trip`, `Cabin & Chassis`) plus a live top-right T8 propulsion badge inside the cluster center corridor (`x = 124..516, y = 78..404`).
   - Renders into a 64-byte-aligned cached RAM backbuffer and burst-copies visible scanlines (`y = 34..414`) into `NUGMAccess` surfaces, atomically pointing both `DTD1:` scanout registers (`0x1B6` & `0x1B7`) at the completed frame to eliminate flicker.
   - Restores Volvo's original `DTD1:` addresses on toggle-off, exit, crash (`AddVectoredExceptionHandler`), or next launch (`data\plane.own`), and yields cleanly if another projection app claims `DTD1:`.
4. **Read-Only USB Diagnostics & Snapshot Tools (`\UH*\dim-link\`):**
   - **Reset Peaks, Trip & `0–100`:** Clears session peak power/torque/G, best `0–100` run, and GNSS trip meter with 1 tap on either screen.
   - **Log Snapshot:** Appends timestamped telemetry rows to `markers.csv` (zero GPS coordinates written).
   - **Dump `SHCORE` + `APS` → USB:** Saves 4 KB `0xE80AF000` shared-memory snapshots (`shcore_af000_N.bin`) and decoded `SHCORE` + `QtVictoriaIF` + `APS` summaries (`dim_probe.txt`).

### Safety Design
- **Zero permanent modifications:** Writes only inside its own app `data\` directory and (when requested) `\UH*\dim-link\` on a FAT32 USB stick.
- **Cannot boot-loop the IHU:** `ServiceProcess` is intentionally omitted in [`app.conf`](app.conf), so `dimlink.exe` never autostarts at boot.
- **Zero CAN / DoIP bus traffic:** Reads strictly local IHU shared-memory and read-only HMI/APS getters (`ws2.dll` and `iphlpapi.dll` are not even imported).

---

## Repository Layout

| Path | Description |
|---|---|
| [`app.conf`](app.conf) | Homebrew package metadata (`PackageID = 0x000000D6`, `VersionName = 0.2.3`, `Category = 1`, `IHU = 3.2`) |
| [`host/`](host/) | Freestanding WinCE 7 ARMv7 Qt 5.1 tile shell, `QIVIBuiltInDIM` bridge, and ARM division shims |
| [`device/`](device/) | 66 Hz `SHCORE` + `QtVictoriaIF` + `AppSettingLib` telemetry engine and tear-free `DTD1:` 4-page HUD |
| [`qml/`](qml/) | QtQuick 2.0 3-card telemetry UI (`768×1024` portrait tile & fullscreen) |
| [`icons/`](icons/) | Pillow generator (`make-icons.py`) and Sensus tile/pane PNG assets |
| [`packages/`](packages/) | Prebuilt installable VBF package (`0x000000D6-0.2.3.vbf`) |
| [`test_qml.py`](test_qml.py) | Offscreen desktop PySide6 UI & property-binding test suite |
| [`test_arm_sim.py`](test_arm_sim.py) | Headless Unicorn ARMv7 Cortex-A15 full-binary integration test suite |

---

## Build & Offline Verification

### Prerequisites
1. **LLVM / Clang + `lld-link`** with ARMv7 Windows/MSVC target support (e.g. `brew install llvm lld` on macOS) and **Python 3** (plus [`uv`](https://docs.astral.sh/uv/) or `PySide6` / `unicorn` / `Pillow` for tests and icon generation).
2. A sibling clone of **[elliotnash/ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** at `../ihu-emmc-dump` (or pass `IHU_DUMP=/path/to/ihu-emmc-dump`), which provides the vendored [OpenIHU SDK](https://github.com/x119/OpenIHU), VBF packager, and Unicorn `ihu-tile-sim.py` simulator.

```sh
# 1. Cross-compile dimlink.exe, assemble build/pkg, and pack packages/0x000000D6-0.2.3.vbf
make
# (or: make IHU_DUMP=/path/to/ihu-emmc-dump)

# 2. Verify QML layout, strict-live "--" defaults, and signal bindings (offscreen PySide6)
QT_QPA_PLATFORM=offscreen uv run --no-project --with PySide6 python3 test_qml.py build/pkg

# 3. Run full ARMv7 Cortex-A15 binary simulation (SHCORE, QtVictoriaIF, GNSS trip, APS & DIM menu)
uv run --no-project --with unicorn --with pillow python3 test_arm_sim.py
```

---

## Install on Vehicle (IHU 3.2)

1. Install **[Homebrew / SPAppstore](https://github.com/aaayd/SPAppstore)** on your IHU 3.2 if not already installed.
2. Copy `packages/0x000000D6-0.2.3.vbf` into the `/vbf/` folder on a FAT32 USB drive.
3. Plug the USB drive into the car's white-outlined USB port, open **Homebrew** → **Repositories** → **Install from USB**, and install **DIM Link**.

---

## Credits & Acknowledgements

This app stands on the shoulders of the OpenIHU / Volvo SPA Sensus reverse-engineering community:

- **[x119 / OpenIHU](https://github.com/x119/OpenIHU)** & **[sls13n / sensus-sdk](https://github.com/sls13n/sensus-sdk)** — Freestanding WinCE 7 ARMv7 C runtime (`crt0`, `ihulib`) and PE/C++ import toolchain.
- **[AYastrebov (`aaayd`)](https://github.com/aaayd)** ([`SPAppstore`](https://github.com/aaayd/SPAppstore), [`sensus-apps`](https://github.com/aaayd/sensus-apps), [`sensus-slint`](https://github.com/AYastrebov/sensus-slint), `SensusAndroidAutoPlus`) — Homebrew app store & VBF installer ecosystem, Qt 5.1 `TileShell` host & ARM division runtime, and the original `DTD1:` driver-display plane technique.
- **[klusekP / SensusCarPlay-Source](https://github.com/klusekP/SensusCarPlay-Source)** — Tear-free `DTD1:` dual-register (`0x1B6`/`0x1B7`) presentation, `plane.own` crash-recovery design, and `QVICIFResourceStat` Entertainment audio-focus handling.
- **[elliotnash / ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** — SDK build/packaging integration and the Unicorn ARMv7 `ihu-tile-sim.py` simulator extended by `test_arm_sim.py`.
- **[Enzo-Amorim / sensus-apps](https://github.com/Enzo-Amorim/sensus-apps)** (`Dash`, `Ask the Car`) & **[Apex](https://github.com/Enzo-Amorim/apex)** — `0xE80AF000` `SHCORE` 66 Hz RPM/torque telemetry + FNV-1a verification and `QtVictoriaIF` (`QVICIFCarStat`, `QVICIFCarSignal`, `QVICIFLocation`) struct/callback layouts.
- **[pengee / sensus-ihu-architecture](https://github.com/pengee/sensus-ihu-architecture)**, **[sls13n / aoihu](https://github.com/sls13n/aoihu)** (`venraij` / `sls13n`), **[sls13n / sensus-ihu](https://github.com/sls13n/sensus-ihu)**, **[madboydwg / vbf-usb-pack](https://github.com/madboydwg/vbf-usb-pack)**, and **[toyomsk / sensus-probe](https://github.com/toyomsk/sensus-probe)** — Sensus IHU 3.2 architecture reference, `QIVIBuiltInDIM` / `SOME/IP` `0x00BA` & `AppSettingLib.dll` (`APS`) documentation, and VBF format research.

See **[`THIRD-PARTY.md`](THIRD-PARTY.md)** for component-by-component provenance and preserved upstream license notices.

---

## License

Distributed under the **GNU General Public License v3.0 or later** — see [`LICENSE`](LICENSE), [`NOTICE.txt`](NOTICE.txt), and [`THIRD-PARTY.md`](THIRD-PARTY.md).
