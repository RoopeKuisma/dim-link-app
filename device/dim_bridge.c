/* SPDX-License-Identifier: GPL-3.0-or-later
 * DIM Link — Live IHU Telemetry, Media Focus & SHCORE USB Dumper
 *
 * Replaces the blocked 198.18.32.1:13400 VCM DoIP poller with 100% live internal
 * IHU 3.2 CAN/Sub-CPU data sources + optional UDP :55555 external bridge:
 *   1. SHCORE 0xE80AF380 (66 Hz): Engine RPM, Crank Torque Nm, Shaft Speed, Drive/Park.
 *   2. QtVictoriaIF.dll (QVICIFCarStat + QVICIFCarSignal): Speed km/h, Compass Heading,
 *      Distance-to-Empty Range, Instant/Avg Fuel, Avg Speed, Climate, Doors & Tyres.
 *   3. Toggleable Entertainment Audio Focus (QVICIFResourceStat + silent 48 kHz PCM on
 *      GetWaveDeviceId(4)) so QtArbiter activates DIM Link's 12.3" DIM submenu & SoundArea.
 *   4. 1-Tap SHCORE 4 KB Page + CarSignal Snapshot Dumper -> \UH*\dim-link\shcore_af000_N.bin
 *      + dim_probe.txt + view.log copy for diffing idle vs. driving Sub-CPU mailboxes!
 */
#include <ihu/ihu.h>
#include "dim_bridge.h"
#include "dim_plane.h"
#include "vcm_exp.h"

DimLinkState g_dl = {
    .page            = 0,
    .demo_mode       = 0,
    .media_focus     = 1,
    .dim_hud_overlay = 0,
    .doip_poll_en    = 1,
    .rpm             = DL_UNSET,
    .torque_nm       = DL_UNSET,
    .peak_torque_nm  = 0,
    .shaft_raw       = DL_UNSET,
    .in_drive        = 0,
    .speed_kmh       = DL_UNSET,
    .heading_deg10   = DL_UNSET,
    .accel_mg        = 0,
    .range_km        = DL_UNSET,
    .range_unit      = 0,
    .fuel_now_raw    = DL_UNSET,
    .fuel_avg_raw    = DL_UNSET,
    .speed_avg_kmh   = DL_UNSET,
    .climate_raw     = DL_UNSET,
    .day_night       = 1,
    .coolant_c       = DL_UNSET,
    .oil_temp_c      = DL_UNSET,
    .oil_press_kpa   = DL_UNSET,
    .boost_bar_x100  = DL_UNSET,
    .batt_12v_mv     = DL_UNSET,
    .hv_soc_x10      = DL_UNSET,
    .hv_volt_v       = DL_UNSET,
    .hv_curr_x10     = DL_UNSET,
    .gear            = DL_UNSET,
    .atf_temp_c      = DL_UNSET,
    .dim_odo_km      = DL_UNSET,
    .dim_last_item   = -1
};

static wchar_t       g_base[290];
static HANDLE        g_worker = 0;
static HANDLE        g_media_thread = 0;
static volatile long g_quit = 0;
static volatile long g_probe_req = 0;
static volatile long g_vcm_exp_req = 0;
static volatile long g_media_reask = 1;
static int           g_bmp_flip = 0;

/* =========================================================================
 * Freestanding ASCII formatting helpers (zero CRT imports)
 * ========================================================================= */
static int buf_puts(char *dst, int cap, int pos, const char *s) {
    while (*s && pos + 1 < cap) dst[pos++] = *s++;
    dst[pos] = 0;
    return pos;
}

static int buf_puti(char *dst, int cap, int pos, long v) {
    char tmp[16];
    int n = 0;
    if (v < 0) {
        if (pos + 1 < cap) dst[pos++] = '-';
        v = -v;
    }
    if (v == 0) {
        if (pos + 1 < cap) dst[pos++] = '0';
        dst[pos] = 0;
        return pos;
    }
    while (v > 0 && n < 14) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0 && pos + 1 < cap) dst[pos++] = tmp[--n];
    dst[pos] = 0;
    return pos;
}

static int buf_puthex(char *dst, int cap, int pos, unsigned v, int digits) {
    static const char hx[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; --i) {
        if (pos + 1 < cap) dst[pos++] = hx[(v >> (i * 4)) & 0xFu];
    }
    dst[pos] = 0;
    return pos;
}

static int find_usb_out_dir(wchar_t *out_dir) {
    WIN32_FIND_DATAW fd;
    memset(&fd, 0, sizeof fd);
    HANDLE h = FindFirstFileW(L"\\UH*", &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0]) {
                wsprintfW(out_dir, L"\\%s\\dim-link", fd.cFileName);
                CreateDirectoryW(out_dir, 0);
                DWORD attr = GetFileAttributesW(out_dir);
                if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                    FindClose(h);
                    return 1;
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    wsprintfW(out_dir, L"%sdata", g_base);
    CreateDirectoryW(out_dir, 0);
    return 0;
}

static void copy_file_simple(const wchar_t *src, const wchar_t *dst) {
    DWORD sz = 0;
    void *data = ihu_read_file(src, &sz);
    if (!data) return;
    HANDLE hf = CreateFileW(dst, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD put = 0;
        if (sz > 0) WriteFile(hf, data, sz, &put, 0);
        FlushFileBuffers(hf);
        CloseHandle(hf);
    }
    ihu_free(data);
}

/* =========================================================================
 * 1. SHCORE 0xE80AF000 Live 66 Hz Sub-CPU Reader + Full 4 KB Page Snapshot
 * ========================================================================= */
#define OWN_PROCESS      ((HANDLE)0x42)
#define PMEM_IOCTL_MAP   1u
#define PMEM_IOCTL_UNMAP 2u
#define PMEM_PAGE_SIZE   0x1000u
#define SH_WORDS_PAGE    0xE8080000u
#define SH_CODE_PAGE     0xE809C000u
#define SH_VALUES_PAGE   0xE80AF000u
#define SH_WORDS_OFF     0x0B20u
#define SH_CODE_OFF      0x0132u
#define SH_CODE_LEN      17u
#define SH_MSG_OFF       0x0380u
#define SH_MSG_LEN       0x28u
#define SH_WORD_0        0xE63A0000u
#define SH_WORD_1        0x00002000u
#define SH_CODE_FNV      0x7567C013u

typedef HANDLE (*pfn_LoadKernelLibrary)(LPCWSTR);
typedef BOOL   (*pfn_KernelLibIoControl)(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *);
typedef BOOL   (*pfn_ReadProcessMemory)(HANDLE, const void *, void *, DWORD, DWORD *);

static HANDLE                 g_pmem_drv = 0;
static pfn_KernelLibIoControl g_kioctl = 0;
static pfn_ReadProcessMemory  g_rpmem = 0;
static void                  *g_val_page = 0;

static unsigned rd_le32(const BYTE *p) {
    return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
}
static int rd_le16(const BYTE *p) {
    return (int)p[0] | ((int)p[1] << 8);
}

static int pmem_init(void) {
    if (!g_dl.real_wince) return 0;
    HANDLE core = LoadLibraryW(L"coredll.dll");
    if (!core) return 0;
    pfn_LoadKernelLibrary load_k = (pfn_LoadKernelLibrary)GetProcAddressW(core, L"LoadKernelLibrary");
    g_kioctl = (pfn_KernelLibIoControl)GetProcAddressW(core, L"KernelLibIoControl");
    g_rpmem  = (pfn_ReadProcessMemory)GetProcAddressW(core, L"ReadProcessMemory");
    if (!load_k || !g_kioctl || !g_rpmem) return 0;

    g_pmem_drv = load_k(L"PhysicalMemory.dll");
    if (!g_pmem_drv || g_pmem_drv == INVALID_HANDLE_VALUE) { g_pmem_drv = 0; return 0; }

    {
        unsigned in[2] = { SH_WORDS_PAGE, PMEM_PAGE_SIZE };
        void *pg = 0; DWORD got = 0; BYTE w[8];
        if (!g_kioctl(g_pmem_drv, PMEM_IOCTL_MAP, in, sizeof in, &pg, sizeof pg, &got) || !pg) return 0;
        BOOL ok = g_rpmem(OWN_PROCESS, (const BYTE *)pg + SH_WORDS_OFF, w, sizeof w, &got) && got == sizeof w;
        g_kioctl(g_pmem_drv, PMEM_IOCTL_UNMAP, &pg, sizeof pg, 0, 0, &got);
        if (!ok || rd_le32(w) != SH_WORD_0 || rd_le32(w + 4) != SH_WORD_1) return 0;
    }
    {
        unsigned in[2] = { SH_CODE_PAGE, PMEM_PAGE_SIZE };
        void *pg = 0; DWORD got = 0; BYTE code[SH_CODE_LEN];
        if (!g_kioctl(g_pmem_drv, PMEM_IOCTL_MAP, in, sizeof in, &pg, sizeof pg, &got) || !pg) return 0;
        BOOL ok = g_rpmem(OWN_PROCESS, (const BYTE *)pg + SH_CODE_OFF, code, sizeof code, &got) && got == sizeof code;
        g_kioctl(g_pmem_drv, PMEM_IOCTL_UNMAP, &pg, sizeof pg, 0, 0, &got);
        if (!ok) return 0;
        unsigned h = 0x811C9DC5u;
        for (unsigned i = 0; i < SH_CODE_LEN; ++i) h = (h ^ code[i]) * 0x01000193u;
        if (h != SH_CODE_FNV) return 0;
    }
    {
        unsigned in[2] = { SH_VALUES_PAGE, PMEM_PAGE_SIZE };
        DWORD got = 0;
        if (!g_kioctl(g_pmem_drv, PMEM_IOCTL_MAP, in, sizeof in, &g_val_page, sizeof g_val_page, &got) || !g_val_page)
            return 0;
    }
    ihu_log(L"[dim-link] SHCORE 0xE80AF000 verified & mapped");
    return 1;
}

