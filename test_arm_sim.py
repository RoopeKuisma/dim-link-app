#!/usr/bin/env python3
"""Headless Unicorn ARMv7 Cortex-A15 full-system verification for DIM Link v0.2.3.

Verifies the real compiled ARMv7 WinCE binary end-to-end without external hardware:
  1. Zero network/socket imports (`ws2.dll` / `iphlpapi.dll` completely absent).
  2. 66 Hz SHCORE `0xE80AF380` decoding + mechanical crankshaft Power (`HP` & `kW`)
     and T8 Twin-Engine propulsion mode classification.
  3. `QVICIFCarStat` speed/heading progression (`0 -> 52 -> 105 km/h` with yaw rate),
     verifying auto-armed `0-100 km/h` stopwatch, Top Speed, Longitudinal G & Lateral G.
  4. `QVICIFLocation` GNSS milli-arcsecond fix integration (`~250 m` north step).
  5. `AppSettingLib.dll` (`APS_SharedMemoryCarConfigGetter` + `APS_UserDataSetting`)
     read-only shared-memory getters (`70 L` tank, `21.5 C` driver temp, `250 kPa` tyres).
  6. Non-recursive `QIVIBuiltInDIM` menu + `SoundArea` BMP card, steering-wheel media keys,
     USB `dim_probe.txt` + `markers.csv` export, and 1-tap `wantsReset` clearing peaks/trip/0-100!
"""
import ctypes as C
import importlib.util
import os
import shutil
import struct
import sys
import tempfile
import types
from pathlib import Path

IHU_DUMP = Path(os.environ.get("IHU_DUMP", Path(__file__).resolve().parent.parent / "ihu-emmc-dump"))
SIM_DIR = IHU_DUMP / "test/sim"

fake_glfw = types.ModuleType("glfw")
fake_glfw.PRESS = 1
fake_glfw.KEY_F, fake_glfw.KEY_T, fake_glfw.KEY_H = 70, 84, 72
for _fn in ("make_context_current", "swap_interval", "set_mouse_button_callback",
            "set_cursor_pos_callback", "set_key_callback", "wait_events_timeout", "poll_events"):
    setattr(fake_glfw, _fn, lambda *a: None)
fake_glfw.window_should_close = lambda *a: False
sys.modules["glfw"] = fake_glfw

orig_cdll = C.CDLL
class DummyGL:
    def __getattr__(self, _name):
        return lambda *a: 0
C.CDLL = lambda name, *a, **kw: DummyGL() if "GLESv2" in str(name) else orig_cdll(name, *a, **kw)

spec = importlib.util.spec_from_file_location("tile_sim", SIM_DIR / "ihu-tile-sim.py")
TS = importlib.util.module_from_spec(spec)
spec.loader.exec_module(TS)

SH_CODE_17 = bytes.fromhex("4484118046840c65458418450c605b2011")


