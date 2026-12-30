/* SPDX-License-Identifier: MIT
 * DIM Link v0.2.3 — Zero-Dongle Internal IHU 3.2 Performance & Hybrid Telemetry Engine
 *
 * 100% self-contained on the Volvo SPA IHU 3.2 (zero OBD dongle, zero VCM DoIP sockets):
 *   1. SHCORE 0xE80AF380 (66 Hz): Engine RPM, Crank Torque Nm, Real-Time Mechanical
 *      Horsepower & kW (`Torque * RPM / 7023` & `/ 9549`), Shaft Speed, and 6-state
 *      T8 Twin-Engine Propulsion Mode (`Pure EV`, `Twin/ICE`, `Regen`, `EV Ready`, `Idle`, `Park`).
 *   2. QtVictoriaIF.dll (`QVICIFCarStat` + `QVICIFCarSignal` + `QVICIFLocation`):
 *      Live Speed km/h, Top Speed, Auto-Armed 0-100 km/h (0-60 mph) Stopwatch,
 *      2-Axis Longitudinal + Centripetal Cornering G-Meter, Precision GNSS Trip Distance,
 *      Compass Heading, Range DTE, Avg Speed, Fuel, Doors, Tyres, Climate & PowerMode.
 *   3. AppSettingLib.dll (`APS_SharedMemoryCarConfigGetter` + `APS_UserDataSetting`):
 *      Read-only shared-memory access to Fuel Tank Capacity (L), Polestar Level,
 *      Driver Temp Setpoint, APS Fuel Consumption mirrors, and Tyre Pressures.
 *   4. Toggleable Entertainment Audio Focus + 4 KB SHCORE & APS USB Snapshot Dumper.
 */
#include <ihu/ihu.h>
#include "dim_bridge.h"
#include "dim_plane.h"

DimLinkState g_dl = {
    .page              = 0,
    .demo_mode         = 0,
    .media_focus       = 1,
    .dim_hud_overlay   = 0,
    .rpm               = DL_UNSET,
    .torque_nm         = DL_UNSET,
    .power_hp          = DL_UNSET,
    .power_kw_x10      = DL_UNSET,
    .shaft_raw         = DL_UNSET,
    .t8_mode           = DL_T8_PARK,
    .speed_kmh         = DL_UNSET,
    .heading_deg10     = DL_UNSET,
    .z100_state        = DL_Z100_WAIT,
    .range_km          = DL_UNSET,
    .fuel_now_raw      = DL_UNSET,
    .fuel_avg_raw      = DL_UNSET,
    .speed_avg_kmh     = DL_UNSET,
    .tank_liters       = DL_UNSET,
    .polestar_lv       = DL_UNSET,
    .power_mode        = DL_UNSET,
    .climate_raw       = DL_UNSET,
    .driver_temp_raw   = DL_UNSET,
    .aps_tyre_kpa      = DL_UNSET,
    .day_night         = 1,
    .dim_last_item     = -1
};

static wchar_t       g_base[290];
static HANDLE        g_worker = 0;
static HANDLE        g_media_thread = 0;
static volatile long g_quit = 0;
static volatile long g_probe_req = 0;
static volatile long g_media_reask = 1;
static int           g_bmp_flip = 0;

/* =========================================================================
 * Freestanding integer math & ASCII formatting helpers (zero CRT / float)
 * ========================================================================= */
static unsigned long isqrt64(unsigned long long x) {
    if (x == 0) return 0;
    unsigned long long op = x, res = 0, one = 1ULL << 62;
    while (one > op) one >>= 2;
    while (one != 0) {
        if (op >= res + one) {
            op  -= res + one;
            res  = (res >> 1) + one;
        } else {
            res >>= 1;
        }
        one >>= 2;
    }
    return (unsigned long)res;
}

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

static const char *t8_mode_short(long m) {
    switch (m) {
        case DL_T8_IDLE_WARM: return "IDLE";
        case DL_T8_PURE_EV:   return "PURE EV";
        case DL_T8_EV_READY:  return "EV RDY";
        case DL_T8_REGEN:     return "REGEN";
        case DL_T8_TWIN_ICE:  return "TWIN AWD";
        default:              return "PARK";
    }
}

static const wchar_t *t8_mode_wide(long m) {
    switch (m) {
        case DL_T8_IDLE_WARM: return L"IDLE";
        case DL_T8_PURE_EV:   return L"PURE EV";
        case DL_T8_EV_READY:  return L"EV RDY";
        case DL_T8_REGEN:     return L"REGEN";
        case DL_T8_TWIN_ICE:  return L"TWIN AWD";
        default:              return L"PARK";
    }
}

static void update_t8_mode(void) {
    long rpm = g_dl.rpm > DL_UNSET ? g_dl.rpm : 0;
    long trq = g_dl.torque_nm > DL_UNSET ? g_dl.torque_nm : 0;
    long spd = g_dl.speed_kmh > DL_UNSET ? g_dl.speed_kmh : 0;
    long acc = g_dl.accel_mg;

    if (!g_dl.in_drive) {
        g_dl.t8_mode = (rpm >= 400) ? DL_T8_IDLE_WARM : DL_T8_PARK;
    } else if (spd > 3 && (acc < -85 || (rpm >= 400 && trq < -16))) {
        g_dl.t8_mode = DL_T8_REGEN;
    } else if (rpm < 400) {
        g_dl.t8_mode = (spd > 0) ? DL_T8_PURE_EV : DL_T8_EV_READY;
    } else {
        g_dl.t8_mode = DL_T8_TWIN_ICE;
    }
}