static void pmem_close(void) {
    if (g_val_page && g_pmem_drv && g_kioctl) {
        void *pg = g_val_page; DWORD got = 0;
        g_val_page = 0;
        g_kioctl(g_pmem_drv, PMEM_IOCTL_UNMAP, &pg, sizeof pg, 0, 0, &got);
    }
}

static int pmem_poll(void) {
    if (!g_val_page || !g_rpmem) return 0;
    BYTE a[SH_MSG_LEN], b[SH_MSG_LEN];
    DWORD g1 = 0, g2 = 0;
    if (!g_rpmem(OWN_PROCESS, (const BYTE *)g_val_page + SH_MSG_OFF, a, SH_MSG_LEN, &g1) || g1 != SH_MSG_LEN) return 0;
    if (!g_rpmem(OWN_PROCESS, (const BYTE *)g_val_page + SH_MSG_OFF, b, SH_MSG_LEN, &g2) || g2 != SH_MSG_LEN) return 0;
    if (memcmp(a, b, SH_MSG_LEN) != 0) return 1; /* Torn read: keep prior live values, do NOT fall back to demo! */
    const BYTE *m = a + 4;
    if (rd_le32(a) != 0x23u || m[0] != 0x30 || m[1] != 0x00 || m[2] != 0x0F) return 1;
    int raw_rpm = rd_le16(m + 5);
    if (raw_rpm > 18000) return 1;
    if (!g_dl.demo_mode) {
        long trq = (rd_le16(m + 0x0E) - 2047) * 4;
        g_dl.rpm       = raw_rpm / 2;
        g_dl.torque_nm = trq;
        if (trq > g_dl.peak_torque_nm) g_dl.peak_torque_nm = trq;
        g_dl.shaft_raw = rd_le16(m + 0x0C) - 0x4000;
        g_dl.in_drive  = (m[0x13] == 1) ? 1 : 0;
    }
    return 1;
}

/* =========================================================================
 * 2. Live QtVictoriaIF.dll: QVICIFCarStat (Speed/Heading) + QVICIFCarSignal
 *    Verified against IHU 3.2 QtVictoriaIF.dll (0x1002FA98 & 0x1002FF5C)
 * ========================================================================= */
typedef struct {
    int           night;
    unsigned char light;
    unsigned char tyre[4];
    unsigned char pad[3];
    int           fuel_unit;
    int           speed_unit;
    int           dist_unit;
    int           fuel_avg;
    int           speed_avg;
    int           fuel_now;
    int           to_empty;
} VicCarSigInfo; /* 0x28 = 40 bytes */

typedef struct {
    unsigned char  door[5];
    unsigned char  window[4];
    unsigned char  roof;
    unsigned short climate;
    unsigned char  clean;
    unsigned char  pad;
} VicCarSigExt; /* 0x0E = 14 bytes */

static void carstat_noop(void *self) { (void)self; }

static DWORD g_prev_spd_ms = 0;
static long  g_prev_spd_kmh = DL_UNSET;

static void carstat_moved(void *self, int x, int y, unsigned both) {
    (void)self; (void)x; (void)y;
    DWORD now = GetTickCount();
    long spd  = (long)(both >> 16);
    long hdg  = (long)(both & 0xFFFFu);
    if (!g_dl.demo_mode && spd >= 0 && spd < 350) {
        if (g_prev_spd_kmh > DL_UNSET && now > g_prev_spd_ms) {
            DWORD dt = now - g_prev_spd_ms;
            if (dt >= 80 && dt <= 2500) {
                /* 1 km/h/s = 0.2778 m/s^2 = 28.32 milli-g */
                g_dl.accel_mg = ((spd - g_prev_spd_kmh) * 28320L) / (long)dt;
            }
        }
        g_prev_spd_kmh     = spd;
        g_prev_spd_ms      = now;
        g_dl.speed_kmh     = spd;
        g_dl.heading_deg10 = (hdg <= 3600) ? hdg : DL_UNSET;
        g_dl.speed_updates++;
    }
}

static void *const g_carstat_vtbl[8] = {
    (void *)carstat_noop,  (void *)carstat_noop, (void *)carstat_noop, (void *)carstat_moved,
    (void *)carstat_noop,  (void *)carstat_noop, (void *)carstat_noop, (void *)carstat_moved
};
static struct { void *const *vtbl; } g_carstat_cb = { g_carstat_vtbl };

static struct {
    int            looked;
    int            stat_active;
    void        *(*stat_inst)(void);
    void         (*stat_init)(void *);
    unsigned char(*stat_add)(void *, const void *);
    unsigned char(*stat_del)(void *, const void *);
    void         (*stat_notify)(void *, int);
    void        *(*sig_inst)(void);
    void         (*sig_init)(void *);
    void        *(*sig_info)(void *, void *);
    void        *(*sig_ext)(void *, void *);
    void          *sig_obj;
    unsigned char  last_info_raw[64];
    unsigned char  last_ext_raw[32];
} vic;

static void vicif_init(void) {
    if (vic.looked || !g_dl.real_wince) return;
    vic.looked = 1;
    HANDLE m = LoadLibraryW(L"QtVictoriaIF.dll");
    if (!m) return;

    vic.stat_inst   = (void *(*)(void))GetProcAddressW(m, L"?GetInstance@QVICIFCarStat@@SAPAV1@XZ");
    vic.stat_init   = (void (*)(void *))GetProcAddressW(m, L"?Initialize@QVICIFCarStat@@QAAXXZ");
    vic.stat_add    = (unsigned char (*)(void *, const void *))GetProcAddressW(m, L"?AddEventCallback@QVICIFCarStat@@QAA_NPBVAbstractQVICIFCarStatCallBack@@@Z");
    vic.stat_del    = (unsigned char (*)(void *, const void *))GetProcAddressW(m, L"?DeleteEventCallback@QVICIFCarStat@@QAA_NPBVAbstractQVICIFCarStatCallBack@@@Z");
    vic.stat_notify = (void (*)(void *, int))GetProcAddressW(m, L"?RequestNotificationSetCarStat@QVICIFCarStat@@QBAXW4QVICIF_NOTIFICATION_SET@1@@Z");

    vic.sig_inst    = (void *(*)(void))GetProcAddressW(m, L"?GetInstance@QVICIFCarSignal@@SAPAV1@XZ");
    vic.sig_init    = (void (*)(void *))GetProcAddressW(m, L"?Initialize@QVICIFCarSignal@@QAAXXZ");
    vic.sig_info    = (void *(*)(void *, void *))GetProcAddressW(m, L"?GetInfo@QVICIFCarSignal@@QBA?AUQVICIF_CarSignal_Info@@XZ");
    vic.sig_ext     = (void *(*)(void *, void *))GetProcAddressW(m, L"?GetInfoExtension@QVICIFCarSignal@@QBA?AUQVICIF_CarSignal_Info_Extension@@XZ");

    long status_bits = 0;
    if (vic.sig_inst && vic.sig_init && vic.sig_info && vic.sig_ext) {
        vic.sig_obj = vic.sig_inst();
        if (vic.sig_obj) {
            vic.sig_init(vic.sig_obj);
            status_bits |= 2;
        }
    }
    if (vic.stat_inst && vic.stat_init && vic.stat_add && vic.stat_del && vic.stat_notify) {
        void *st = vic.stat_inst();
        if (st) {
            vic.stat_init(st);
            if (vic.stat_add(st, &g_carstat_cb) & 0xFFu) {
                vic.stat_active = 1;
                vic.stat_notify(st, 1);
                status_bits |= 1;
            }
        }
    }
    g_dl.carstat_ok = status_bits;
    ihu_log(L"[dim-link] QtVictoriaIF car telemetry bound (mask=%d)", (int)status_bits);
}

static void vicif_poll(void) {
    if (!vic.sig_obj || g_dl.demo_mode) return;
    union { VicCarSigInfo s; unsigned char raw[64]; } inf;
    union { VicCarSigExt  s; unsigned char raw[32]; } ext;
    memset(&inf, 0, sizeof inf);
    memset(&ext, 0, sizeof ext);

    /* MSVC WinCE ARM C++ struct return: r0 = this, r1 = out_ptr */
    vic.sig_info(vic.sig_obj, &inf);
    vic.sig_ext(vic.sig_obj, &ext);
    memcpy(vic.last_info_raw, inf.raw, sizeof vic.last_info_raw);
    memcpy(vic.last_ext_raw,  ext.raw,  sizeof vic.last_ext_raw);

    if (inf.s.to_empty >= 0 && inf.s.to_empty < 5000) {
        g_dl.range_km   = (long)inf.s.to_empty;
        g_dl.range_unit = (inf.s.dist_unit == 1) ? 1 : 0;
    }
    if (inf.s.fuel_now >= 0 && inf.s.fuel_now < 60000) g_dl.fuel_now_raw = (long)inf.s.fuel_now;
    if (inf.s.fuel_avg >= 0 && inf.s.fuel_avg < 60000) g_dl.fuel_avg_raw = (long)inf.s.fuel_avg;
    if (inf.s.speed_avg >= 0 && inf.s.speed_avg < 400) g_dl.speed_avg_kmh = (long)inf.s.speed_avg;

    g_dl.day_night    = inf.s.night ? 1 : 0;
    g_dl.illum_level  = (long)inf.s.light;
    g_dl.tyres_packed = (long)((unsigned)inf.s.tyre[0] |
                               ((unsigned)inf.s.tyre[1] << 8) |
                               ((unsigned)inf.s.tyre[2] << 16) |
                               ((unsigned)inf.s.tyre[3] << 24));
    g_dl.doors_mask   = (long)((unsigned)(ext.s.door[0] & 0xFu) |
                               ((unsigned)(ext.s.door[1] & 0xFu) << 4) |
                               ((unsigned)(ext.s.door[2] & 0xFu) << 8) |
                               ((unsigned)(ext.s.door[3] & 0xFu) << 12) |
                               ((unsigned)(ext.s.door[4] & 0xFu) << 16) |
                               ((unsigned)(ext.s.roof & 0xFu) << 20));
    if (ext.s.climate != 0xFFFFu && ext.s.climate != 0u) {
        g_dl.climate_raw = (long)ext.s.climate;
    }
}