class FullCarTileSim(TS.TileSim):
    def __init__(self, o):
        self.dim_items = {}
        self.set_num_calls = 0
        self.in_get_items = False
        self.recursive_set_num = False
        self.now_playing = None
        self.event_filter_obj = 0
        self.carstat_cb = 0
        self.carsig_cb = 0
        self.loc_cb = 0
        self.aud_cb = 0
        self.aps_dtor_calls = 0
        self.pmem_pages = {}
        super().__init__(o)
        self.eglCreateWindowSurface = lambda *a: 1
        self.eglSwapBuffers = lambda *a: 1
        self.WaitForSingleObject = lambda *a: 0
        self.AddVectoredExceptionHandler = lambda *a: 1
        self.CeSetThreadPriority = lambda *a: 1

        # Verify zero socket/DoIP DLL imports in v0.2.3
        imported_dlls = {dl for dl, _ in self.stubs}
        assert "ws2.dll" not in imported_dlls, f"unexpected ws2.dll import in {imported_dlls}"
        assert "iphlpapi.dll" not in imported_dlls, f"unexpected iphlpapi.dll import in {imported_dlls}"

        p_words = bytearray(0x1000)
        struct.pack_into("<II", p_words, 0x0B20, 0xE63A0000, 0x00002000)
        p_code = bytearray(0x1000)
        p_code[0x0132:0x0132 + 17] = SH_CODE_17
        p_vals = bytearray(0x1000)
        msg = bytearray(0x28)
        struct.pack_into("<I", msg, 0, 0x23)
        msg[4:7] = b"\x30\x00\x0F"
        struct.pack_into("<H", msg, 4 + 5, 6000)             # 3000 RPM
        struct.pack_into("<H", msg, 4 + 0x0C, 0x4000 + 1820) # +1820 shaft speed
        struct.pack_into("<H", msg, 4 + 0x0E, 2047 + 60)     # +240 Nm -> 103 HP / 75.4 kW!
        msg[4 + 0x13] = 1                                    # Drive (D)
        p_vals[0x0380:0x0380 + 0x28] = msg

        for phys, raw in ((0xE8080000, p_words), (0xE809C000, p_code), (0xE80AF000, p_vals)):
            guest_p = self.alloc(0x1000)
            self.wr(guest_p, bytes(raw))
            self.pmem_pages[phys] = guest_p

    def find(self, dll, name):
        if dll == "qtvictoriaif.dll":
            short = name.split("@@")[0].lstrip("?")
            return getattr(self, "vic_" + short.replace("@", "_"), None)
        if dll == "appsettinglib.dll":
            if name.startswith("??0"):
                return lambda this, *_: this
            if name.startswith("??1"):
                def _dtor(*_):
                    self.aps_dtor_calls += 1
                    return 0
                return _dtor
            short = name.split("@@")[0].lstrip("?")
            return getattr(self, "aps_" + short.replace("@", "_"), None)
        if dll == "coredll.dll" and name.startswith("waveOut"):
            return getattr(self, "wav_" + name, None)
        if dll == "coredll.dll" and name in ("LoadKernelLibrary", "KernelLibIoControl", "ReadProcessMemory"):
            return getattr(self, "pm_" + name, None)
        return super().find(dll, name)

    def pm_LoadKernelLibrary(self, name, *_):
        return 0x7701 if "physicalmemory" in self.wstr(name).lower() else 0
    def pm_KernelLibIoControl(self, drv, ioctl, inbuf, inlen, outbuf, outlen, got_ptr, *_):
        if drv != 0x7701: return 0
        if ioctl == 1:
            phys, _sz = struct.unpack("<II", self.rd(inbuf, 8))
            gp = self.pmem_pages.get(phys, 0)
            if not gp: return 0
            self.w32(outbuf, gp)
            if got_ptr: self.w32(got_ptr, 4)
            return 1
        return 1 if ioctl == 2 else 0
    def pm_ReadProcessMemory(self, proc, src, dst, n, got_ptr, *_):
        self.wr(dst, self.rd(src, n))
        if got_ptr: self.w32(got_ptr, n)
        return 1

    def wav_waveOutOpen(self, phout, *_): self.w32(phout, 0x8801); return 0
    def wav_waveOutPrepareHeader(self, *_): return 0
    def wav_waveOutUnprepareHeader(self, *_): return 0
    def wav_waveOutWrite(self, hout, hdr, *_):
        self.w32(hdr + 16, self.r32(hdr + 16) | 1)
        return 0
    def wav_waveOutReset(self, *_): return 0
    def wav_waveOutClose(self, *_): return 0

    # QtVictoriaIF: CarStat + CarSignal + Location + Media
    def vic_GetInstance_QVICIFCarStat(self, *_): return 0x9100
    def vic_Initialize_QVICIFCarStat(self, *_): return 0
    def vic_AddEventCallback_QVICIFCarStat(self, this, cb, *_): self.carstat_cb = cb; return 1
    def vic_DeleteEventCallback_QVICIFCarStat(self, *_): self.carstat_cb = 0; return 1
    def vic_RequestNotificationSetCarStat(self, *_): return 0
    def vic_RequestNotificationSetCarStat_QVICIFCarStat(self, *_): return 0

    def vic_GetInstance_QVICIFCarSignal(self, *_): return 0x9200
    def vic_Initialize_QVICIFCarSignal(self, *_): return 0
    def vic_AddEventCallback_QVICIFCarSignal(self, this, cb, *_): self.carsig_cb = cb; return 1
    def vic_DeleteEventCallback_QVICIFCarSignal(self, *_): self.carsig_cb = 0; return 1
    def vic_RequestPowerModeStatus_QVICIFCarSignal(self, *_):
        if self.carsig_cb:
            vtbl = self.r32(self.carsig_cb)
            pm_fn = self.r32(vtbl + 4 * 3)
            self.todo.append((pm_fn, self.carsig_cb, 6, 0, 0))
        return 0
    def vic_GetInfo_QVICIFCarSignal(self, this, out_ptr, *_):
        raw = struct.pack("<iBBBBBBBBiiiiiii", 1, 12, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 62, 57, 74, 524)
        self.wr(out_ptr, raw)
        return out_ptr
    def vic_GetInfoExtension_QVICIFCarSignal(self, this, out_ptr, *_):
        raw = struct.pack("<5B4BBHBB", 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 215, 1, 0)
        self.wr(out_ptr, raw)
        return out_ptr

    def vic_GetInstance_QVICIFLocation(self, *_): return 0x9500
    def vic_Initialize_QVICIFLocation(self, *_): return 0
    def vic_SetOnEventCallback_QVICIFLocation(self, this, cb, *_): self.loc_cb = cb; return 1
    def vic_SetOffEventCallback_QVICIFLocation(self, *_): self.loc_cb = 0; return 1
    def vic_RequestGNSSData_QVICIFLocation(self, *_): return 1

    def vic_GetInstance_QVICIFResourceStat(self, *_): return 0x9300
    def vic_GetInstance_QVICIFMedia(self, *_): return 0x9400
    def vic_SetOnEventCallback_QVICIFResourceStat(self, this, cb, *_): self.aud_cb = cb; return 1
    def vic_GetWaveDeviceId_QVICIFMedia(self, this, kind, out_dev, *_): self.w32(out_dev, 2); return 1
    def vic_RequestAudioOutputEntertainment_QVICIFResourceStat(self, *_):
        if self.aud_cb:
            vtbl = self.r32(self.aud_cb)
            cb4 = self.r32(vtbl + 4 * 4)
            self.todo.append((cb4, self.aud_cb, 1, 0, 0))
        return 1
    def vic_ReleaseAudioOutputEntertainment_QVICIFResourceStat(self, *_): return 1
    def vic_ReportStoppedOutEntertainment_QVICIFResourceStat(self, *_): return 1

    # AppSettingLib: APS_SharedMemoryCarConfigGetter + APS_UserDataSetting
    def aps_GetFuelTankVolume_APS_SharedMemoryCarConfigGetter(self, *_): return 70
    def aps_GetPolestarLevel_APS_SharedMemoryCarConfigGetter(self, *_): return 1
    def aps_GetTempDriver_APS_UserDataSetting(self, *_): return 215
    def aps_GetCurrentFuelConsumption_APS_UserDataSetting(self, *_): return 58
    def aps_GetAvgFuelConsumption_APS_UserDataSetting(self, *_): return 64
    def aps_GetTirePressure_APS_UserDataSetting(self, this, wheel_idx, *_): return 100  # 250 kPa

    def q_installEventFilter_QObject(self, watched, filt, *_): self.event_filter_obj = filt; return 0
    def q_type_QEvent(self, ev, *_): return self.r32(ev)
    def q_key_QKeyEvent(self, ev, *_): return self.r32(ev + 4)
    def q_isAutoRepeat_QKeyEvent(self, ev, *_): return self.r32(ev + 8)
    def q_eventFilter_QObject(self, *_): return 0

    def slots_any(self, obj):
        code = self.r32(self.r32(obj))
        meta = self.find_meta(code)
        sup, strs, data, call = struct.unpack("<4I", self.rd(meta, 16))
        if sup != self.super_meta: self.problem("meta-object missing superdata")
        def text(i):
            ref, n, _, off = struct.unpack("<iiIi", self.rd(strs + 16 * i, 16))
            s = self.rd(strs + 16 * i + off, n + 1)
            return s[:-1].decode()
        u = lambda i: self.r32(data + 4 * i)
        tmap = {2: "int", 3: "uint"}
        out = {}
        for m in range(u(4)):
            nm, argc, par, _, _flags = (u(u(5) + 5 * m + k) for k in range(5))
            sig = f"{text(nm)}({','.join(tmap[u(par + 1 + k)] for k in range(argc))})"
            out[sig] = m
        return out, call

    def q_connect_QObject(self, ret, sender, signal, recv, slot, how, *_):
        sig, sl = self.cstr(signal).decode(), self.cstr(slot).decode()
        slots, call = self.slots_any(recv)
        ok = sl[:1] == "1" and sl[1:] in slots
        if not ok:
            self.problem(f"cannot connect {sig} -> {sl}; slots={list(slots)}")
        else:
            self.links[sig[1:].split("(")[0]] = (recv, call, slots[sl[1:]])
        self.w32(ret, int(ok))
        return ret

    def q_0QIVIBuiltInDIM(self, o, *_): self.dim_obj = o; return o
    def q_requestSetAppItemInfoNum_QIVIBuiltInDIM(self, this, total, cur, *_):
        if self.in_get_items:
            self.recursive_set_num = True
            self.problem("BUG: requestSetAppItemInfoNum called recursively inside onGetItems!")
        self.set_num_calls += 1
        return 0
    def q_requestSetAppItemInfo_QIVIBuiltInDIM(self, this, start, count, items, *_):
        count &= 0xFF
        for i in range(count):
            self.dim_items[self.r32(items + i * 8)] = self.string(items + i * 8 + 4)
        return 1
    def q_requestAppItemInfoChanged_QIVIBuiltInDIM(self, *_): return 0
    def q_requestSetCurrentAppItem_QIVIBuiltInDIM(self, *_): return 0
    def q_requestSetNowPlayingInfo_QIVIBuiltInDIM(self, this, s0, s1, s2, s3, s4, *_):
        self.now_playing = tuple(self.string(x) for x in (s0, s1, s2, s3, s4))
        return 0