/* =========================================================================
 * 1. SHCORE 0xE80AF000 Live 66 Hz Sub-CPU Reader (RPM, Torque, HP, kW, Mode)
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
    ihu_log(L"[dim-link] SHCORE 0xE80AF000 verified & mapped (66 Hz)");
    return 1;
}

static void pmem_close(void) {
    if (g_val_page && g_pmem_drv && g_kioctl) {
        void *pg = g_val_page; DWORD got = 0;
        g_val_page = 0;
        g_kioctl(g_pmem_drv, PMEM_IOCTL_UNMAP, &pg, sizeof pg, 0, 0, &got);
    }
}

static void compute_mech_power(long rpm, long trq_nm) {
    if (rpm > 0 && trq_nm > 0) {
        long kw10 = (long)(((long long)trq_nm * (long long)rpm * 10LL) / 9549LL);
        long hp   = (long)(((long long)trq_nm * (long long)rpm + 3511LL) / 7023LL);
        g_dl.power_kw_x10 = kw10;
        g_dl.power_hp     = hp;
        if (kw10 > g_dl.peak_power_kw_x10) g_dl.peak_power_kw_x10 = kw10;
        if (hp   > g_dl.peak_power_hp)     g_dl.peak_power_hp     = hp;
    } else {
        g_dl.power_kw_x10 = 0;
        g_dl.power_hp     = 0;
    }
}

static int pmem_poll(void) {
    if (!g_val_page || !g_rpmem) return 0;
    BYTE a[SH_MSG_LEN], b[SH_MSG_LEN];
    DWORD g1 = 0, g2 = 0;
    if (!g_rpmem(OWN_PROCESS, (const BYTE *)g_val_page + SH_MSG_OFF, a, SH_MSG_LEN, &g1) || g1 != SH_MSG_LEN) return 0;
    if (!g_rpmem(OWN_PROCESS, (const BYTE *)g_val_page + SH_MSG_OFF, b, SH_MSG_LEN, &g2) || g2 != SH_MSG_LEN) return 0;
    if (memcmp(a, b, SH_MSG_LEN) != 0) return 1; /* Torn read: keep prior live values */
    const BYTE *m = a + 4;
    if (rd_le32(a) != 0x23u || m[0] != 0x30 || m[1] != 0x00 || m[2] != 0x0F) return 1;
    int raw_rpm = rd_le16(m + 5);
    if (raw_rpm > 18000) return 1;
    if (!g_dl.demo_mode) {
        long rpm = raw_rpm / 2;
        long trq = (rd_le16(m + 0x0E) - 2047) * 4;
        g_dl.rpm       = rpm;
        g_dl.torque_nm = trq;
        if (trq > g_dl.peak_torque_nm) g_dl.peak_torque_nm = trq;
        compute_mech_power(rpm, trq);
        g_dl.shaft_raw = rd_le16(m + 0x0C) - 0x4000;
        g_dl.in_drive  = (m[0x13] == 1) ? 1 : 0;
        update_t8_mode();
    }
    return 1;
}

/* =========================================================================
 * 2. Live QtVictoriaIF.dll: CarStat (Speed/Heading/0-100/2-Axis G) +
 *    CarSignal (Range/Doors/Tyres/PowerMode) + Location (GNSS Trip Distance)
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

static void cb_noop(void *self) { (void)self; }

static DWORD g_prev_spd_ms  = 0;
static long  g_prev_spd_kmh = DL_UNSET;
static long  g_prev_hdg_10  = DL_UNSET;
static DWORD g_z100_t0_ms   = 0;

static void carstat_moved(void *self, int x, int y, unsigned both) {
    (void)self; (void)x; (void)y;
    DWORD now = GetTickCount();
    long spd  = (long)(both >> 16);
    long hdg  = (long)(both & 0xFFFFu);
    if (!g_dl.demo_mode && spd >= 0 && spd < 350) {
        if (spd > g_dl.top_speed_kmh) g_dl.top_speed_kmh = spd;

        long long_mg = g_dl.accel_mg;
        long lat_mg  = g_dl.lat_g_mg;

        if (g_prev_spd_kmh > DL_UNSET && now > g_prev_spd_ms) {
            DWORD dt = now - g_prev_spd_ms;
            if (dt >= 60 && dt <= 2500) {
                /* Longitudinal G: 1 km/h/s = 28.32 milli-g */
                long_mg = ((spd - g_prev_spd_kmh) * 28320L) / (long)dt;
                g_dl.accel_mg = long_mg;

                /* Centripetal Lateral Cornering G: v * d(theta)/dt = spd * dhdg10 * 49 / dt */
                if (hdg <= 3600 && g_prev_hdg_10 > DL_UNSET && spd >= 5) {
                    long dh = hdg - g_prev_hdg_10;
                    if (dh > 1800)  dh -= 3600;
                    if (dh < -1800) dh += 3600;
                    lat_mg = (spd * dh * 49L) / (long)dt;
                    if (lat_mg > 1500)  lat_mg = 1500;
                    if (lat_mg < -1500) lat_mg = -1500;
                    g_dl.lat_g_mg = lat_mg;
                } else if (spd < 5) {
                    lat_mg = 0;
                    g_dl.lat_g_mg = 0;
                }
            }
        }

        unsigned long comb_g = isqrt64((unsigned long long)(long_mg * long_mg) +
                                       (unsigned long long)(lat_mg * lat_mg));
        if ((long)comb_g > g_dl.peak_g_mg) g_dl.peak_g_mg = (long)comb_g;

        /* Auto-armed 0-100 km/h (or 0-60 mph = 97 km/h when miles selected) stopwatch */
        long target_kmh = g_dl.range_unit ? 97 : 100;
        if (spd == 0) {
            if (g_dl.z100_state != DL_Z100_DONE) g_dl.z100_ms = 0;
            g_dl.z100_state = DL_Z100_ARMED;
            g_z100_t0_ms    = 0;
        } else if (g_dl.z100_state == DL_Z100_ARMED ||
                   (g_dl.z100_state == DL_Z100_DONE && g_prev_spd_kmh == 0)) {
            g_dl.z100_state = DL_Z100_TIMING;
            g_z100_t0_ms    = (g_prev_spd_ms && (now - g_prev_spd_ms < 1000u)) ? g_prev_spd_ms : now;
            g_dl.z100_ms    = (long)(now - g_z100_t0_ms);
        } else if (g_dl.z100_state == DL_Z100_TIMING) {
            DWORD elapsed = now - g_z100_t0_ms;
            if (elapsed > 35000u) {
                /* Aborted slow roll; wait for next stop */
                g_dl.z100_state = DL_Z100_WAIT;
            } else if (spd >= target_kmh) {
                g_dl.z100_ms    = (long)elapsed;
                g_dl.z100_state = DL_Z100_DONE;
                if (g_dl.best_z100_ms == 0 || (long)elapsed < g_dl.best_z100_ms) {
                    g_dl.best_z100_ms = (long)elapsed;
                }
            } else {
                g_dl.z100_ms = (long)elapsed;
            }
        }

        g_prev_spd_kmh     = spd;
        g_prev_spd_ms      = now;
        g_prev_hdg_10      = (hdg <= 3600) ? hdg : DL_UNSET;
        g_dl.speed_kmh     = spd;
        g_dl.heading_deg10 = (hdg <= 3600) ? hdg : DL_UNSET;
        g_dl.speed_updates++;
        update_t8_mode();
    }
}

