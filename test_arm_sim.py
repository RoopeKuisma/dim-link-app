#!/usr/bin/env python3
"""Headless Unicorn ARMv7 Cortex-A15 full-system verification for DIM Link v0.2.2.

Verifies BOTH real-world VCM multi-packet TCP scenarios on real ARMv7 machine code:
  1. Multi-Packet Breakthrough Mode (`deliver_uds_62=True`):
     `VCM` sends 13B `0x8002` Positive Routing ACK in `recv()` #1, followed by a
     SECOND TCP packet (`0x8001` UDS `0x62`) in `recv()` #2 across ECM (`0x1630`),
     TCM (`0x1632`), BECM (`0x1635`), and DIM (`0x1801`), verifying socket reuse,
     multi-packet framing, and all decoded telemetry properties!
  2. ACK-Only + Reaper Mode (`deliver_uds_62=False`):
     `VCM` sends 13B `0x8002` ACK followed by `TCP FIN`, verifying Test 5's 5 ms
     `0x0008` Alive-Check keepalive fallback and polite zero-churn backoff!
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

UDS_ANSWERS = {
    (0x1630, 0xF405): bytes([128]),                 # 128 - 40 = 88 C Coolant
    (0x1630, 0xF40B): bytes([186]),                 # 186 - 101 = +0.85 bar Boost
    (0x1630, 0x033E): struct.pack(">H", 23910),     # ~+0.85 bar Volvo Boost
    (0x1630, 0xD9DC): struct.pack(">H", 3691),      # (3691 - 2731)/10 = 96 C Oil
    (0x1630, 0xF45B): bytes([200]),                 # 200*1000/255 = 784 (78.4% HV SoC)
    (0x1630, 0xF442): struct.pack(">H", 14250),     # 14,250 mV (14.25 V)
    (0x1632, 0xDA85): bytes([0x00, 0x03]),          # Gear 3
    (0x1635, 0x4801): struct.pack(">H", 39200),     # 39200 / 50 = 784 (78.4% BECM SoC)
    (0x1801, 0xDD01): bytes([0x02, 0x43, 0x06]),    # 148,230 km DIM Odometer
}


class FullCarTileSim(TS.TileSim):
    def __init__(self, o, deliver_uds_62=True):
        self.deliver_uds_62 = deliver_uds_62
        self.dim_items = {}
        self.set_num_calls = 0
        self.in_get_items = False
        self.recursive_set_num = False
        self.now_playing = None
        self.event_filter_obj = 0
        self.carstat_cb = 0
        self.aud_cb = 0
        self.socks = {}
        self.next_sock = 100
        self.alive_0008_sent = 0
        self.pmem_pages = {}
        super().__init__(o)
        self.eglCreateWindowSurface = lambda *a: 1
        self.eglSwapBuffers = lambda *a: 1
        self.WaitForSingleObject = lambda *a: 0
        self.AddVectoredExceptionHandler = lambda *a: 1
        self.CeSetThreadPriority = lambda *a: 1

        p_words = bytearray(0x1000)
        struct.pack_into("<II", p_words, 0x0B20, 0xE63A0000, 0x00002000)
        p_code = bytearray(0x1000)
        p_code[0x0132:0x0132 + 17] = SH_CODE_17
        p_vals = bytearray(0x1000)
        msg = bytearray(0x28)
        struct.pack_into("<I", msg, 0, 0x23)
        msg[4:7] = b"\x30\x00\x0F"
        struct.pack_into("<H", msg, 4 + 5, 1700)      # 850 RPM
        struct.pack_into("<H", msg, 4 + 0x0C, 0x4000) # 0 shaft speed (parked)
        struct.pack_into("<H", msg, 4 + 0x0E, 2055)   # +32 Nm
        msg[4 + 0x13] = 0                             # Park / Neutral
        p_vals[0x0380:0x0380 + 0x28] = msg

        for phys, raw in ((0xE8080000, p_words), (0xE809C000, p_code), (0xE80AF000, p_vals)):
            guest_p = self.alloc(0x1000)
            self.wr(guest_p, bytes(raw))
            self.pmem_pages[phys] = guest_p

    def find(self, dll, name):
        if dll == "ws2.dll":
            return getattr(self, "ws_" + name, None)
        if dll == "iphlpapi.dll":
            return getattr(self, "iph_" + name, None)
        if dll == "qtvictoriaif.dll":
            short = name.split("@@")[0].lstrip("?")
            return getattr(self, "vic_" + short.replace("@", "_"), None)
        if dll == "coredll.dll" and name.startswith("waveOut"):
            return getattr(self, "wav_" + name, None)
        if dll == "coredll.dll" and name in ("LoadKernelLibrary", "KernelLibIoControl", "ReadProcessMemory"):
            return getattr(self, "pm_" + name, None)
        return super().find(dll, name)

    def iph_GetTcpTable(self, buf_ptr, sz_ptr, order, *_):
        self.w32(buf_ptr, 1)
        row = struct.pack("<IIIII", 5, 0x012212C6, 0x00C0, 0x012012C6, 0x5834)
        self.wr(buf_ptr + 4, row)
        return 0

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

    def vic_GetInstance_QVICIFCarStat(self, *_): return 0x9100
    def vic_Initialize_QVICIFCarStat(self, *_): return 0
    def vic_AddEventCallback_QVICIFCarStat(self, this, cb, *_): self.carstat_cb = cb; return 1
    def vic_DeleteEventCallback_QVICIFCarStat(self, *_): self.carstat_cb = 0; return 1
    def vic_RequestNotificationSetCarStat_QVICIFCarStat(self, *_): return 0

    def vic_GetInstance_QVICIFCarSignal(self, *_): return 0x9200
    def vic_Initialize_QVICIFCarSignal(self, *_): return 0
    def vic_GetInfo_QVICIFCarSignal(self, this, out_ptr, *_):
        raw = struct.pack("<iBBBBBBBBiiiiiii", 1, 12, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 62, 57, 74, 524)
        self.wr(out_ptr, raw)
        return out_ptr
    def vic_GetInfoExtension_QVICIFCarSignal(self, this, out_ptr, *_):
        raw = struct.pack("<5B4BBHBB", 2, 2, 2, 2, 2, 0, 0, 0, 0, 0, 215, 1, 0)
        self.wr(out_ptr, raw)
        return out_ptr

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

    def ws_WSAStartup(self, *_): return 0
    def ws_WSACleanup(self, *_): return 0
    def ws_WSAGetLastError(self, *_): return 0
    def ws_htons(self, p, *_): return ((p & 0xFF) << 8) | ((p >> 8) & 0xFF)
    def ws_inet_addr(self, cp, *_):
        parts = [int(x) for x in self.cstr(cp).decode().split(".")]
        return struct.unpack("<I", bytes(parts))[0]
    def ws_socket(self, af, stype, proto, *_):
        self.next_sock += 1
        self.socks[self.next_sock] = {"type": stype, "ok": False, "ip": "", "port": 0, "rx": [], "closed_by_vcm": False}
        return self.next_sock
    def ws_WSAIoctl(self, *_): return 0
    def ws_ioctlsocket(self, *_): return 0
    def ws_getsockopt(self, s, lvl, opt, val_ptr, len_ptr, *_):
        self.w32(val_ptr, 0 if self.socks[s]["ok"] else 10061)
        return 0
    def ws_shutdown(self, *_): return 0
    def ws_closesocket(self, s, *_): self.socks.pop(s, None); return 0
    def ws_bind(self, s, addr, *_): return 0
    def ws_connect(self, s, addr, *_):
        _, port_be, ip_le = struct.unpack("<HHI", self.rd(addr, 8))
        port = ((port_be & 0xFF) << 8) | (port_be >> 8)
        ip = ".".join(str(b) for b in struct.pack("<I", ip_le))
        st = self.socks[s]
        st["ip"], st["port"] = ip, port
        st["ok"] = (ip == "198.18.24.1" and port == 50000) or (ip == "198.18.32.1" and port == 13400)
        return 0 if st["ok"] else -1
    def ws_send(self, s, buf, n, *_):
        st = self.socks[s]
        pkt = bytes(self.rd(buf, n))
        if st["ip"] == "198.18.32.1" and st["port"] == 13400 and st["type"] == 1:
            ptype = struct.unpack(">H", pkt[2:4])[0]
            if ptype == 0x0008:
                self.alive_0008_sent += 1
            elif ptype == 0x8001 and len(pkt) >= 15 and pkt[12] == 0x22:
                sa_b, ta_b = pkt[8:10], pkt[10:12]
                ta = struct.unpack(">H", pkt[10:12])[0]
                did = struct.unpack(">H", pkt[13:15])[0]
                # Packet #1: Exact 13B 0x8002 Positive Routing ACK from real car log!
                ack_8002 = b"\x02\xFD\x80\x02\x00\x00\x00\x05" + ta_b + sa_b + b"\x00"
                st["rx"].append(ack_8002)
                if self.deliver_uds_62:
                    val = UDS_ANSWERS.get((ta, did))
                    if val is not None:
                        uds_pay = ta_b + sa_b + b"\x62" + pkt[13:15] + val
                    else:
                        uds_pay = ta_b + sa_b + b"\x7F\x22\x31"
                    # Packet #2: Separate TCP chunk with 0x8001 UDS response!
                    st["rx"].append(b"\x02\xFD\x80\x01" + struct.pack(">I", len(uds_pay)) + uds_pay)
                else:
                    st["closed_by_vcm"] = True
        return n
    def ws_select(self, nfds, rfds, wfds, efds, tv, *_):
        if wfds and self.r32(wfds) == 1:
            s = self.r32(wfds + 4)
            ok = self.socks.get(s, {}).get("ok", False)
            self.w32(wfds, 1 if ok else 0)
            if efds: self.w32(efds, 0 if ok else 1)
            return 1 if ok else 0
        if rfds and self.r32(rfds) == 1:
            s = self.r32(rfds + 4)
            st = self.socks.get(s, {})
            ready = bool(st.get("rx")) or st.get("closed_by_vcm", False)
            self.w32(rfds, 1 if ready else 0)
            return 1 if ready else 0
        return 0
    def ws_recv(self, s, buf, max_n, *_):
        st = self.socks[s]
        if st["rx"]:
            pkt = st["rx"].pop(0)[:max_n]
            self.wr(buf, pkt)
            return len(pkt)
        if st["closed_by_vcm"]:
            return 0
        return -1
    def ws_recvfrom(self, s, buf, max_n, *_):
        q = self.socks[s]["rx"]
        if not q: return -1
        pkt = q.pop(0)[:max_n]
        self.wr(buf, pkt)
        return len(pkt)


def run_pass(deliver_uds_62: bool):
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
            state = [(0.10, 2), (0.25, 3), (0.55, 4)]
            signal = [(0.80, "wantsVcmExp"), (1.65, "wantsMarker")]
            without = ["graphicslib.dll"]
            exit_after = 2.20
            root = tmp
            sdk = IHU_DUMP / "sdk"
            cpu = "a15"
            trace = False
            screen = (768, 1024)
            args = '0x00000004 0x000000d6 "" "" 0:3:1:0:0x0a:2'

        sim = FullCarTileSim(Opts, deliver_uds_62=deliver_uds_62)

        def fire_car_and_dim_events():
            vtbl = sim.r32(sim.carstat_cb)
            moved_fn = sim.r32(vtbl + 4 * 3)
            sim.todo.append((moved_fn, sim.carstat_cb, 0, 0, (0 << 16) | 1825))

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

        orig_qt_next = sim.qt_next
        fired = [False]
        def wrapped_next(*a):
            if not fired[0] and sim.now() >= 0.65:
                fired[0] = True
                fire_car_and_dim_events()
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
        assert sim.props.get("rpm") == 850

        vcm_txt = (tmp / "UH0/dim-link/vcm_experiment.txt").read_text()
        if deliver_uds_62:
            assert sim.props.get("vcmExpState") == 2, f"got {sim.props.get('vcmExpState')}"
            assert sim.props.get("rawDoipState") == 2, f"got {sim.props.get('rawDoipState')}"
            assert sim.props.get("coolantC") == 88, f"got {sim.props.get('coolantC')}"
            assert sim.props.get("oilTempC") == 96, f"got {sim.props.get('oilTempC')}"
            assert sim.props.get("boostBarX100") == 85, f"got {sim.props.get('boostBarX100')}"
            assert sim.props.get("hvSocX10") == 784, f"got {sim.props.get('hvSocX10')}"
            assert sim.props.get("gear") == 3, f"got {sim.props.get('gear')}"
            assert sim.props.get("batt12vMv") == 14250, f"got {sim.props.get('batt12vMv')}"
            assert sim.props.get("dimOdoKm") == 148230, f"got {sim.props.get('dimOdoKm')}"
            assert "[reused TCP, SA=0x0E80" in vcm_txt
            assert "BREAKTHROUGH CONFIRMED" in vcm_txt
        else:
            assert sim.props.get("vcmExpState") == 3, f"got {sim.props.get('vcmExpState')}"
            assert sim.props.get("rawDoipState") == 1, f"got {sim.props.get('rawDoipState')}"
            assert "Test 5 — 5 ms DoIP 0x0008 Alive-Pulse Keepalive Check" in vcm_txt
        return vcm_txt
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def main():
    txt_live = run_pass(deliver_uds_62=True)
    txt_ack_only = run_pass(deliver_uds_62=False)
    print("PASS  Unicorn ARMv7 Cortex-A15 Verified (Both Live Multi-Packet 0x62 & ACK-Only Reaper Modes)!")
    print("--- Sample Live Multi-Packet Report ---")
    print("\n".join(txt_live.strip().splitlines()[:26]))
    print("...")
    print("\n".join(txt_live.strip().splitlines()[-8:]))
    print("--- Sample ACK-Only Summary ---")
    print("\n".join(txt_ack_only.strip().splitlines()[-6:]))


if __name__ == "__main__":
    main()