def main():
    pkg_src = Path(__file__).resolve().parent / "build/pkg"
    tmp = Path(tempfile.mkdtemp(prefix="dimlink_sim_"))
    try:
        (tmp / "Windows").mkdir(parents=True)
        (tmp / "Windows/coredll.dll").write_bytes(b"MZ")
        (tmp / "UH0").mkdir(parents=True)
        pkg_dst = tmp / "HDD3/Qt/0x000000D6/app"
        (pkg_dst / "qml").mkdir(parents=True)
        for fn in ("dimlink.exe", "tile.png", "mini.png", "icon.png", "app_pane.png"):
            shutil.copy2(pkg_src / fn, pkg_dst / fn)
        for fn in ("main.qml", "Button.qml"):
            shutil.copy2(pkg_src / "qml" / fn, pkg_dst / "qml" / fn)

        class Opts:
            exe = str(pkg_dst / "dimlink.exe")
            id = 0xD6
            tap, drag, hold, shot = [], [], [], []
            state = [(0.10, 2), (0.25, 3), (0.50, 4)]
            signal = [(1.45, "wantsProbe"), (1.65, "wantsMarker"), (1.95, "wantsReset")]
            without = ["graphicslib.dll"]
            exit_after = 3.00
            root = tmp
            sdk = IHU_DUMP / "sdk"
            cpu = "a15"
            trace = False
            screen = (768, 1024)
            args = '0x00000004 0x000000d6 "" "" 0:3:1:0:0x0a:2'

        sim = FullCarTileSim(Opts)

        stage = [0]
        pre_reset_props = {}
        orig_qt_next = sim.qt_next

        def push_gps(lon_mas, lat_mas):
            fix_fn = sim.r32(sim.r32(sim.loc_cb) + 4 * 1)
            sim.todo.append((fix_fn, sim.loc_cb, lon_mas, lat_mas, 0))

        def push_speed(spd_kmh, hdg_10):
            moved_fn = sim.r32(sim.r32(sim.carstat_cb) + 4 * 3)
            sim.todo.append((moved_fn, sim.carstat_cb, 0, 0, (spd_kmh << 16) | hdg_10))

        def wrapped_next(*a):
            t = sim.now()
            if stage[0] == 0 and t >= 0.55 and sim.carstat_cb and sim.loc_cb:
                stage[0] = 1
                # Standing start at 0 km/h (arms 0-100) + GNSS Fix #1
                push_speed(0, 200)
                push_gps(89_760_000, 216_600_000)
            elif stage[0] == 1 and t >= 0.85:
                stage[0] = 2
                # Launch through 52 km/h with cornering yaw + GNSS Fix #2 (~250 m North)
                push_speed(52, 230)
                push_gps(89_760_000, 216_600_000 + 8100)
            elif stage[0] == 2 and t >= 1.15:
                stage[0] = 3
                # Cross 100 km/h -> 105 km/h (completes 0-100 stopwatch!) + DIM interactions
                push_speed(105, 260)

                def start_get(): sim.in_get_items = True
                def end_get(): sim.in_get_items = False
                sim.todo.append(start_get)
                sim.emit("notifyGetAppItemInfo", 0, 7)
                sim.todo.append(end_get)

                ev_mem = sim.alloc(16)
                struct.pack_into("<III", sim.buf, ev_mem, 6, 0x01000083, 0)
                ef_fn = sim.r32(sim.r32(sim.event_filter_obj) + 4 * 5)
                sim.todo.append((ef_fn, sim.event_filter_obj, sim.view, ev_mem, 0))

                sim.emit("notifySelectAppItem", 6)
            elif stage[0] == 3 and t >= 1.85:
                stage[0] = 4
                pre_reset_props.update(sim.props)
            elif stage[0] == 4 and t >= 2.15:
                return 0  # Exit QGuiApplication::exec() cleanly to test dim_bridge_shutdown()!
            return orig_qt_next(*a)

        sim.qt_next = wrapped_next

        real_alloc = sim.alloc
        def first(_n):
            sim.alloc = real_alloc
            p = real_alloc(2 * len(Opts.args) + 2)
            sim.wr(p, Opts.args.encode("utf-16-le"))
            return p
        sim.alloc = first

        rc = sim.run()
        assert rc == 0 and not sim.problems, f"rc={rc}, problems={sim.problems}"
        assert not sim.recursive_set_num
        assert sim.aps_dtor_calls == 2, f"expected 2 APS dtors on shutdown, got {sim.aps_dtor_calls}"

        # Verify pre-reset live telemetry & performance calculations
        assert pre_reset_props.get("rpm") == 3000, f"got {pre_reset_props.get('rpm')}"
        assert pre_reset_props.get("torqueNm") == 240, f"got {pre_reset_props.get('torqueNm')}"
        assert pre_reset_props.get("powerHp") == 103, f"got {pre_reset_props.get('powerHp')}"
        assert pre_reset_props.get("powerKwX10") == 754, f"got {pre_reset_props.get('powerKwX10')}"
        assert pre_reset_props.get("t8Mode") == 5, f"got {pre_reset_props.get('t8Mode')}"
        assert pre_reset_props.get("speedKmh") == 105, f"got {pre_reset_props.get('speedKmh')}"
        assert pre_reset_props.get("topSpeedKmh") == 105, f"got {pre_reset_props.get('topSpeedKmh')}"
        assert pre_reset_props.get("z100State") == 3, f"got {pre_reset_props.get('z100State')}"
        assert pre_reset_props.get("bestZ100Ms", 0) > 200, f"got {pre_reset_props.get('bestZ100Ms')}"
        assert pre_reset_props.get("accelMg", 0) > 500, f"got {pre_reset_props.get('accelMg')}"
        assert pre_reset_props.get("latGMg", 0) > 100, f"got {pre_reset_props.get('latGMg')}"
        assert 245 <= pre_reset_props.get("tripDistM", 0) <= 255, f"got {pre_reset_props.get('tripDistM')}"
        assert pre_reset_props.get("gpsFixes") == 2, f"got {pre_reset_props.get('gpsFixes')}"
        assert pre_reset_props.get("tankLiters") == 70, f"got {pre_reset_props.get('tankLiters')}"
        assert pre_reset_props.get("polestarLv") == 1, f"got {pre_reset_props.get('polestarLv')}"
        assert pre_reset_props.get("powerMode") == 6, f"got {pre_reset_props.get('powerMode')}"
        assert pre_reset_props.get("driverTempRaw") == 215, f"got {pre_reset_props.get('driverTempRaw')}"
        assert pre_reset_props.get("apsTyreKpa") == 250, f"got {pre_reset_props.get('apsTyreKpa')}"
        assert pre_reset_props.get("openDoorsCnt") == 0, f"got {pre_reset_props.get('openDoorsCnt')}"
        assert pre_reset_props.get("probeState") == 2, f"got {pre_reset_props.get('probeState')}"
        assert len(sim.dim_items) == 8, f"got {sim.dim_items}"
        assert sim.now_playing is not None and "v0.2.3" in sim.now_playing[3], f"got {sim.now_playing}"

        # Verify wantsReset cleared best 0-100, peak G, and GNSS trip distance
        assert sim.props.get("bestZ100Ms") == 0, f"reset failed: {sim.props.get('bestZ100Ms')}"
        assert sim.props.get("tripDistM") == 0, f"reset failed: {sim.props.get('tripDistM')}"
        assert sim.props.get("peakGMg") == 0, f"reset failed: {sim.props.get('peakGMg')}"

        # Verify USB artifacts (and confirm zero GPS coordinates logged!)
        probe_txt = (tmp / "UH0/dim-link/dim_probe.txt").read_text()
        markers_csv = (tmp / "UH0/dim-link/markers.csv").read_text()
        assert "PowerHP=103" in probe_txt and "TankLiters=70" in probe_txt
        assert "TripMeters=250" in probe_txt and "T8Mode=TWIN AWD" in probe_txt
        assert "89760000" not in probe_txt and "216600000" not in probe_txt
        assert "89760000" not in markers_csv and "216600000" not in markers_csv
        assert "DIM_WHEEL" in markers_csv and "IHU_TOUCH" in markers_csv

        print("PASS  Unicorn ARMv7 Cortex-A15 Verified (Zero-Dongle v0.2.3)!")
        print("--- Sample dim_probe.txt ---")
        print("\n".join(probe_txt.strip().splitlines()[:18]))
        print("--- Sample markers.csv ---")
        print(markers_csv.strip())
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