static void vicif_stop(void) {
    if (vic.stat_active && vic.stat_inst && vic.stat_notify && vic.stat_del) {
        void *st = vic.stat_inst();
        if (st) {
            vic.stat_notify(st, 0);
            vic.stat_del(st, &g_carstat_cb);
        }
        vic.stat_active = 0;
    }
}

/* =========================================================================
 * 3. Entertainment Audio Focus + Silent 48 kHz PCM Keepalive (Media Source)
 *    Makes QtArbiter + DIMManager activate DIM Link's 8-row DIM Menu & SoundArea!
 * ========================================================================= */
typedef struct { WORD tag, channels; DWORD rate, bytes; WORD block, bits, extra; } WaveFmtCE;
typedef struct WaveHdrCE {
    char *data; DWORD length, recorded, user, flags, loops;
    struct WaveHdrCE *next; DWORD reserved;
} WaveHdrCE;

#define WHDR_DONE_CE  1u
#define SILENT_FRAMES 480u
#define SILENT_BUFS   4u

static volatile int g_aud_ours = 0;

#define AUD_CB(n, stmt) static void aud_cb_##n(void *self, int a) { (void)self; a &= 255; stmt; }
AUD_CB(0, (void)a)
AUD_CB(1, (void)a)
AUD_CB(2, (void)a)
AUD_CB(3, (void)a)
AUD_CB(4, g_aud_ours = a)
AUD_CB(5, g_aud_ours = 0)
AUD_CB(6, g_aud_ours = a)
AUD_CB(7, (void)a)
AUD_CB(8, (void)a)
AUD_CB(9, (void)a)
AUD_CB(10, (void)a)
AUD_CB(11, (void)a)
AUD_CB(12, (void)a)
AUD_CB(13, (void)a)
#undef AUD_CB

static void *const g_aud_vtbl[14] = {
    (void *)aud_cb_0,  (void *)aud_cb_1,  (void *)aud_cb_2,  (void *)aud_cb_3,
    (void *)aud_cb_4,  (void *)aud_cb_5,  (void *)aud_cb_6,  (void *)aud_cb_7,
    (void *)aud_cb_8,  (void *)aud_cb_9,  (void *)aud_cb_10, (void *)aud_cb_11,
    (void *)aud_cb_12, (void *)aud_cb_13
};
static const void *const g_aud_listener[1] = { g_aud_vtbl };

static struct {
    int             looked;
    void          *(*res_inst)(void);
    void          *(*med_inst)(void);
    unsigned char (*set_cb)(void *, const void *);
    unsigned char (*req_ent)(void *);
    unsigned char (*rel_ent)(void *);
    unsigned char (*rep_stop)(void *);
    unsigned char (*get_dev)(void *, int, DWORD *);
    void           *res;
    void           *med;
    DWORD           wave_dev;
    DWORD           last_ask_ms;
    int             tries;
} aud;

/* Runs strictly on main Qt thread (via dim_bridge_gui_tick) so QtVictoriaIF IPC is 100% race-free */
static void media_focus_gui_step(DWORD now) {
    if (!g_dl.real_wince) return;
    if (!aud.looked) {
        aud.looked = 1;
        aud.wave_dev = ~0u;
        HANDLE qvic = LoadLibraryW(L"QtVictoriaIF.dll");
        if (!qvic) return;
        aud.res_inst = (void *(*)(void))GetProcAddressW(qvic, L"?GetInstance@QVICIFResourceStat@@SAPAV1@XZ");
        aud.med_inst = (void *(*)(void))GetProcAddressW(qvic, L"?GetInstance@QVICIFMedia@@SAPAV1@XZ");
        aud.set_cb   = (unsigned char (*)(void *, const void *))GetProcAddressW(qvic, L"?SetOnEventCallback@QVICIFResourceStat@@QAA_NPAVAbstractQVICIFResourceStatCallBack@@@Z");
        aud.req_ent  = (unsigned char (*)(void *))GetProcAddressW(qvic, L"?RequestAudioOutputEntertainment@QVICIFResourceStat@@QBA_NXZ");
        aud.rel_ent  = (unsigned char (*)(void *))GetProcAddressW(qvic, L"?ReleaseAudioOutputEntertainment@QVICIFResourceStat@@QBA_NXZ");
        aud.rep_stop = (unsigned char (*)(void *))GetProcAddressW(qvic, L"?ReportStoppedOutEntertainment@QVICIFResourceStat@@QBA_NXZ");
        aud.get_dev  = (unsigned char (*)(void *, int, DWORD *))GetProcAddressW(qvic, L"?GetWaveDeviceId@QVICIFMedia@@QBA_NW4QVICIF_SOUND_WAVE_DEVICE_TYPE@1@PAK@Z");
        if (aud.res_inst && aud.med_inst && aud.set_cb && aud.req_ent && aud.rep_stop && aud.get_dev) {
            aud.res = aud.res_inst();
            aud.med = aud.med_inst();
            if (aud.res && aud.med && (aud.set_cb(aud.res, g_aud_listener) & 0xFFu)) {
                DWORD d = ~0u;
                if (aud.get_dev(aud.med, 4, &d) & 0xFFu) aud.wave_dev = d;
                ihu_log(L"[media] QVICIFResourceStat ready (waveDev=%d)", (int)aud.wave_dev);
            } else {
                aud.res = 0;
            }
        }
    }
    if (!aud.res) return;

    if (!g_dl.media_focus) {
        if (g_aud_ours || g_dl.media_owned) {
            aud.rep_stop(aud.res);
            if (aud.rel_ent) aud.rel_ent(aud.res);
            g_aud_ours = 0;
            g_dl.media_owned = 0;
        }
        return;
    }

    if (g_media_reask) {
        g_media_reask = 0;
        aud.tries = 0;
        aud.last_ask_ms = 0;
    }

    if (!g_aud_ours) {
        if (aud.tries < 3 && (!aud.last_ask_ms || now - aud.last_ask_ms >= 600u)) {
            if (aud.tries == 1) aud.rep_stop(aud.res);
            if (aud.tries == 2 && aud.rel_ent) aud.rel_ent(aud.res);
            aud.req_ent(aud.res);
            aud.last_ask_ms = now | 1u;
            aud.tries++;
        }
    } else if (now - aud.last_ask_ms >= 1200u) {
        /* Periodic keepalive while owning Entertainment focus */
        aud.req_ent(aud.res);
        aud.last_ask_ms = now | 1u;
    }
}

/* Pure Win32 C waveOut worker (zero C++ QtVictoriaIF calls on worker thread!) */
static DWORD media_focus_worker(void *arg) {
    (void)arg;
    if (!g_dl.real_wince) return 0;
    HANDLE core = LoadLibraryW(L"coredll.dll");
    if (!core) return 0;

    int (*wOpen)(HANDLE *, unsigned, const WaveFmtCE *, DWORD, DWORD, DWORD) =
        (int (*)(HANDLE *, unsigned, const WaveFmtCE *, DWORD, DWORD, DWORD))GetProcAddressW(core, L"waveOutOpen");
    int (*wPrep)(HANDLE, WaveHdrCE *, unsigned) =
        (int (*)(HANDLE, WaveHdrCE *, unsigned))GetProcAddressW(core, L"waveOutPrepareHeader");
    int (*wUnprep)(HANDLE, WaveHdrCE *, unsigned) =
        (int (*)(HANDLE, WaveHdrCE *, unsigned))GetProcAddressW(core, L"waveOutUnprepareHeader");
    int (*wWrite)(HANDLE, WaveHdrCE *, unsigned) =
        (int (*)(HANDLE, WaveHdrCE *, unsigned))GetProcAddressW(core, L"waveOutWrite");
    int (*wReset)(HANDLE) = (int (*)(HANDLE))GetProcAddressW(core, L"waveOutReset");
    int (*wClose)(HANDLE) = (int (*)(HANDLE))GetProcAddressW(core, L"waveOutClose");
    if (!wOpen || !wPrep || !wUnprep || !wWrite || !wReset || !wClose) return 0;

    static short     silent_pcm[SILENT_BUFS][SILENT_FRAMES * 2];
    static WaveHdrCE hdrs[SILENT_BUFS];
    memset(silent_pcm, 0, sizeof silent_pcm);

    while (!g_quit) {
        if (!g_dl.media_focus || !g_aud_ours) {
            g_dl.media_owned = 0;
            Sleep(40);
            continue;
        }

        HANDLE hout = 0;
        static const DWORD rates[2] = { 48000u, 44100u };
        int opened = -1;
        for (int r = 0; r < 2; ++r) {
            WaveFmtCE fmt = { 1, 2, rates[r], rates[r] * 4u, 4, 16, 0 };
            opened = wOpen(&hout, aud.wave_dev, &fmt, 0, 0, 0);
            if (opened == 0) break;
        }
        if (opened != 0 || !hout) {
            g_aud_ours = 0;
            g_dl.media_owned = 0;
            Sleep(250);
            continue;
        }

        int prep_ok = 1;
        for (unsigned i = 0; i < SILENT_BUFS; ++i) {
            memset(&hdrs[i], 0, sizeof(WaveHdrCE));
            hdrs[i].data   = (char *)silent_pcm[i];
            hdrs[i].length = SILENT_FRAMES * 4u;
            if (wPrep(hout, &hdrs[i], sizeof(WaveHdrCE)) != 0) { prep_ok = 0; break; }
            hdrs[i].flags |= WHDR_DONE_CE;
        }

        if (prep_ok) {
            g_dl.media_owned = 1;
            ihu_log(L"[media] Entertainment PCM stream ACTIVE (DIM Menu + SoundArea live)");
            unsigned idx = 0;
            while (!g_quit && g_dl.media_focus && g_aud_ours) {
                volatile DWORD *fl = &hdrs[idx].flags;
                DWORD t0 = GetTickCount();
                while (!(*fl & WHDR_DONE_CE) && !g_quit && g_dl.media_focus && g_aud_ours) {
                    if (GetTickCount() - t0 > 2000u) { g_aud_ours = 0; break; }
                    Sleep(4);
                }
                if (g_quit || !g_dl.media_focus || !g_aud_ours) break;
                *fl &= ~WHDR_DONE_CE;
                if (wWrite(hout, &hdrs[idx], sizeof(WaveHdrCE)) != 0) break;
                idx = (idx + 1u) % SILENT_BUFS;
            }
            if (!g_aud_ours && g_dl.media_focus && !g_quit) {
                ihu_log(L"[media] Audio taken by another source; yielding politely");
                g_dl.media_focus = 0;
            }
        }

        wReset(hout);
        for (unsigned i = 0; i < SILENT_BUFS; ++i) {
            if (hdrs[i].data) wUnprep(hout, &hdrs[i], sizeof(WaveHdrCE));
        }
        wClose(hout);
        g_dl.media_owned = 0;
    }
    return 0;
}