static void *const g_carstat_vtbl[8] = {
    (void *)cb_noop, (void *)cb_noop, (void *)cb_noop, (void *)carstat_moved,
    (void *)cb_noop, (void *)cb_noop, (void *)cb_noop, (void *)carstat_moved
};
static struct { void *const *vtbl; } g_carstat_cb = { g_carstat_vtbl };

/* AbstractQVICIFCarSignalCallBack: vtable[3] = notifyPowerModeStatus(int) (0x10030454) */
static void carsig_power_mode(void *self, int pm) {
    (void)self;
    if (!g_dl.demo_mode && pm >= 0 && pm <= 16) {
        g_dl.power_mode = pm;
    }
}
static void *const g_carsig_vtbl[8] = {
    (void *)cb_noop, (void *)cb_noop, (void *)cb_noop, (void *)carsig_power_mode,
    (void *)cb_noop, (void *)cb_noop, (void *)cb_noop, (void *)cb_noop
};
static struct { void *const *vtbl; } g_carsig_cb = { g_carsig_vtbl };

/* QVICIFLocation GNSS callback (milli-arcseconds: 1 mas = 30.87 mm, never logged!) */
static volatile int      g_gps_lon = 0, g_gps_lat = 0;
static volatile unsigned g_gps_seq = 0;
static unsigned          g_gps_seen = 0;
static int               g_gps_has_prev = 0;
static int               g_gps_prev_lon = 0, g_gps_prev_lat = 0;
static unsigned long long g_trip_mm = 0;

static void gps_fix_cb(void *self, int lon_mas, int lat_mas, unsigned a, unsigned b,
                       unsigned c, unsigned d, const void *sats, int n) {
    (void)self; (void)a; (void)b; (void)c; (void)d; (void)sats; (void)n;
    unsigned k = g_gps_seq;
    __atomic_store_n(&g_gps_seq, k + 1u, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_gps_lon, lon_mas, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_gps_lat, lat_mas, __ATOMIC_SEQ_CST);
    __atomic_store_n(&g_gps_seq, k + 2u, __ATOMIC_SEQ_CST);
}

#define GN (void *)cb_noop
static void *const g_loc_vtbl[24] = {
    GN, (void *)gps_fix_cb, GN, GN, GN, GN, GN, GN,
    GN, GN, GN, GN, GN, GN, GN, GN,
    GN, GN, GN, GN, GN, GN, GN, GN
};
#undef GN
static struct { void *const *vtbl; } g_loc_cb = { g_loc_vtbl };

/* cos(lat) in 1/1024 fixed-point for 0, 10, 20, ..., 90 deg */
static int cos1024_from_lat_mas(int lat_mas) {
    static const int tab[10] = { 1024, 1008, 962, 887, 784, 658, 512, 350, 178, 0 };
    if (lat_mas < 0) lat_mas = -lat_mas;
    int deg10 = lat_mas / 360000; /* 0.1 deg (0..900) */
    if (deg10 >= 900) return 0;
    int idx = deg10 / 100;
    int rem = deg10 % 100;
    return tab[idx] + ((tab[idx + 1] - tab[idx]) * rem) / 100;
}

static void gps_integrate_step(void) {
    if (g_dl.demo_mode) return;
    unsigned seq = __atomic_load_n(&g_gps_seq, __ATOMIC_SEQ_CST);
    if ((seq & 1u) || (seq / 2u) == g_gps_seen) return;
    int lon = __atomic_load_n(&g_gps_lon, __ATOMIC_SEQ_CST);
    int lat = __atomic_load_n(&g_gps_lat, __ATOMIC_SEQ_CST);
    if (seq != __atomic_load_n(&g_gps_seq, __ATOMIC_SEQ_CST)) return;
    g_gps_seen = seq / 2u;

    /* Valid Earth bounds in milli-arcseconds (exclude 0,0) */
    if ((lon == 0 && lat == 0) ||
        lon < -648000000 || lon > 648000000 ||
        lat < -324000000 || lat > 324000000) {
        return;
    }
    g_dl.gps_fixes++;

    if (!g_gps_has_prev) {
        g_gps_prev_lon = lon;
        g_gps_prev_lat = lat;
        g_gps_has_prev = 1;
        return;
    }

    long long dlat = (long long)lat - (long long)g_gps_prev_lat;
    long long dlon = (long long)lon - (long long)g_gps_prev_lon;
    long long c1024 = cos1024_from_lat_mas(lat);

    long long north_mm = (dlat * 3087LL) / 100LL;
    long long east_mm  = (((dlon * c1024) / 1024LL) * 3087LL) / 100LL;
    unsigned long step_mm = isqrt64((unsigned long long)(north_mm * north_mm) +
                                    (unsigned long long)(east_mm * east_mm));

    /* Reject stationary GNSS wander (< 5 m when parked) and teleport jumps (> 500 m) */
    int moving = (g_dl.speed_kmh > 1) || (step_mm >= 5000u);
    if (moving && step_mm >= 800u && step_mm <= 500000u) {
        g_trip_mm += step_mm;
        g_dl.trip_dist_m = (long)(g_trip_mm / 1000ULL);
        g_gps_prev_lon = lon;
        g_gps_prev_lat = lat;
    } else if (step_mm > 500000u) {
        g_gps_prev_lon = lon;
        g_gps_prev_lat = lat;
    }
}

