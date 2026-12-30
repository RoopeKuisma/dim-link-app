# Third-Party Notices & Community Credits

**DIM Link** (`0x000000D6`) as a combined work and prebuilt `.vbf` package is distributed under the **GNU General Public License v3.0 or later** ([`LICENSE`](LICENSE)). Standalone files in this repository that do not depend on GPL-covered modules carry `SPDX-License-Identifier: MIT` at their top so other MIT-licensed OpenIHU / Sensus homebrew projects may reuse them freely.

This project builds directly on the tools, SDKs, code, and reverse-engineering documentation shared by the Volvo SPA / Sensus homebrew community:

## 1. Code Included or Adapted in `dimlink.exe` / Repository

| Component | Upstream Project & Author | License | How It Is Used |
|---|---|---|---|
| WinCE 7 ARMv7 startup, runtime & headers (`crt0.c`, `ihulib.c`, `entry.s`, `<ihu/ihu.h>`) and PE build tools (`ihu-cxximports.py`, `ihu-cefix.py`, `ihu-check.py`) | **[x119/OpenIHU](https://github.com/x119/OpenIHU)** by X119 and OpenIHU contributors (building on **[sls13n/sensus-sdk](https://github.com/sls13n/sensus-sdk)** by Saki / `sls13n`), via **[elliotnash/ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** | MIT | Compiled and linked into `dimlink.exe` from `$(IHU_DUMP)/sdk`; build tools run during `make` |
| Qt 5.1 tile shell & ABI headers (`host/host.cpp`, `host/qt51.h`, `host/qt.imports`) and ARMv7 32/64-bit division & `__chkstk` shims (`host/rt64.c`) | **[aaayd/sensus-apps](https://github.com/aaayd/sensus-apps)** (`stopwatch-tile`) & **[AYastrebov/sensus-slint](https://github.com/AYastrebov/sensus-slint)** (files marked `SPDX-License-Identifier: MIT`) by AYastrebov (`aaayd`), via **[elliotnash/ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** | MIT | Adapted in `host/` (`host.cpp` extended with `QIVIBuiltInDIM` non-recursive item state machine & steering-wheel key filter) |
| Tear-free `640×480` `DTD1:` driver-display plane acquisition, dual-register scanout swap (`0x1B6` / `0x1B7` / `0x27D`), `plane.own` crash recovery (`device/dim_plane.c`), and `QVICIFResourceStat` Entertainment audio-focus vtable (`device/dim_bridge.c`) | **[klusekP/SensusCarPlay-Source](https://github.com/klusekP/SensusCarPlay-Source)** (`src/plane.h`, `src/voice.h`) by `klusekP`, after `SensusAndroidAutoPlus` by `aaayd` | GPL-3.0-or-later | Adapted in C for `device/dim_plane.c` and `device/dim_bridge.c` (governs the combined `GPL-3.0-or-later` license of `dim-link-app`) |
| `SHCORE` (`0xE80AF000` / `0xE80AF380`) 66 Hz live RPM/torque shared-memory reader + FNV-1a guard (`0x7567C013`) and `QtVictoriaIF.dll` (`QVICIFCarStat` / `QVICIFCarSignal`) struct layouts (`device/dim_bridge.c`) | **[Enzo-Amorim/sensus-apps](https://github.com/Enzo-Amorim/sensus-apps)** (`Dash`, `Ask the Car`) & **[Enzo-Amorim/apex](https://github.com/Enzo-Amorim/apex)** by Enzo and contributors | MIT | Adapted and extended in `device/dim_bridge.c` |
| Headless Unicorn ARMv7 Cortex-A15 simulator test harness (`test_arm_sim.py`) | **[elliotnash/ihu-emmc-dump](https://github.com/elliotnash/ihu-emmc-dump)** (`test/sim/ihu-tile-sim.py`) by `elliotnash` (`ihu-dump`) | MIT | Imported at test time from `$(IHU_DUMP)/test/sim/ihu-tile-sim.py` and subclassed in `test_arm_sim.py` |

## 2. Build/Packaging Tools & Research Acknowledgements (No Code Bundled)

- **[aaayd/SPAppstore](https://github.com/aaayd/SPAppstore)** (`AYastrebov` / `aaayd`) & **[madboydwg/vbf-usb-pack](https://github.com/madboydwg/vbf-usb-pack)** (`madboydwg`, MIT) — Homebrew store runtime, `ManifestFile.ini` / `store.json` manifest rules, and USB `.vbf` package container tooling (`ihu-manifest.py`, `deploy-vbf.py` invoked from `$(IHU_DUMP)/tools`).
- **[pengee/sensus-ihu-architecture](https://github.com/pengee/sensus-ihu-architecture)** (`pengee` and SensusProbe / OpenIHU contributors) — Static-analysis documentation of Sensus IHU 3.2 userland, `QtArbiter.exe`, `IVIExtension.dll` (`QIVIBuiltInDIM`), `SOME/IP` service `0x00BA` (`198.18.24.1:50000`), `QtVictoriaIF.dll`, and Sub-CPU `SHCORE` IPC.
- **[sls13n/aoihu](https://github.com/sls13n/aoihu)** (`venraij` / `sls13n`, MIT) & **[sls13n/sensus-ihu](https://github.com/sls13n/sensus-ihu)** (`sls13n`) — Sensus SPA software update delivery, VBF payload format documentation, and early SDK groundwork.
- **[toyomsk/sensus-probe](https://github.com/toyomsk/sensus-probe)** — Sensus IHU hardware/interface probing apps and community findings.
- **[OBDb/Volvo-V60](https://github.com/OBDb/Volvo-V60)** (CC BY-SA 4.0) & **[RoopeKuisma/doip-logger](https://github.com/RoopeKuisma/doip-logger)** (MIT) — Reference UDS `0x22` parameter IDs and scaling formulas for Volvo SPA powertrains (facts only; no OBDb files are copied here).

---

## 3. Preserved MIT License Texts

### OpenIHU SDK (`x119/OpenIHU`)

```text
MIT License

Copyright (c) 2026 X119 and OpenIHU contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### `aaayd/sensus-apps` & `AYastrebov/sensus-slint` (MIT-licensed host files)

```text
MIT License

Copyright (c) 2026 AYastrebov

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### `elliotnash/ihu-emmc-dump` & `madboydwg/vbf-usb-pack`

```text
MIT License

Copyright (c) 2026 ihu-dump
Copyright (c) 2026 madboydwg

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### `Enzo-Amorim/sensus-apps` (`Dash`, `Ask the Car`)

```text
MIT License

Copyright (c) 2026 Enzo and contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