/* =========================================================================
 * 4. Winsock2 (WS2.dll): UDP :55555 External Bridge + APIX2 198.18.24.1 Probe
 * ========================================================================= */
#define AF_INET_CE       2
#define SOCK_STREAM_CE   1
#define SOCK_DGRAM_CE    2
#define IPPROTO_TCP_CE   6
#define IPPROTO_UDP_CE   17
#define INVALID_SOCK_CE  (~0u)
#define FIONBIO_CE       0x8004667Eu

typedef struct { WORD wVersion, wHighVersion; char pad[408]; } WSADataCE;
typedef struct { short sin_family; unsigned short sin_port; unsigned int sin_addr; char sin_zero[8]; } SockAddrInCE;
typedef struct { unsigned int fd_count; unsigned int fd_array[1]; } FdSet1CE;
typedef struct { long tv_sec; long tv_usec; } TimeValCE;

static struct {
    int             ready;
    int           (*WSAStartup)(WORD, WSADataCE *);
    int           (*WSACleanup)(void);
    unsigned int  (*socket)(int, int, int);
    int           (*closesocket)(unsigned int);
    int           (*bind)(unsigned int, const SockAddrInCE *, int);
    int           (*connect)(unsigned int, const SockAddrInCE *, int);
    int           (*recvfrom)(unsigned int, void *, int, int, SockAddrInCE *, int *);
    int           (*select)(int, FdSet1CE *, FdSet1CE *, FdSet1CE *, const TimeValCE *);
    int           (*WSAIoctl)(unsigned int, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *, void *);
    unsigned int  (*inet_addr)(const char *);
    unsigned short(*htons)(unsigned short);
} ws;

static unsigned int g_udp_sock = INVALID_SOCK_CE;

static int ws_init(void) {
    if (ws.ready) return ws.ready > 0;
    ws.ready = -1;
    if (!g_dl.real_wince) return 0;
    HANDLE h = LoadLibraryW(L"WS2.dll");
    if (!h) return 0;
    ws.WSAStartup  = (int (*)(WORD, WSADataCE *))GetProcAddressW(h, L"WSAStartup");
    ws.WSACleanup  = (int (*)(void))GetProcAddressW(h, L"WSACleanup");
    ws.socket      = (unsigned int (*)(int, int, int))GetProcAddressW(h, L"socket");
    ws.closesocket = (int (*)(unsigned int))GetProcAddressW(h, L"closesocket");
    ws.bind        = (int (*)(unsigned int, const SockAddrInCE *, int))GetProcAddressW(h, L"bind");
    ws.connect     = (int (*)(unsigned int, const SockAddrInCE *, int))GetProcAddressW(h, L"connect");
    ws.recvfrom    = (int (*)(unsigned int, void *, int, int, SockAddrInCE *, int *))GetProcAddressW(h, L"recvfrom");
    ws.select      = (int (*)(int, FdSet1CE *, FdSet1CE *, FdSet1CE *, const TimeValCE *))GetProcAddressW(h, L"select");
    ws.WSAIoctl    = (int (*)(unsigned int, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *, void *))GetProcAddressW(h, L"WSAIoctl");
    ws.inet_addr   = (unsigned int (*)(const char *))GetProcAddressW(h, L"inet_addr");
    ws.htons       = (unsigned short (*)(unsigned short))GetProcAddressW(h, L"htons");
    if (!ws.WSAStartup || !ws.socket || !ws.closesocket || !ws.connect ||
        !ws.select || !ws.WSAIoctl || !ws.inet_addr || !ws.htons) {
        return 0;
    }
    WSADataCE wsa;
    memset(&wsa, 0, sizeof wsa);
    if (ws.WSAStartup(0x0202, &wsa) != 0) return 0;
    ws.ready = 1;
    return 1;
}

static unsigned int tcp_connect_timeout(const char *ip, unsigned short port, int timeout_ms) {
    if (!ws_init()) return INVALID_SOCK_CE;
    unsigned int s = ws.socket(AF_INET_CE, SOCK_STREAM_CE, IPPROTO_TCP_CE);
    if (s == INVALID_SOCK_CE) return INVALID_SOCK_CE;
    DWORD nb = 1, ret_b = 0;
    ws.WSAIoctl(s, FIONBIO_CE, &nb, sizeof nb, 0, 0, &ret_b, 0, 0);

    SockAddrInCE sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET_CE;
    sa.sin_port   = ws.htons(port);
    sa.sin_addr   = ws.inet_addr(ip);

    ws.connect(s, &sa, sizeof sa);
    FdSet1CE wfds = { 1, { s } };
    FdSet1CE efds = { 1, { s } };
    TimeValCE tv  = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
    int r = ws.select(0, 0, &wfds, &efds, &tv);
    if (r <= 0 || wfds.fd_count == 0 || efds.fd_count != 0) {
        ws.closesocket(s);
        return INVALID_SOCK_CE;
    }
    return s;
}

static void udp_bridge_init(void) {
    if (!ws_init() || !ws.bind || !ws.recvfrom || g_udp_sock != INVALID_SOCK_CE) return;
    unsigned int s = ws.socket(AF_INET_CE, SOCK_DGRAM_CE, IPPROTO_UDP_CE);
    if (s == INVALID_SOCK_CE) return;
    DWORD nb = 1, ret_b = 0;
    ws.WSAIoctl(s, FIONBIO_CE, &nb, sizeof nb, 0, 0, &ret_b, 0, 0);
    SockAddrInCE sa;
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET_CE;
    sa.sin_port   = ws.htons(55555);
    sa.sin_addr   = 0; /* INADDR_ANY */
    if (ws.bind(s, &sa, sizeof sa) != 0) {
        ws.closesocket(s);
        return;
    }
    g_udp_sock = s;
    ihu_log(L"[dim-link] UDP telemetry bridge listening on :55555");
}

static int match_key(const char *s, const char *k) {
    while (*k) { if (*s++ != *k++) return 0; }
    return *s == '=';
}

static long parse_int_val(const char *s) {
    int neg = 0;
    long v = 0;
    if (*s == '-') { neg = 1; ++s; }
    else if (*s == '+') { ++s; }
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); ++s; }
    return neg ? -v : v;
}

/* Parses comma-separated ASCII telemetry e.g. "clt=91,oil=102,boost=85,soc=784,gear=4,odo=239850" */
static void udp_bridge_poll(void) {
    if (g_udp_sock == INVALID_SOCK_CE || !ws.recvfrom) return;
    char pkt[256];
    for (int k = 0; k < 4; ++k) {
        FdSet1CE rfds = { 1, { g_udp_sock } };
        TimeValCE tv  = { 0, 0 };
        if (ws.select(0, &rfds, 0, 0, &tv) <= 0 || rfds.fd_count == 0) break;
        SockAddrInCE from;
        int from_len = sizeof from;
        int n = ws.recvfrom(g_udp_sock, pkt, (int)sizeof(pkt) - 1, 0, &from, &from_len);
        if (n <= 0) break;
        pkt[n] = 0;
        g_dl.udp_rx_cnt++;
        if (g_dl.demo_mode) continue;

        const char *p = pkt;
        while (*p) {
            while (*p == ' ' || *p == ',' || *p == '\r' || *p == '\n') ++p;
            if (!*p) break;
            if      (match_key(p, "clt"))   g_dl.coolant_c      = parse_int_val(p + 4);
            else if (match_key(p, "oil"))   g_dl.oil_temp_c     = parse_int_val(p + 4);
            else if (match_key(p, "boost")) g_dl.boost_bar_x100 = parse_int_val(p + 6);
            else if (match_key(p, "soc"))   g_dl.hv_soc_x10     = parse_int_val(p + 4);
            else if (match_key(p, "gear"))  g_dl.gear           = parse_int_val(p + 5);
            else if (match_key(p, "odo"))   g_dl.dim_odo_km     = parse_int_val(p + 4);
            else if (match_key(p, "spd"))   g_dl.speed_kmh      = parse_int_val(p + 4);
            else if (match_key(p, "rpm"))   g_dl.rpm            = parse_int_val(p + 4);
            while (*p && *p != ',' && *p != '\r' && *p != '\n') ++p;
        }
    }
}