static struct {
    int            looked;
    int            stat_active;
    int            sig_cb_active;
    int            loc_active;
    void        *(*stat_inst)(void);
    void         (*stat_init)(void *);
    unsigned char(*stat_add)(void *, const void *);
    unsigned char(*stat_del)(void *, const void *);
    void         (*stat_notify)(void *, int);
    void        *(*sig_inst)(void);
    void         (*sig_init)(void *);
    unsigned char(*sig_add)(void *, const void *);
    unsigned char(*sig_del)(void *, const void *);
    void         (*sig_req_pm)(void *);
    void        *(*sig_info)(void *, void *);
    void        *(*sig_ext)(void *, void *);
    void        *(*loc_inst)(void);
    void         (*loc_init)(void *);
    unsigned char(*loc_on)(void *, const void *);
    unsigned char(*loc_off)(void *);
    unsigned char(*loc_req)(void *, int);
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
    vic.sig_add     = (unsigned char (*)(void *, const void *))GetProcAddressW(m, L"?AddEventCallback@QVICIFCarSignal@@QAA_NPBVAbstractQVICIFCarSignalCallBack@@@Z");
    vic.sig_del     = (unsigned char (*)(void *, const void *))GetProcAddressW(m, L"?DeleteEventCallback@QVICIFCarSignal@@QAA_NPBVAbstractQVICIFCarSignalCallBack@@@Z");
    vic.sig_req_pm  = (void (*)(void *))GetProcAddressW(m, L"?RequestPowerModeStatus@QVICIFCarSignal@@QBAXXZ");
    vic.sig_info    = (void *(*)(void *, void *))GetProcAddressW(m, L"?GetInfo@QVICIFCarSignal@@QBA?AUQVICIF_CarSignal_Info@@XZ");
    vic.sig_ext     = (void *(*)(void *, void *))GetProcAddressW(m, L"?GetInfoExtension@QVICIFCarSignal@@QBA?AUQVICIF_CarSignal_Info_Extension@@XZ");

    vic.loc_inst    = (void *(*)(void))GetProcAddressW(m, L"?GetInstance@QVICIFLocation@@SAPAV1@XZ");
    vic.loc_init    = (void (*)(void *))GetProcAddressW(m, L"?Initialize@QVICIFLocation@@QAAXXZ");
    vic.loc_on      = (unsigned char (*)(void *, const void *))GetProcAddressW(m, L"?SetOnEventCallback@QVICIFLocation@@QAA_NPAVAbstractQVICIFLocationCallback@@@Z");
    vic.loc_off     = (unsigned char (*)(void *))GetProcAddressW(m, L"?SetOffEventCallback@QVICIFLocation@@QAA_NXZ");
    vic.loc_req     = (unsigned char (*)(void *, int))GetProcAddressW(m, L"?RequestGNSSData@QVICIFLocation@@QBA_N_N@Z");