static void udp_bridge_close(void) {
    if (g_udp_sock != INVALID_SOCK_CE && ws.ready > 0) {
        ws.closesocket(g_udp_sock);
        g_udp_sock = INVALID_SOCK_CE;
    }
}

/* =========================================================================
 * 5. 1-Tap SHCORE 4 KB Page + QtVictoriaIF + APIX2 Probe -> USB
 * ========================================================================= */
static void run_dim_probe_now(void) {
    static char          report[16384];
    static unsigned char sh_page[PMEM_PAGE_SIZE];
    int p = 0;
    g_dl.probe_state = 1;
    g_dl.probe_snap_cnt++;

    wchar_t out_dir[320], out_file[360];
    int on_usb = find_usb_out_dir(out_dir);

    p = buf_puts(report, sizeof report, p,
        "=== VOLVO SPA IHU 3.2 + 12.3\" DIM TELEMETRY & SHCORE SNAPSHOT v0.2.0 ===\r\n");
    p = buf_puts(report, sizeof report, p, "Snapshot #: ");
    p = buf_puti(report, sizeof report, p, (long)g_dl.probe_snap_cnt);
    p = buf_puts(report, sizeof report, p, "   TickMs: ");
    p = buf_puti(report, sizeof report, p, (long)GetTickCount());
    p = buf_puts(report, sizeof report, p, "\r\nSHCORE 0xE80AF000: ");
    p = buf_puts(report, sizeof report, p, g_dl.shcore_ok == 1 ? "LIVE\r\n" : "UNMAPPED/BENCH\r\n");
    p = buf_puts(report, sizeof report, p, "QtVictoriaIF Mask: ");
    p = buf_puti(report, sizeof report, p, g_dl.carstat_ok);
    p = buf_puts(report, sizeof report, p, "   MediaFocusOwned: ");
    p = buf_puti(report, sizeof report, p, g_dl.media_owned);
    p = buf_puts(report, sizeof report, p, "   QIVIBuiltInDIM: ");
    p = buf_puts(report, sizeof report, p, g_dl.dim_connected ? "BOUND\r\n\r\n" : "NOT_BOUND\r\n\r\n");

    /* [1] Live Decoded Values */
    p = buf_puts(report, sizeof report, p, "[1] Live Decoded Signals:\r\n  RPM=");
    p = buf_puti(report, sizeof report, p, g_dl.rpm);
    p = buf_puts(report, sizeof report, p, "  TorqueNm=");
    p = buf_puti(report, sizeof report, p, g_dl.torque_nm);
    p = buf_puts(report, sizeof report, p, "  ShaftRaw=");
    p = buf_puti(report, sizeof report, p, g_dl.shaft_raw);
    p = buf_puts(report, sizeof report, p, "  InDrive=");
    p = buf_puti(report, sizeof report, p, g_dl.in_drive);
    p = buf_puts(report, sizeof report, p, "\r\n  SpeedKmh=");
    p = buf_puti(report, sizeof report, p, g_dl.speed_kmh);
    p = buf_puts(report, sizeof report, p, "  HeadingDeg10=");
    p = buf_puti(report, sizeof report, p, g_dl.heading_deg10);
    p = buf_puts(report, sizeof report, p, "  RangeDTE=");
    p = buf_puti(report, sizeof report, p, g_dl.range_km);
    p = buf_puts(report, sizeof report, p, "  FuelNow=");
    p = buf_puti(report, sizeof report, p, g_dl.fuel_now_raw);
    p = buf_puts(report, sizeof report, p, "  FuelAvg=");
    p = buf_puti(report, sizeof report, p, g_dl.fuel_avg_raw);
    p = buf_puts(report, sizeof report, p, "  ClimateRaw=");
    p = buf_puti(report, sizeof report, p, g_dl.climate_raw);
    p = buf_puts(report, sizeof report, p, "\r\n  DoorsMask=0x");
    p = buf_puthex(report, sizeof report, p, (unsigned)g_dl.doors_mask, 6);
    p = buf_puts(report, sizeof report, p, "  TyresPacked=0x");
    p = buf_puthex(report, sizeof report, p, (unsigned)g_dl.tyres_packed, 8);
    p = buf_puts(report, sizeof report, p, "  DIMReqCnt=");
    p = buf_puti(report, sizeof report, p, g_dl.dim_req_cnt);
    p = buf_puts(report, sizeof report, p, "  DIMSelCnt=");
    p = buf_puti(report, sizeof report, p, g_dl.dim_sel_cnt);
    p = buf_puts(report, sizeof report, p, "\r\n  RawDoIPState=");
    p = buf_puti(report, sizeof report, p, g_dl.raw_doip_state);
    p = buf_puts(report, sizeof report, p, "  RawDoIPRx=");
    p = buf_puti(report, sizeof report, p, g_dl.raw_doip_rx_cnt);
    p = buf_puts(report, sizeof report, p, "  CoolantC=");
    p = buf_puti(report, sizeof report, p, g_dl.coolant_c);
    p = buf_puts(report, sizeof report, p, "  OilTempC=");
    p = buf_puti(report, sizeof report, p, g_dl.oil_temp_c);
    p = buf_puts(report, sizeof report, p, "  BoostX100=");
    p = buf_puti(report, sizeof report, p, g_dl.boost_bar_x100);
    p = buf_puts(report, sizeof report, p, "  HVSoCX10=");
    p = buf_puti(report, sizeof report, p, g_dl.hv_soc_x10);
    p = buf_puts(report, sizeof report, p, "  Gear=");
    p = buf_puti(report, sizeof report, p, g_dl.gear);
    p = buf_puts(report, sizeof report, p, "  OdoKm=");
    p = buf_puti(report, sizeof report, p, g_dl.dim_odo_km);
    p = buf_puts(report, sizeof report, p, "\r\n\r\n");

    /* [2] Raw QtVictoriaIF CarSignal_Info (40B) + Extension (14B) */
    p = buf_puts(report, sizeof report, p, "[2] Raw QVICIF_CarSignal_Info (40B) & Extension (14B):\r\n  Info: ");
    for (int i = 0; i < 40; ++i) {
        p = buf_puthex(report, sizeof report, p, vic.last_info_raw[i], 2);
        p = buf_puts(report, sizeof report, p, " ");
    }
    p = buf_puts(report, sizeof report, p, "\r\n  Ext:  ");
    for (int i = 0; i < 14; ++i) {
        p = buf_puthex(report, sizeof report, p, vic.last_ext_raw[i], 2);
        p = buf_puts(report, sizeof report, p, " ");
    }
    p = buf_puts(report, sizeof report, p, "\r\n\r\n");

    /* [3] Private APIX2 198.18.24.1:50000 Link Check */
    p = buf_puts(report, sizeof report, p, "[3] Private APIX2 Ethernet Link to DIM (198.18.24.1:50000):\r\n");
    if (g_dl.real_wince && ws_init()) {
        unsigned int s = tcp_connect_timeout("198.18.24.1", 50000, 200);
        if (s != INVALID_SOCK_CE) {
            g_dl.apix_50000_open = 1;
            ws.closesocket(s);
            p = buf_puts(report, sizeof report, p, "  198.18.24.1:50000 -> OPEN (Direct IHU<->DIM pipe verified)\r\n\r\n");
        } else {
            p = buf_puts(report, sizeof report, p, "  198.18.24.1:50000 -> closed/filtered\r\n\r\n");
        }
    } else {
        p = buf_puts(report, sizeof report, p, "  WS2.dll offline simulator mode.\r\n\r\n");
    }

    /* [4] Full 4 KB SHCORE 0xE80AF000 Sub-CPU Shared SRAM Dump */
    p = buf_puts(report, sizeof report, p, "[4] SHCORE 0xE80AF000..0xE80AFFFF Non-Zero Mailboxes:\r\n");
    if (g_val_page && g_rpmem) {
        DWORD got = 0;
        memset(sh_page, 0, sizeof sh_page);
        if (g_rpmem(OWN_PROCESS, g_val_page, sh_page, PMEM_PAGE_SIZE, &got) && got == PMEM_PAGE_SIZE) {
            wsprintfW(out_file, L"%s\\shcore_af000_%d.bin", out_dir, (int)g_dl.probe_snap_cnt);
            HANDLE hb = CreateFileW(out_file, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
            if (hb != INVALID_HANDLE_VALUE) {
                DWORD put = 0;
                WriteFile(hb, sh_page, PMEM_PAGE_SIZE, &put, 0);
                FlushFileBuffers(hb);
                CloseHandle(hb);
            }
            int lines_shown = 0;
            for (unsigned off = 0; off < PMEM_PAGE_SIZE && lines_shown < 140; off += 16) {
                int nz = 0;
                for (unsigned k = 0; k < 16; ++k) if (sh_page[off + k] != 0) { nz = 1; break; }
                if (!nz) continue;
                p = buf_puts(report, sizeof report, p, "  +0x");
                p = buf_puthex(report, sizeof report, p, off, 3);
                p = buf_puts(report, sizeof report, p, ": ");
                for (unsigned k = 0; k < 16; ++k) {
                    p = buf_puthex(report, sizeof report, p, sh_page[off + k], 2);
                    p = buf_puts(report, sizeof report, p, " ");
                }
                p = buf_puts(report, sizeof report, p, "\r\n");
                lines_shown++;
            }
        } else {
            p = buf_puts(report, sizeof report, p, "  ReadProcessMemory(0xE80AF000) failed.\r\n");
        }
    } else {
        p = buf_puts(report, sizeof report, p, "  SHCORE unmapped (desktop simulator).\r\n");
    }

    wsprintfW(out_file, L"%s\\dim_probe.txt", out_dir);
    HANDLE hf = CreateFileW(out_file, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD put = 0;
        WriteFile(hf, report, (DWORD)p, &put, 0);
        FlushFileBuffers(hf);
        CloseHandle(hf);
    }

    if (on_usb) {
        wchar_t src_log[340], dst_log[360];
        wsprintfW(src_log, L"%sdata\\view.log", g_base);
        wsprintfW(dst_log, L"%s\\view.log", out_dir);
        copy_file_simple(src_log, dst_log);

        wsprintfW(out_file, L"%sdata\\dim_probe.txt", g_base);
        HANDLE h2 = CreateFileW(out_file, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
        if (h2 != INVALID_HANDLE_VALUE) {
            DWORD put = 0;
            WriteFile(h2, report, (DWORD)p, &put, 0);
            CloseHandle(h2);
        }
    }

    g_dl.probe_state = on_usb ? 2 : 3;
    ihu_log(L"[dim-link] Snapshot #%d saved (usb=%d, bytes=%d)", (int)g_dl.probe_snap_cnt, on_usb, p);
}

/* =========================================================================
 * 6. Demo Generator — ONLY Runs When demo_mode == 1 OR Desktop Preview!
 * ========================================================================= */
static int tri_wave(unsigned tick, unsigned period, int lo, int hi) {
    unsigned ph = tick % period;
    unsigned half = period / 2;
    if (ph <= half) return lo + (int)(((long)(hi - lo) * (long)ph) / (long)half);
    return hi - (int)(((long)(hi - lo) * (long)(ph - half)) / (long)half);
}

static void clear_to_unset(void) {
    g_dl.rpm            = DL_UNSET;
    g_dl.torque_nm      = DL_UNSET;
    g_dl.shaft_raw      = DL_UNSET;
    g_dl.speed_kmh      = DL_UNSET;
    g_dl.heading_deg10  = DL_UNSET;
    g_dl.accel_mg       = 0;
    g_dl.range_km       = DL_UNSET;
    g_dl.fuel_now_raw   = DL_UNSET;
    g_dl.fuel_avg_raw   = DL_UNSET;
    g_dl.speed_avg_kmh  = DL_UNSET;
    g_dl.climate_raw    = DL_UNSET;
    g_dl.coolant_c      = DL_UNSET;
    g_dl.oil_temp_c     = DL_UNSET;
    g_dl.oil_press_kpa  = DL_UNSET;
    g_dl.boost_bar_x100 = DL_UNSET;
    g_dl.batt_12v_mv    = DL_UNSET;
    g_dl.hv_soc_x10     = DL_UNSET;
    g_dl.hv_volt_v      = DL_UNSET;
    g_dl.hv_curr_x10    = DL_UNSET;
    g_dl.gear           = DL_UNSET;
    g_dl.atf_temp_c     = DL_UNSET;
    g_dl.dim_odo_km     = DL_UNSET;
}

static void demo_step(DWORD now) {
    int rpm   = tri_wave(now, 9000, 900, 5400);
    int speed = tri_wave(now, 18000, 0, 128);
    int trq   = 40 + ((rpm - 900) * 320) / 4500;
    int boost = ((rpm - 2100) * 165) / 3300;

    g_dl.rpm            = rpm;
    g_dl.torque_nm      = trq;
    if (trq > g_dl.peak_torque_nm) g_dl.peak_torque_nm = trq;
    g_dl.shaft_raw      = speed * 28;
    g_dl.in_drive       = (speed > 0) ? 1 : 0;
    g_dl.speed_kmh      = speed;
    g_dl.heading_deg10  = (now / 25) % 3600;
    g_dl.accel_mg       = tri_wave(now, 6000, -280, 340);
    g_dl.range_km       = 540;
    g_dl.fuel_now_raw   = 58 + (rpm / 120);
    g_dl.fuel_avg_raw   = 64;
    g_dl.speed_avg_kmh  = 52;
    g_dl.climate_raw    = 215;
    g_dl.coolant_c      = 90;
    g_dl.oil_temp_c     = 98;
    g_dl.oil_press_kpa  = 380;
    g_dl.boost_bar_x100 = boost;
    g_dl.batt_12v_mv    = 14300;
    g_dl.hv_soc_x10     = 780;
    g_dl.hv_volt_v      = 358;
    g_dl.hv_curr_x10    = 145;
    g_dl.gear           = 1 + (speed / 22);
    g_dl.atf_temp_c     = 76;
    g_dl.dim_odo_km     = 240100;
}

static DWORD bridge_worker(void *arg) {
    (void)arg;
    g_dl.shcore_ok = pmem_init() ? 1 : 2;
    udp_bridge_init();

    while (!g_quit) {
        DWORD now = GetTickCount();

        if (g_probe_req) {
            g_probe_req = 0;
            run_dim_probe_now();
        }

        if (g_vcm_exp_req) {
            g_vcm_exp_req = 0;
            vcm_exp_run_now(g_base);
            wchar_t out_dir[320], src_log[340], dst_log[360];
            if (find_usb_out_dir(out_dir)) {
                wsprintfW(src_log, L"%sdata\\view.log", g_base);
                wsprintfW(dst_log, L"%s\\view.log", out_dir);
                copy_file_simple(src_log, dst_log);
            }
        }

        if (g_dl.real_wince && !g_dl.demo_mode) {
            /* STRICT LIVE MODE ON CAR: Never call demo_step()! */
            pmem_poll();
            udp_bridge_poll();
            vcm_raw_poll_step(now);
        } else {
            /* Explicit Demo Mode OR Desktop Preview */
            demo_step(now);
        }

        Sleep(15); /* ~66 Hz SHCORE polling */
    }

    vcm_raw_poller_close();
    udp_bridge_close();
    pmem_close();
    return 0;
}

static DWORD g_last_gui_vic_ms = 0;

void dim_bridge_gui_tick(void) {
    if (!g_dl.real_wince) return;
    DWORD now = GetTickCount();
    vicif_init();
    if (!g_dl.demo_mode && (g_last_gui_vic_ms == 0 || now - g_last_gui_vic_ms >= 240u)) {
        g_last_gui_vic_ms = now | 1u;
        vicif_poll();
    }
    media_focus_gui_step(now);
}

/* =========================================================================
 * 7. Dynamic 160x160 24-bit BMP Gauge Card + Native DIM Menu Formatter
 * ========================================================================= */
#define CARD_W 160
#define CARD_H 160

static unsigned char g_bmp_buf[54 + CARD_W * CARD_H * 3];

static void card_rect(int x0, int y0, int w, int h, unsigned rgb) {
    if (x0 < 0) { w += x0; x0 = 0; }
    if (y0 < 0) { h += y0; y0 = 0; }
    if (x0 + w > CARD_W) w = CARD_W - x0;
    if (y0 + h > CARD_H) h = CARD_H - y0;
    if (w <= 0 || h <= 0) return;
    BYTE b = (BYTE)(rgb & 0xFFu), g = (BYTE)((rgb >> 8) & 0xFFu), r = (BYTE)((rgb >> 16) & 0xFFu);
    for (int y = y0; y < y0 + h; ++y) {
        int by = (CARD_H - 1 - y);
        BYTE *row = g_bmp_buf + 54 + (by * CARD_W + x0) * 3;
        for (int x = 0; x < w; ++x) {
            row[x * 3 + 0] = b;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
    }
}

static unsigned char bmp_glyph(char c, int row) {
    static const unsigned char digits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E},
        {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, {0x1F,0x02,0x04,0x06,0x01,0x11,0x0E},
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E},
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, {0x1F,0x01,0x02,0x04,0x08,0x08,0x08},
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}
    };
    if (c >= '0' && c <= '9') return digits[c - '0'][row];
    switch (c) {
        case 'A': return ("\x0E\x11\x11\x1F\x11\x11\x11")[row];
        case 'B': return ("\x1E\x11\x11\x1E\x11\x11\x1E")[row];
        case 'C': return ("\x0E\x11\x10\x10\x10\x11\x0E")[row];
        case 'D': return ("\x1E\x11\x11\x11\x11\x11\x1E")[row];
        case 'E': return ("\x1F\x10\x10\x1E\x10\x10\x1F")[row];
        case 'F': return ("\x1F\x10\x10\x1E\x10\x10\x10")[row];
        case 'G': return ("\x0E\x11\x10\x17\x11\x11\x0F")[row];
        case 'H': return ("\x11\x11\x11\x1F\x11\x11\x11")[row];
        case 'I': return ("\x0E\x04\x04\x04\x04\x04\x0E")[row];
        case 'K': return ("\x11\x12\x14\x18\x14\x12\x11")[row];
        case 'L': return ("\x10\x10\x10\x10\x10\x10\x1F")[row];
        case 'M': return ("\x11\x1B\x15\x15\x11\x11\x11")[row];
        case 'N': return ("\x11\x19\x15\x13\x11\x11\x11")[row];
        case 'O': return ("\x0E\x11\x11\x11\x11\x11\x0E")[row];
        case 'P': return ("\x1E\x11\x11\x1E\x10\x10\x10")[row];
        case 'R': return ("\x1E\x11\x11\x1E\x14\x12\x11")[row];
        case 'S': return ("\x0F\x10\x10\x0E\x01\x01\x1E")[row];
        case 'T': return ("\x1F\x04\x04\x04\x04\x04\x04")[row];
        case 'U': return ("\x11\x11\x11\x11\x11\x11\x0E")[row];
        case 'V': return ("\x11\x11\x11\x11\x11\x0A\x04")[row];
        case '+': return ("\x00\x04\x04\x1F\x04\x04\x00")[row];
        case '-': return ("\x00\x00\x00\x1F\x00\x00\x00")[row];
        case '.': return ("\x00\x00\x00\x00\x00\x0C\x0C")[row];
        case '%': return ("\x18\x19\x02\x04\x08\x13\x03")[row];
        default:  return 0;
    }
}

static void card_str(int x, int y, int sc, const char *s, unsigned rgb) {
    for (; *s; ++s, x += 6 * sc) {
        if (*s == ' ') continue;
        for (int r = 0; r < 7; ++r) {
            unsigned char bits = bmp_glyph(*s, r);
            for (int c = 0; c < 5; ++c) {
                if (bits & (0x10u >> c)) card_rect(x + c * sc, y + r * sc, sc, sc, rgb);
            }
        }
    }
}

static void write_le32(BYTE *p, unsigned v) {
    p[0] = (BYTE)(v & 0xFF); p[1] = (BYTE)((v >> 8) & 0xFF);
    p[2] = (BYTE)((v >> 16) & 0xFF); p[3] = (BYTE)((v >> 24) & 0xFF);
}
static void write_le16(BYTE *p, unsigned v) {
    p[0] = (BYTE)(v & 0xFF); p[1] = (BYTE)((v >> 8) & 0xFF);
}

static int render_card_bmp_file(wchar_t *out_path) {
    memset(g_bmp_buf, 0, 54);
    unsigned total = 54u + CARD_W * CARD_H * 3u;
    g_bmp_buf[0] = 'B'; g_bmp_buf[1] = 'M';
    write_le32(g_bmp_buf + 2, total);
    write_le32(g_bmp_buf + 10, 54u);
    write_le32(g_bmp_buf + 14, 40u);
    write_le32(g_bmp_buf + 18, CARD_W);
    write_le32(g_bmp_buf + 22, CARD_H);
    write_le16(g_bmp_buf + 26, 1u);
    write_le16(g_bmp_buf + 28, 24u);
    write_le32(g_bmp_buf + 34, CARD_W * CARD_H * 3u);

    card_rect(0, 0, CARD_W, CARD_H, 0x0B121Cu);
    card_rect(0, 0, CARD_W, 4, 0x34D0EBu);
    card_rect(0, CARD_H - 4, CARD_W, 4, 0xF5B324u);

    char num[24];
    int p = 0, pct1 = 10, pct2 = 10;
    const char *hdr = "ENGINE RPM";
    unsigned col1 = 0xF5B324u, col2 = 0x34D0EBu;

    if (g_dl.page == DL_PAGE_POWERTRAIN) {
        hdr = "ENGINE RPM";
        if (g_dl.rpm > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.rpm);
            pct1 = ((int)g_dl.rpm * 100) / 6500;
        } else buf_puts(num, sizeof num, 0, "--");
        pct2 = g_dl.torque_nm > DL_UNSET ? (((int)g_dl.torque_nm + 60) * 100) / 460 : 8;
    } else if (g_dl.page == DL_PAGE_RANGE_TRIP) {
        hdr = "SPEED KMH";
        if (g_dl.speed_kmh > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.speed_kmh);
            pct1 = ((int)g_dl.speed_kmh * 100) / 180;
        } else buf_puts(num, sizeof num, 0, "--");
        pct2 = g_dl.range_km > DL_UNSET ? ((int)g_dl.range_km * 100) / 700 : 8;
    } else if (g_dl.page == DL_PAGE_CABIN_TYRE) {
        hdr = "RANGE KM";
        if (g_dl.range_km > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.range_km);
            pct1 = ((int)g_dl.range_km * 100) / 700;
        } else buf_puts(num, sizeof num, 0, "--");
        pct2 = ((int)g_dl.illum_level * 100) / 15;
    } else {
        hdr = g_dl.raw_doip_rx_cnt > 0 ? "VCM DOIP" : "EXT BRIDGE";
        if (g_dl.oil_temp_c > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.oil_temp_c);
            buf_puts(num, sizeof num, p, "C");
            pct1 = ((int)g_dl.oil_temp_c * 100) / 130;
        } else if (g_dl.coolant_c > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.coolant_c);
            buf_puts(num, sizeof num, p, "C");
            pct1 = ((int)g_dl.coolant_c * 100) / 120;
        } else buf_puts(num, sizeof num, 0, "DOIP");
        pct2 = (g_dl.raw_doip_rx_cnt > 0 || g_dl.udp_rx_cnt > 0) ? 100 : 12;
    }

    if (pct1 < 4) pct1 = 4; else if (pct1 > 100) pct1 = 100;
    if (pct2 < 4) pct2 = 4; else if (pct2 > 100) pct2 = 100;

    card_str(14, 16, 2, hdr, 0x9BB0C7u);
    card_str(14, 46, 4, num, 0xFFFFFFu);

    card_rect(14, 96, 132, 16, 0x162232u);
    card_rect(14, 96, (132 * pct1) / 100, 16, col1);

    card_rect(14, 124, 132, 14, 0x162232u);
    card_rect(14, 124, (132 * pct2) / 100, 14, col2);

    g_bmp_flip ^= 1;
    wsprintfW(out_path, L"%sdata\\dim_card_%d.bmp", g_base, g_bmp_flip);
    HANDLE hf = CreateFileW(out_path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (hf == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    BOOL ok = WriteFile(hf, g_bmp_buf, total, &put, 0) && put == total;
    CloseHandle(hf);
    return ok != 0;
}

void dim_bridge_format_menu_row(unsigned int idx, wchar_t *out, int max_chars) {
    (void)max_chars;
    long pg = g_dl.page;
    int rpm = g_dl.rpm > DL_UNSET ? (int)g_dl.rpm : 0;
    int trq = g_dl.torque_nm > DL_UNSET ? (int)g_dl.torque_nm : 0;

    switch (idx) {
        case DL_ITEM_HERO_A:
            if (pg == DL_PAGE_POWERTRAIN) {
                if (g_dl.rpm > DL_UNSET)
                    wsprintfW(out, L"Engine %d RPM  |  %s", rpm, g_dl.in_drive ? L"DRIVE" : L"P/N");
                else
                    wsprintfW(out, L"Engine -- RPM");
            } else if (pg == DL_PAGE_RANGE_TRIP) {
                if (g_dl.speed_kmh > DL_UNSET)
                    wsprintfW(out, L"Speed %d km/h  |  Hdg %d deg", (int)g_dl.speed_kmh,
                              g_dl.heading_deg10 > DL_UNSET ? (int)(g_dl.heading_deg10 / 10) : 0);
                else
                    wsprintfW(out, L"Speed -- km/h");
            } else if (pg == DL_PAGE_CABIN_TYRE) {
                wsprintfW(out, L"Tyres %x  |  Doors %x", (unsigned)g_dl.tyres_packed, (unsigned)g_dl.doors_mask);
            } else {
                if (g_dl.oil_temp_c > DL_UNSET || g_dl.coolant_c > DL_UNSET)
                    wsprintfW(out, L"Coolant %d C  |  Oil %d C",
                              g_dl.coolant_c > DL_UNSET ? (int)g_dl.coolant_c : 0,
                              g_dl.oil_temp_c > DL_UNSET ? (int)g_dl.oil_temp_c : 0);
                else
                    wsprintfW(out, L"DoIP:%d  UDP:%d pkt",
                              (int)g_dl.raw_doip_rx_cnt, (int)g_dl.udp_rx_cnt);
            }
            break;

        case DL_ITEM_HERO_B:
            if (pg == DL_PAGE_POWERTRAIN) {
                if (g_dl.torque_nm > DL_UNSET)
                    wsprintfW(out, L"Torque %d Nm  (Peak %d Nm)", trq, (int)g_dl.peak_torque_nm);
                else
                    wsprintfW(out, L"Torque -- Nm");
            } else if (pg == DL_PAGE_RANGE_TRIP) {
                if (g_dl.range_km > DL_UNSET)
                    wsprintfW(out, L"Range %d %s  |  Avg %d km/h", (int)g_dl.range_km,
                              g_dl.range_unit ? L"mi" : L"km",
                              g_dl.speed_avg_kmh > DL_UNSET ? (int)g_dl.speed_avg_kmh : 0);
                else
                    wsprintfW(out, L"Range -- km");
            } else if (pg == DL_PAGE_CABIN_TYRE) {
                wsprintfW(out, L"%s  |  Illum %d/15  |  Clim %d",
                          g_dl.day_night ? L"Day" : L"Night", (int)g_dl.illum_level,
                          g_dl.climate_raw > DL_UNSET ? (int)g_dl.climate_raw : 0);
            } else {
                if (g_dl.boost_bar_x100 > DL_UNSET)
                    wsprintfW(out, L"Boost %d/100 bar  |  HV %d%%",
                              (int)g_dl.boost_bar_x100,
                              g_dl.hv_soc_x10 > DL_UNSET ? (int)(g_dl.hv_soc_x10 / 10) : 0);
                else
                    wsprintfW(out, L"ESP32 / DIM Bridge Ready");
            }
            break;

        case DL_ITEM_HERO_C:
            if (g_dl.shaft_raw > DL_UNSET)
                wsprintfW(out, L"Shaft %d  |  FuelNow %d", (int)g_dl.shaft_raw,
                          g_dl.fuel_now_raw > DL_UNSET ? (int)g_dl.fuel_now_raw : 0);
            else
                wsprintfW(out, L"SHCORE %s", g_dl.shcore_ok == 1 ? L"LIVE" : L"SIM");
            break;

        case DL_ITEM_NEXT_PAGE:
            wsprintfW(out, L"[Page %d/4] Next Telemetry >>", (int)(pg + 1));
            break;

        case DL_ITEM_DROP_MARKER:
            wsprintfW(out, L"[Snapshot] Log CSV (#%d)", (int)g_dl.marker_cnt);
            break;

        case DL_ITEM_TOGGLE_HUD:
            wsprintfW(out, L"[Center HUD] %s", g_dl.dim_hud_overlay ? L"ON -> Turn OFF" : L"OFF -> Turn ON");
            break;

        case DL_ITEM_RUN_PROBE:
            wsprintfW(out, L"[USB Dump] Save SHCORE #%d", (int)(g_dl.probe_snap_cnt + 1));
            break;

        default:
            wsprintfW(out, L"Wheel:%d  Keys:%d  %s",
                      (int)g_dl.dim_sel_cnt, (int)g_dl.wheel_key_cnt,
                      g_dl.demo_mode ? L"DEMO" : L"LIVE");
            break;
    }
}

int dim_bridge_build_sound_area(wchar_t *line0, wchar_t *line1, wchar_t *line2,
                                wchar_t *line3, wchar_t *bmp_path) {
    dim_bridge_format_menu_row(DL_ITEM_HERO_A, line0, 64);
    dim_bridge_format_menu_row(DL_ITEM_HERO_B, line1, 64);
    dim_bridge_format_menu_row(DL_ITEM_HERO_C, line2, 64);
    wsprintfW(line3, L"DIM Link v0.2 P%d/4  |  %s",
              (int)(g_dl.page + 1), g_dl.demo_mode ? L"DEMO" : L"66Hz LIVE");
    if (!render_card_bmp_file(bmp_path)) {
        wsprintfW(bmp_path, L"%stile.png", g_base);
    }
    g_dl.dim_push_cnt++;
    return 1;
}

/* =========================================================================
 * 8. User, DIM Submenu & Steering-Wheel Media Key Actions
 * ========================================================================= */
void dim_bridge_next_page(void) {
    g_dl.page = (g_dl.page + 1) % DL_PAGE_COUNT;
}

void dim_bridge_prev_page(void) {
    g_dl.page = (g_dl.page + DL_PAGE_COUNT - 1) % DL_PAGE_COUNT;
}

void dim_bridge_set_page(int p) {
    if (p >= 0 && p < DL_PAGE_COUNT) g_dl.page = p;
}

void dim_bridge_toggle_demo(void) {
    if (g_dl.demo_mode) {
        g_dl.demo_mode = 0;
        if (g_dl.real_wince) {
            clear_to_unset();
            vcm_raw_poller_reset();
        }
    } else {
        g_dl.demo_mode = 1;
    }
}

void dim_bridge_toggle_media_focus(void) {
    if (g_dl.media_focus) {
        g_dl.media_focus = 0;
    } else {
        g_dl.media_focus = 1;
        g_media_reask = 1;
    }
}

void dim_bridge_toggle_hud(void) {
    g_dl.dim_hud_overlay = g_dl.dim_hud_overlay ? 0 : 1;
}

void dim_bridge_drop_marker(const char *source_tag) {
    char line[360];
    int p = 0;
    g_dl.marker_cnt++;
    p = buf_puti(line, sizeof line, p, (long)g_dl.marker_cnt);
    p = buf_puts(line, sizeof line, p, ",");
    p = buf_puti(line, sizeof line, p, (long)GetTickCount());
    p = buf_puts(line, sizeof line, p, ",");
    p = buf_puts(line, sizeof line, p, source_tag);
    p = buf_puts(line, sizeof line, p, ",rpm=");
    p = buf_puti(line, sizeof line, p, g_dl.rpm);
    p = buf_puts(line, sizeof line, p, ",trqNm=");
    p = buf_puti(line, sizeof line, p, g_dl.torque_nm);
    p = buf_puts(line, sizeof line, p, ",shaft=");
    p = buf_puti(line, sizeof line, p, g_dl.shaft_raw);
    p = buf_puts(line, sizeof line, p, ",spdKmh=");
    p = buf_puti(line, sizeof line, p, g_dl.speed_kmh);
    p = buf_puts(line, sizeof line, p, ",rangeKm=");
    p = buf_puti(line, sizeof line, p, g_dl.range_km);
    p = buf_puts(line, sizeof line, p, ",fuelNow=");
    p = buf_puti(line, sizeof line, p, g_dl.fuel_now_raw);
    p = buf_puts(line, sizeof line, p, ",clim=");
    p = buf_puti(line, sizeof line, p, g_dl.climate_raw);
    p = buf_puts(line, sizeof line, p, ",clt=");
    p = buf_puti(line, sizeof line, p, g_dl.coolant_c);
    p = buf_puts(line, sizeof line, p, ",oil=");
    p = buf_puti(line, sizeof line, p, g_dl.oil_temp_c);
    p = buf_puts(line, sizeof line, p, ",boost=");
    p = buf_puti(line, sizeof line, p, g_dl.boost_bar_x100);
    p = buf_puts(line, sizeof line, p, ",soc=");
    p = buf_puti(line, sizeof line, p, g_dl.hv_soc_x10);
    p = buf_puts(line, sizeof line, p, ",gear=");
    p = buf_puti(line, sizeof line, p, g_dl.gear);
    p = buf_puts(line, sizeof line, p, ",odo=");
    p = buf_puti(line, sizeof line, p, g_dl.dim_odo_km);
    p = buf_puts(line, sizeof line, p, "\r\n");

    wchar_t out_dir[320], out_file[360];
    find_usb_out_dir(out_dir);
    wsprintfW(out_file, L"%s\\markers.csv", out_dir);
    HANDLE hf = CreateFileW(out_file, GENERIC_WRITE, FILE_SHARE_READ, 0, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (hf != INVALID_HANDLE_VALUE) {
        SetFilePointer(hf, 0, 0, FILE_END);
        DWORD put = 0;
        WriteFile(hf, line, (DWORD)p, &put, 0);
        CloseHandle(hf);
    }
    ihu_log(L"[dim-link] marker #%d logged", (int)g_dl.marker_cnt);
}

void dim_bridge_trigger_probe(void) {
    if (g_dl.probe_state != 1) g_probe_req = 1;
}

void dim_bridge_trigger_vcm_exp(void) {
    if (g_dl.vcm_exp_state == VCM_EXP_RUNNING) return;
    g_dl.vcm_exp_state = VCM_EXP_RUNNING;
    g_vcm_exp_req = 1;
}

void dim_bridge_on_dim_select(unsigned int item_id) {
    g_dl.dim_sel_cnt++;
    g_dl.dim_last_item = (long)item_id;
    ihu_log(L"[dim-link] DIM->IHU steering wheel selected item %u", item_id);

    switch (item_id) {
        case DL_ITEM_HERO_A:
        case DL_ITEM_HERO_B:
        case DL_ITEM_HERO_C:
        case DL_ITEM_NEXT_PAGE:
            dim_bridge_next_page();
            break;
        case DL_ITEM_DROP_MARKER:
            dim_bridge_drop_marker("DIM_WHEEL");
            break;
        case DL_ITEM_TOGGLE_HUD:
            dim_bridge_toggle_hud();
            break;
        case DL_ITEM_RUN_PROBE:
            dim_bridge_trigger_probe();
            break;
        default:
            dim_bridge_toggle_demo();
            break;
    }
}

void dim_bridge_on_wheel_key(int key_code) {
    g_dl.wheel_key_cnt++;
    ihu_log(L"[dim-link] steering wheel media key 0x%x", (unsigned)key_code);
    /* Qt::Key_MediaNext = 0x01000083, Qt::Key_MediaPrevious = 0x01000082 */
    if (key_code == 0x01000082) {
        dim_bridge_prev_page();
    } else if (key_code == 0x01000083) {
        dim_bridge_next_page();
    } else {
        dim_bridge_drop_marker("WHEEL_MEDIA_KEY");
    }
}

void dim_bridge_init(const wchar_t *base_dir) {
    int i = 0;
    while (base_dir[i] && i < 285) { g_base[i] = base_dir[i]; ++i; }
    g_base[i] = 0;
    g_dl.real_wince = (GetFileAttributesW(L"\\Windows\\coredll.dll") != INVALID_FILE_ATTRIBUTES ||
                       GetFileAttributesW(L"\\SD2\\APL\\EXE\\IVIExtension.dll") != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    if (g_dl.real_wince) clear_to_unset();
    g_quit = 0;
    g_media_reask = 1;
    DWORD tid = 0, mtid = 0;
    g_worker       = CreateThread(0, 0, bridge_worker, 0, 0, &tid);
    g_media_thread = CreateThread(0, 0, media_focus_worker, 0, 0, &mtid);
    dim_plane_init(base_dir);
}

void dim_bridge_shutdown(void) {
    dim_plane_stop();
    g_quit = 1;
    g_dl.media_focus = 0;
    if (g_media_thread) {
        WaitForSingleObject(g_media_thread, 800);
        CloseHandle(g_media_thread);
        g_media_thread = 0;
    }
    if (g_worker) {
        WaitForSingleObject(g_worker, 800);
        CloseHandle(g_worker);
        g_worker = 0;
    }
    if (aud.res && aud.rep_stop) {
        aud.rep_stop(aud.res);
        if (aud.rel_ent) aud.rel_ent(aud.res);
    }
    vicif_stop();
}