    long status_bits = 0;
    if (vic.sig_inst && vic.sig_init && vic.sig_info && vic.sig_ext) {
        vic.sig_obj = vic.sig_inst();
        if (vic.sig_obj) {
            vic.sig_init(vic.sig_obj);
            status_bits |= 2;
            if (vic.sig_add && vic.sig_req_pm) {
                if (vic.sig_add(vic.sig_obj, &g_carsig_cb) & 0xFFu) {
                    vic.sig_cb_active = 1;
                    vic.sig_req_pm(vic.sig_obj);
                }
            }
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
    if (vic.loc_inst && vic.loc_init && vic.loc_on && vic.loc_off && vic.loc_req) {
        void *lo = vic.loc_inst();
        if (lo) {
            vic.loc_init(lo);
            if ((vic.loc_on(lo, &g_loc_cb) & 0xFFu) && (vic.loc_req(lo, 1) & 0xFFu)) {
                vic.loc_active = 1;
                status_bits |= 4;
            } else {
                vic.loc_req(lo, 0);
                vic.loc_off(lo);
            }
        }
    }
    g_dl.carstat_ok = status_bits;
    ihu_log(L"[dim-link] QtVictoriaIF telemetry bound (mask=%d)", (int)status_bits);
}

static void vicif_poll(void) {
    if (!vic.sig_obj || g_dl.demo_mode) return;
    union { VicCarSigInfo s; unsigned char raw[64]; } inf;
    union { VicCarSigExt  s; unsigned char raw[32]; } ext;
    memset(&inf, 0, sizeof inf);
    memset(&ext, 0, sizeof ext);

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

    /* Car-verified on V90 T8 (`dim_probe.txt`): door[i] == 2 is CLOSED, roof == 0 is CLOSED */
    int open_cnt = 0;
    for (int i = 0; i < 5; ++i) {
        unsigned d = ext.s.door[i] & 0xFu;
        if (d != 0u && d != 2u) open_cnt++;
    }
    if ((ext.s.roof & 0xFu) != 0u && (ext.s.roof & 0xFu) != 2u) open_cnt++;
    g_dl.open_doors_cnt = open_cnt;

    if (ext.s.climate != 0xFFFFu && ext.s.climate != 0u) {
        g_dl.climate_raw = (long)ext.s.climate;
    }
}

static void vicif_stop(void) {
    if (vic.loc_active && vic.loc_inst && vic.loc_req && vic.loc_off) {
        void *lo = vic.loc_inst();
        if (lo) { vic.loc_req(lo, 0); vic.loc_off(lo); }
        vic.loc_active = 0;
    }
    if (vic.sig_cb_active && vic.sig_obj && vic.sig_del) {
        vic.sig_del(vic.sig_obj, &g_carsig_cb);
        vic.sig_cb_active = 0;
    }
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
 * 3. Read-Only AppSettingLib.dll (APS Shared Memory) Telemetry & CarConfig
 *    Verified against IHU 3.2 AppSettingLib.dll (0x41F715D0 & 0x41F78120)
 * ========================================================================= */
static unsigned int g_aps_car_obj[128] __attribute__((aligned(8)));
static unsigned int g_aps_usr_obj[128] __attribute__((aligned(8)));

static struct {
    int            looked;
    int            car_built;
    int            usr_built;
    void        *(*car_ctor)(void *);
    void         (*car_dtor)(void *);
    unsigned char(*get_tank)(void *);
    unsigned char(*get_pstar)(void *);
    void        *(*usr_ctor)(void *);
    void         (*usr_dtor)(void *);
    short        (*get_temp_drv)(void *);
    int          (*get_fuel_cur)(void *);
    int          (*get_fuel_avg)(void *);
    unsigned char(*get_tyre_p)(void *, unsigned char);
    unsigned char ty_raw[4];
} aps;

static void aps_init(void) {
    if (aps.looked || !g_dl.real_wince) return;
    aps.looked = 1;
    HANDLE m = LoadLibraryW(L"AppSettingLib.dll");
    if (!m) return;

    aps.car_ctor     = (void *(*)(void *))GetProcAddressW(m, L"??0APS_SharedMemoryCarConfigGetter@@QAA@XZ");
    aps.car_dtor     = (void (*)(void *))GetProcAddressW(m, L"??1APS_SharedMemoryCarConfigGetter@@UAA@XZ");
    aps.get_tank     = (unsigned char (*)(void *))GetProcAddressW(m, L"?GetFuelTankVolume@APS_SharedMemoryCarConfigGetter@@QAAEXZ");
    aps.get_pstar    = (unsigned char (*)(void *))GetProcAddressW(m, L"?GetPolestarLevel@APS_SharedMemoryCarConfigGetter@@QAAEXZ");

    aps.usr_ctor     = (void *(*)(void *))GetProcAddressW(m, L"??0APS_UserDataSetting@@QAA@XZ");
    aps.usr_dtor     = (void (*)(void *))GetProcAddressW(m, L"??1APS_UserDataSetting@@UAA@XZ");
    aps.get_temp_drv = (short (*)(void *))GetProcAddressW(m, L"?GetTempDriver@APS_UserDataSetting@@QAAFXZ");
    aps.get_fuel_cur = (int (*)(void *))GetProcAddressW(m, L"?GetCurrentFuelConsumption@APS_UserDataSetting@@QAAHXZ");
    aps.get_fuel_avg = (int (*)(void *))GetProcAddressW(m, L"?GetAvgFuelConsumption@APS_UserDataSetting@@QAAHXZ");
    aps.get_tyre_p   = (unsigned char (*)(void *, unsigned char))GetProcAddressW(m, L"?GetTirePressure@APS_UserDataSetting@@QAAEE@Z");

    if (aps.car_ctor && aps.car_dtor && aps.get_tank) {
        memset(g_aps_car_obj, 0, sizeof g_aps_car_obj);
        aps.car_ctor(g_aps_car_obj);
        aps.car_built = 1;
        unsigned char tv = aps.get_tank(g_aps_car_obj);
        if (tv > 0 && tv < 200) g_dl.tank_liters = (long)tv;
        if (aps.get_pstar) g_dl.polestar_lv = (long)aps.get_pstar(g_aps_car_obj);
    }

    if (aps.usr_ctor && aps.usr_dtor) {
        memset(g_aps_usr_obj, 0, sizeof g_aps_usr_obj);
        aps.usr_ctor(g_aps_usr_obj);
        aps.usr_built = 1;
    }

    if (aps.car_built || aps.usr_built) {
        g_dl.aps_ok = 1;
        ihu_log(L"[dim-link] AppSettingLib APS shared memory bound (tank=%d L)",
                (int)g_dl.tank_liters);
    }
}

static void aps_poll(void) {
    if (!aps.usr_built || g_dl.demo_mode) return;
    if (aps.get_temp_drv) {
        short td = aps.get_temp_drv(g_aps_usr_obj);
        if (td > 0 && td < 1000) g_dl.driver_temp_raw = (long)td;
    }
    if (aps.get_fuel_cur) {
        int fc = aps.get_fuel_cur(g_aps_usr_obj);
        if (fc > 0 && fc < 60000 && g_dl.fuel_now_raw <= 0) g_dl.fuel_now_raw = fc;
    }
    if (aps.get_fuel_avg) {
        int fa = aps.get_fuel_avg(g_aps_usr_obj);
        if (fa > 0 && fa < 60000 && g_dl.fuel_avg_raw <= 0) g_dl.fuel_avg_raw = fa;
    }
    if (aps.get_tyre_p) {
        int valid_sum = 0, valid_n = 0;
        for (unsigned char w = 0; w < 4; ++w) {
            unsigned char p = aps.get_tyre_p(g_aps_usr_obj, w);
            aps.ty_raw[w] = p;
            if (p > 20u && p <= 0xFCu) {
                /* AE86-AE89: 2.5 kPa per count */
                valid_sum += ((int)p * 5) / 2;
                valid_n++;
            }
        }
        if (valid_n > 0) g_dl.aps_tyre_kpa = valid_sum / valid_n;
    }
}

static void aps_stop(void) {
    if (aps.usr_built && aps.usr_dtor) {
        aps.usr_dtor(g_aps_usr_obj);
        aps.usr_built = 0;
    }
    if (aps.car_built && aps.car_dtor) {
        aps.car_dtor(g_aps_car_obj);
        aps.car_built = 0;
    }
}

/* =========================================================================
 * 4. Entertainment Audio Focus + Silent 48 kHz PCM Keepalive (Media Source)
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
        aud.req_ent(aud.res);
        aud.last_ask_ms = now | 1u;
    }
}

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
 * 5. 1-Tap SHCORE 4 KB Page + QtVictoriaIF + APS Snapshot -> USB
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
        "=== VOLVO SPA IHU 3.2 + 12.3\" DIM TELEMETRY, APS & SHCORE SNAPSHOT v0.2.3 ===\r\n");
    p = buf_puts(report, sizeof report, p, "Snapshot #: ");
    p = buf_puti(report, sizeof report, p, (long)g_dl.probe_snap_cnt);
    p = buf_puts(report, sizeof report, p, "   TickMs: ");
    p = buf_puti(report, sizeof report, p, (long)GetTickCount());
    p = buf_puts(report, sizeof report, p, "\r\nSHCORE 0xE80AF000: ");
    p = buf_puts(report, sizeof report, p, g_dl.shcore_ok == 1 ? "LIVE\r\n" : "UNMAPPED/BENCH\r\n");
    p = buf_puts(report, sizeof report, p, "QtVictoriaIF Mask: ");
    p = buf_puti(report, sizeof report, p, g_dl.carstat_ok);
    p = buf_puts(report, sizeof report, p, "   APS Bound: ");
    p = buf_puti(report, sizeof report, p, g_dl.aps_ok);
    p = buf_puts(report, sizeof report, p, "   MediaFocusOwned: ");
    p = buf_puti(report, sizeof report, p, g_dl.media_owned);
    p = buf_puts(report, sizeof report, p, "   QIVIBuiltInDIM: ");
    p = buf_puts(report, sizeof report, p, g_dl.dim_connected ? "BOUND\r\n\r\n" : "NOT_BOUND\r\n\r\n");

    p = buf_puts(report, sizeof report, p, "[1] Live Decoded Signals:\r\n  RPM=");
    p = buf_puti(report, sizeof report, p, g_dl.rpm);
    p = buf_puts(report, sizeof report, p, "  TorqueNm=");
    p = buf_puti(report, sizeof report, p, g_dl.torque_nm);
    p = buf_puts(report, sizeof report, p, "  PowerHP=");
    p = buf_puti(report, sizeof report, p, g_dl.power_hp);
    p = buf_puts(report, sizeof report, p, "  PowerKwX10=");
    p = buf_puti(report, sizeof report, p, g_dl.power_kw_x10);
    p = buf_puts(report, sizeof report, p, "  T8Mode=");
    p = buf_puts(report, sizeof report, p, t8_mode_short(g_dl.t8_mode));
    p = buf_puts(report, sizeof report, p, "\r\n  SpeedKmh=");
    p = buf_puti(report, sizeof report, p, g_dl.speed_kmh);
    p = buf_puts(report, sizeof report, p, "  TopSpeed=");
    p = buf_puti(report, sizeof report, p, g_dl.top_speed_kmh);
    p = buf_puts(report, sizeof report, p, "  Best0_100ms=");
    p = buf_puti(report, sizeof report, p, g_dl.best_z100_ms);
    p = buf_puts(report, sizeof report, p, "  LongGmG=");
    p = buf_puti(report, sizeof report, p, g_dl.accel_mg);
    p = buf_puts(report, sizeof report, p, "  LatGmG=");
    p = buf_puti(report, sizeof report, p, g_dl.lat_g_mg);
    p = buf_puts(report, sizeof report, p, "  TripMeters=");
    p = buf_puti(report, sizeof report, p, g_dl.trip_dist_m);
    p = buf_puts(report, sizeof report, p, "  GPSFixes=");
    p = buf_puti(report, sizeof report, p, g_dl.gps_fixes);
    p = buf_puts(report, sizeof report, p, "\r\n  RangeDTE=");
    p = buf_puti(report, sizeof report, p, g_dl.range_km);
    p = buf_puts(report, sizeof report, p, "  TankLiters=");
    p = buf_puti(report, sizeof report, p, g_dl.tank_liters);
    p = buf_puts(report, sizeof report, p, "  PolestarLv=");
    p = buf_puti(report, sizeof report, p, g_dl.polestar_lv);
    p = buf_puts(report, sizeof report, p, "  PowerMode=");
    p = buf_puti(report, sizeof report, p, g_dl.power_mode);
    p = buf_puts(report, sizeof report, p, "  ClimateRaw=");
    p = buf_puti(report, sizeof report, p, g_dl.climate_raw);
    p = buf_puts(report, sizeof report, p, "  DriverTempAPS=");
    p = buf_puti(report, sizeof report, p, g_dl.driver_temp_raw);
    p = buf_puts(report, sizeof report, p, "\r\n  DoorsMask=0x");
    p = buf_puthex(report, sizeof report, p, (unsigned)g_dl.doors_mask, 6);
    p = buf_puts(report, sizeof report, p, "  OpenDoors=");
    p = buf_puti(report, sizeof report, p, g_dl.open_doors_cnt);
    p = buf_puts(report, sizeof report, p, "  APSTyreRaw=");
    for (int i = 0; i < 4; ++i) {
        p = buf_puthex(report, sizeof report, p, aps.ty_raw[i], 2);
        p = buf_puts(report, sizeof report, p, " ");
    }
    p = buf_puts(report, sizeof report, p, "\r\n\r\n");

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

    p = buf_puts(report, sizeof report, p, "[3] SHCORE 0xE80AF000..0xE80AFFFF Non-Zero Mailboxes:\r\n");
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
    g_dl.power_hp       = DL_UNSET;
    g_dl.power_kw_x10   = DL_UNSET;
    g_dl.shaft_raw      = DL_UNSET;
    g_dl.t8_mode        = DL_T8_PARK;
    g_dl.speed_kmh      = DL_UNSET;
    g_dl.heading_deg10  = DL_UNSET;
    g_dl.accel_mg       = 0;
    g_dl.lat_g_mg       = 0;
    g_dl.range_km       = DL_UNSET;
    g_dl.fuel_now_raw   = DL_UNSET;
    g_dl.fuel_avg_raw   = DL_UNSET;
    g_dl.speed_avg_kmh  = DL_UNSET;
    g_dl.climate_raw    = DL_UNSET;
}

static void demo_step(DWORD now) {
    int speed = tri_wave(now, 16000, 0, 132);
    int ev_ph = ((now / 16000) % 2) == 1 && speed < 55;
    int rpm   = ev_ph ? 0 : tri_wave(now, 8000, 900, 5600);
    int trq   = ev_ph ? 0 : (45 + ((rpm - 900) * 335) / 4700);

    g_dl.rpm            = rpm;
    g_dl.torque_nm      = trq;
    if (trq > g_dl.peak_torque_nm) g_dl.peak_torque_nm = trq;
    compute_mech_power(rpm, trq);
    g_dl.shaft_raw      = speed * 28;
    g_dl.in_drive       = (speed > 0) ? 1 : 0;
    g_dl.speed_kmh      = speed;
    if (speed > g_dl.top_speed_kmh) g_dl.top_speed_kmh = speed;
    g_dl.heading_deg10  = (now / 25) % 3600;
    g_dl.accel_mg       = tri_wave(now, 6000, -290, 420);
    g_dl.lat_g_mg       = tri_wave(now + 1500, 7000, -360, 360);
    unsigned long cg    = isqrt64((unsigned long long)(g_dl.accel_mg * g_dl.accel_mg) +
                                  (unsigned long long)(g_dl.lat_g_mg * g_dl.lat_g_mg));
    if ((long)cg > g_dl.peak_g_mg) g_dl.peak_g_mg = (long)cg;
    g_dl.z100_state     = DL_Z100_DONE;
    g_dl.z100_ms        = 5180;
    g_dl.best_z100_ms   = 5180;
    g_dl.trip_dist_m    = 12450 + (long)((now / 80) % 5000);
    g_dl.range_km       = 510;
    g_dl.fuel_now_raw   = ev_ph ? 0 : (54 + (rpm / 110));
    g_dl.fuel_avg_raw   = 62;
    g_dl.speed_avg_kmh  = 49;
    g_dl.tank_liters    = 70;
    g_dl.climate_raw    = 215;
    g_dl.driver_temp_raw= 210;
    g_dl.open_doors_cnt = 0;
    update_t8_mode();
}

static DWORD bridge_worker(void *arg) {
    (void)arg;
    g_dl.shcore_ok = pmem_init() ? 1 : 2;

    while (!g_quit) {
        DWORD now = GetTickCount();

        if (g_probe_req) {
            g_probe_req = 0;
            run_dim_probe_now();
        }

        if (g_dl.real_wince && !g_dl.demo_mode) {
            pmem_poll();
        } else {
            demo_step(now);
        }

        Sleep(15); /* ~66 Hz SHCORE polling */
    }

    pmem_close();
    return 0;
}

static DWORD g_last_gui_vic_ms = 0;

void dim_bridge_gui_tick(void) {
    if (!g_dl.real_wince) return;
    DWORD now = GetTickCount();
    vicif_init();
    aps_init();
    gps_integrate_step();
    if (!g_dl.demo_mode && (g_last_gui_vic_ms == 0 || now - g_last_gui_vic_ms >= 240u)) {
        g_last_gui_vic_ms = now | 1u;
        vicif_poll();
        aps_poll();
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
        case 'J': return ("\x07\x02\x02\x02\x12\x12\x0C")[row];
        case 'K': return ("\x11\x12\x14\x18\x14\x12\x11")[row];
        case 'L': return ("\x10\x10\x10\x10\x10\x10\x1F")[row];
        case 'M': return ("\x11\x1B\x15\x15\x11\x11\x11")[row];
        case 'N': return ("\x11\x19\x15\x13\x11\x11\x11")[row];
        case 'O': return ("\x0E\x11\x11\x11\x11\x11\x0E")[row];
        case 'P': return ("\x1E\x11\x11\x1E\x10\x10\x10")[row];
        case 'Q': return ("\x0E\x11\x11\x11\x15\x12\x0D")[row];
        case 'R': return ("\x1E\x11\x11\x1E\x14\x12\x11")[row];
        case 'S': return ("\x0F\x10\x10\x0E\x01\x01\x1E")[row];
        case 'T': return ("\x1F\x04\x04\x04\x04\x04\x04")[row];
        case 'U': return ("\x11\x11\x11\x11\x11\x11\x0E")[row];
        case 'V': return ("\x11\x11\x11\x11\x11\x0A\x04")[row];
        case 'W': return ("\x11\x11\x11\x15\x15\x1B\x11")[row];
        case 'X': return ("\x11\x11\x0A\x04\x0A\x11\x11")[row];
        case 'Y': return ("\x11\x11\x0A\x04\x04\x04\x04")[row];
        case 'Z': return ("\x1F\x01\x02\x04\x08\x10\x1F")[row];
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
    const char *hdr = "POWER HP";
    unsigned col1 = 0xF5B324u, col2 = 0x34D0EBu;

    if (g_dl.page == DL_PAGE_POWERTRAIN) {
        hdr = "POWER HP";
        if (g_dl.power_hp > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.power_hp);
            buf_puts(num, sizeof num, p, "HP");
            pct1 = ((int)g_dl.power_hp * 100) / 320;
        } else buf_puts(num, sizeof num, 0, "--");
        pct2 = g_dl.rpm > DL_UNSET ? ((int)g_dl.rpm * 100) / 6500 : 8;
    } else if (g_dl.page == DL_PAGE_PERFORMANCE) {
        hdr = "SPEED KMH";
        if (g_dl.speed_kmh > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.speed_kmh);
            pct1 = ((int)g_dl.speed_kmh * 100) / 180;
        } else buf_puts(num, sizeof num, 0, "--");
        pct2 = ((int)g_dl.peak_g_mg * 100) / 1000;
    } else if (g_dl.page == DL_PAGE_HYBRID_TRIP) {
        hdr = t8_mode_short(g_dl.t8_mode);
        if (g_dl.range_km > DL_UNSET) {
            p = buf_puti(num, sizeof num, 0, g_dl.range_km);
            buf_puts(num, sizeof num, p, g_dl.range_unit ? "MI" : "KM");
            pct1 = ((int)g_dl.range_km * 100) / 700;
        } else buf_puts(num, sizeof num, 0, "--");
        pct2 = ((int)(g_dl.trip_dist_m % 100000L) * 100) / 100000;
    } else {
        hdr = "CABIN LUX";
        buf_puts(num, sizeof num, 0, g_dl.open_doors_cnt == 0 ? "OK" : "OPEN");
        pct1 = ((int)g_dl.illum_level * 100) / 15;
        pct2 = g_dl.open_doors_cnt == 0 ? 100 : 30;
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
    int hp  = g_dl.power_hp > DL_UNSET ? (int)g_dl.power_hp : 0;
    int kw  = g_dl.power_kw_x10 > DL_UNSET ? (int)(g_dl.power_kw_x10 / 10) : 0;

    switch (idx) {
        case DL_ITEM_HERO_A:
            if (pg == DL_PAGE_POWERTRAIN) {
                if (g_dl.power_hp > DL_UNSET)
                    wsprintfW(out, L"Power %d HP (%d kW)  |  %d RPM", hp, kw, rpm);
                else
                    wsprintfW(out, L"Power -- HP  |  -- RPM");
            } else if (pg == DL_PAGE_PERFORMANCE) {
                if (g_dl.speed_kmh > DL_UNSET)
                    wsprintfW(out, L"Speed %d km/h  (Top %d km/h)", (int)g_dl.speed_kmh, (int)g_dl.top_speed_kmh);
                else
                    wsprintfW(out, L"Speed -- km/h");
            } else if (pg == DL_PAGE_HYBRID_TRIP) {
                wsprintfW(out, L"Mode %s  |  DTE %d %s",
                          t8_mode_wide(g_dl.t8_mode),
                          g_dl.range_km > DL_UNSET ? (int)g_dl.range_km : 0,
                          g_dl.range_unit ? L"mi" : L"km");
            } else {
                wsprintfW(out, L"Doors: %s  |  Illum %d/15",
                          g_dl.open_doors_cnt == 0 ? L"ALL SHUT" : L"OPEN",
                          (int)g_dl.illum_level);
            }
            break;

        case DL_ITEM_HERO_B:
            if (pg == DL_PAGE_POWERTRAIN) {
                if (g_dl.torque_nm > DL_UNSET)
                    wsprintfW(out, L"Torque %d Nm  (Peak %d HP / %d Nm)",
                              trq, (int)g_dl.peak_power_hp, (int)g_dl.peak_torque_nm);
                else
                    wsprintfW(out, L"Torque -- Nm");
            } else if (pg == DL_PAGE_PERFORMANCE) {
                if (g_dl.best_z100_ms > 0)
                    wsprintfW(out, L"0-100 Best %d.%02d s  |  PkG 0.%02d G",
                              (int)(g_dl.best_z100_ms / 1000), (int)((g_dl.best_z100_ms % 1000) / 10),
                              (int)((g_dl.peak_g_mg / 10) % 100));
                else
                    wsprintfW(out, L"0-100 %s  |  Long %d mg",
                              g_dl.z100_state == DL_Z100_ARMED ? L"ARMED" : L"READY",
                              (int)g_dl.accel_mg);
            } else if (pg == DL_PAGE_HYBRID_TRIP) {
                wsprintfW(out, L"Trip %d.%02d km  |  Avg %d km/h",
                          (int)(g_dl.trip_dist_m / 1000), (int)((g_dl.trip_dist_m % 1000) / 10),
                          g_dl.speed_avg_kmh > DL_UNSET ? (int)g_dl.speed_avg_kmh : 0);
            } else {
                wsprintfW(out, L"Tank %d L  |  Clim %d",
                          g_dl.tank_liters > DL_UNSET ? (int)g_dl.tank_liters : 0,
                          g_dl.climate_raw > DL_UNSET ? (int)g_dl.climate_raw : 0);
            }
            break;

        case DL_ITEM_HERO_C:
            wsprintfW(out, L"T8: %s  |  Shaft %d",
                      t8_mode_wide(g_dl.t8_mode),
                      g_dl.shaft_raw > DL_UNSET ? (int)g_dl.shaft_raw : 0);
            break;

        case DL_ITEM_NEXT_PAGE:
            wsprintfW(out, L"[Page %d/4] Next Gauge View >>", (int)(pg + 1));
            break;

        case DL_ITEM_RESET_PEAKS:
            wsprintfW(out, L"[Reset] Clear Peaks, Trip & 0-100");
            break;

        case DL_ITEM_TOGGLE_HUD:
            wsprintfW(out, L"[Center HUD] %s", g_dl.dim_hud_overlay ? L"ON -> Turn OFF" : L"OFF -> Turn ON");
            break;

        case DL_ITEM_DROP_MARKER:
            wsprintfW(out, L"[Snapshot] Log CSV (#%d)", (int)g_dl.marker_cnt);
            break;

        default:
            wsprintfW(out, L"[USB Dump] Save SHCORE+APS #%d", (int)(g_dl.probe_snap_cnt + 1));
            break;
    }
}

int dim_bridge_build_sound_area(wchar_t *line0, wchar_t *line1, wchar_t *line2,
                                wchar_t *line3, wchar_t *bmp_path) {
    dim_bridge_format_menu_row(DL_ITEM_HERO_A, line0, 64);
    dim_bridge_format_menu_row(DL_ITEM_HERO_B, line1, 64);
    dim_bridge_format_menu_row(DL_ITEM_HERO_C, line2, 64);
    wsprintfW(line3, L"DIM Link v0.2.3 P%d/4  |  %s",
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

void dim_bridge_reset_peaks(void) {
    g_dl.peak_torque_nm    = 0;
    g_dl.peak_power_hp     = 0;
    g_dl.peak_power_kw_x10 = 0;
    g_dl.top_speed_kmh     = (g_dl.speed_kmh > 0) ? g_dl.speed_kmh : 0;
    g_dl.peak_g_mg         = 0;
    g_dl.z100_ms           = 0;
    g_dl.best_z100_ms      = 0;
    g_dl.z100_state        = (g_dl.speed_kmh == 0) ? DL_Z100_ARMED : DL_Z100_WAIT;
    g_trip_mm              = 0;
    g_dl.trip_dist_m       = 0;
    ihu_log(L"[dim-link] session peaks, trip & 0-100 reset");
}

void dim_bridge_toggle_demo(void) {
    if (g_dl.demo_mode) {
        g_dl.demo_mode = 0;
        if (g_dl.real_wince) {
            clear_to_unset();
            dim_bridge_reset_peaks();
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
    char line[420];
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
    p = buf_puts(line, sizeof line, p, ",hp=");
    p = buf_puti(line, sizeof line, p, g_dl.power_hp);
    p = buf_puts(line, sizeof line, p, ",kw10=");
    p = buf_puti(line, sizeof line, p, g_dl.power_kw_x10);
    p = buf_puts(line, sizeof line, p, ",mode=");
    p = buf_puts(line, sizeof line, p, t8_mode_short(g_dl.t8_mode));
    p = buf_puts(line, sizeof line, p, ",spdKmh=");
    p = buf_puti(line, sizeof line, p, g_dl.speed_kmh);
    p = buf_puts(line, sizeof line, p, ",z100ms=");
    p = buf_puti(line, sizeof line, p, g_dl.best_z100_ms);
    p = buf_puts(line, sizeof line, p, ",longMg=");
    p = buf_puti(line, sizeof line, p, g_dl.accel_mg);
    p = buf_puts(line, sizeof line, p, ",latMg=");
    p = buf_puti(line, sizeof line, p, g_dl.lat_g_mg);
    p = buf_puts(line, sizeof line, p, ",tripM=");
    p = buf_puti(line, sizeof line, p, g_dl.trip_dist_m);
    p = buf_puts(line, sizeof line, p, ",rangeKm=");
    p = buf_puti(line, sizeof line, p, g_dl.range_km);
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
        case DL_ITEM_RESET_PEAKS:
            dim_bridge_reset_peaks();
            break;
        case DL_ITEM_TOGGLE_HUD:
            dim_bridge_toggle_hud();
            break;
        case DL_ITEM_DROP_MARKER:
            dim_bridge_drop_marker("DIM_WHEEL");
            break;
        default:
            dim_bridge_trigger_probe();
            break;
    }
}

void dim_bridge_on_wheel_key(int key_code) {
    g_dl.wheel_key_cnt++;
    ihu_log(L"[dim-link] steering wheel media key 0x%x", (unsigned)key_code);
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
    aps_stop();
}
