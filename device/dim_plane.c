/* SPDX-License-Identifier: GPL-3.0-or-later
 * DIM Link — Tear-Free RAM-Buffered 12.3" DIM Center-Cluster Multi-Gauge HUD
 *
 * DTD1: dual-register presentation & plane.own recovery adapted from SensusCarPlay
 * (klusekP, GPL-3.0-or-later) after SensusAndroidAutoPlus (aaayd, GPL-3.0):
 *   1. Points BOTH DTD1 registers (0x1B6 & 0x1B7) to the newly completed buffer
 *      `dtd_set_both(g_our_phys[idx], g_our_phys[idx])` so DTD1 never scans out
 *      the backbuffer while it is being redrawn!
 *   2. Renders all primitives in a fast cached RAM backbuffer (`g_ram_fb`) and
 *      copies only the visible lines y = 34..414 (`TOP_LINE..TOP_LINE+VIS_LINES`)
 *      in aligned scanline bursts into uncached NUGMAccess video memory.
 *   3. Runs at CeSetThreadPriority(245) with a 20 ms rest guard before reusing the
 *      previous buffer, re-asserting our buffer addresses and plane visibility
 *      (`REG_ORDER` 0x27D `(ord & 0xF0) == 0x20`) whenever Navi.exe touches them.
 */
#include <ihu/ihu.h>
#include "dim_plane.h"
#include "dim_bridge.h"

#define DIM_W      640u
#define DIM_H      480u
#define TOP_LINE   34u
#define VIS_LINES  380u
#define DIM_BYTES  (DIM_W * DIM_H * 4u)
#define REG_FIRST  0x1B6u
#define REG_SECOND 0x1B7u
#define REG_ORDER  0x27Du
#define ORD_MASK   0xF0u
#define ORD_OURS   0x20u
#define IOCTL_RD   0x8000000Cu
#define IOCTL_WR   0x80000008u
#define IOCTL_VER  0x12090003u
#define REST_MS    22u

typedef struct { int w, h, zero; unsigned shown, back, more[11]; } GfxSurface;
typedef struct { void *base, *first; unsigned firstProt, size, state, prot, type; } MemInfo;
typedef struct { unsigned body[256]; } GfxObj;

static struct {
    void     (*surf_ctor)(void *);
    void     (*surf_dtor)(void *);
    int      (*surf_open)(void *, int, int);
    void     (*surf_show)(void *, int);
    int      (*surf_w)(void *);
    int      (*surf_h)(void *);
    unsigned (*surf_front)(void *);
    unsigned (*surf_back)(void *);
    void    *(*pix_create)(int, int, GfxSurface *);
    int      (*pix_delete)(void *);
    void     (*ugm_ctor)(void *);
    void     (*ugm_dtor)(void *);
    int      (*ugm_open)(void *, unsigned, unsigned, unsigned *);
    int      (*ugm_close)(void *);
    DWORD    (*vquery)(const void *, MemInfo *, DWORD);
    BOOL     (*devioctl)(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *);
} gf;

static wchar_t       g_data_dir[300];
static HANDLE        g_dtd = 0;
static HANDLE        g_thread = 0;
static volatile long g_quit = 0;
static volatile int  g_ours = 0;
static volatile int  g_changing = 0;
static unsigned      g_car_phys[2] = {0, 0};
static unsigned      g_our_phys[2] = {0, 0};
static void         *g_pix[2] = {0, 0};
static unsigned     *g_vmem[2] = {0, 0};
static GfxObj        g_ugm[2];
static int           g_ugm_built[2] = {0, 0};
static int           g_ugm_open[2] = {0, 0};
static int           g_cleared_margins[2] = {0, 0};
static int           g_next_buf = 0;
static DWORD         g_last_flip_ms = 0;

/* Cached RAM backbuffer so we NEVER draw pixel-by-pixel into uncached video RAM */
static unsigned g_ram_fb[DIM_W * DIM_H] __attribute__((aligned(64)));

static void note_path(wchar_t *out, const wchar_t *fn) {
    wsprintfW(out, L"%sdata\\%s", g_data_dir, fn);
}

static int write_own_note(const void *buf, DWORD n) {
    wchar_t p[340]; DWORD put = 0;
    note_path(p, L"plane.own");
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | 0x80000000u, 0);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BOOL ok = WriteFile(h, buf, n, &put, 0) && put == n;
    FlushFileBuffers(h);
    CloseHandle(h);
    return ok != 0;
}

static void delete_own_note(void) {
    wchar_t p[340];
    note_path(p, L"plane.own");
    DeleteFileW(p);
}

static int dtd_get(unsigned reg, unsigned *val) {
    DWORD got = 0;
    return gf.devioctl(g_dtd, IOCTL_RD, &reg, 4, val, 4, &got, 0) && got == 4;
}

static int dtd_set_both(unsigned a, unsigned b) {
    unsigned req[7] = { 2u, REG_FIRST, a, ~0u, REG_SECOND, b, ~0u }, resp[4];
    DWORD got = 0;
    return gf.devioctl(g_dtd, IOCTL_WR, req, sizeof req, resp, sizeof resp, &got, 0) != 0;
}

static int is_our_addr(unsigned a) {
    return a && (a == g_our_phys[0] || a == g_our_phys[1]);
}

static LONG crash_restore(void **info) {
    (void)info;
    for (int i = 0; i < 30 && g_changing; ++i) Sleep(2);
    if (g_ours && g_dtd && g_car_phys[0] && g_car_phys[1]) {
        unsigned a = 0, b = 0;
        int ok = dtd_get(REG_FIRST, &a) && dtd_get(REG_SECOND, &b);
        if (!ok || is_our_addr(a) || is_our_addr(b)) {
            dtd_set_both(g_car_phys[0], g_car_phys[1]);
        }
    }
    return 0;
}

static int resolve_gfx(void) {
    static int resolved = 0;
    if (resolved) return resolved > 0;
    resolved = -1;
    if (!g_dl.real_wince) return 0;
    HANDLE g = LoadLibraryW(L"GraphicsLib.dll");
    HANDLE c = LoadLibraryW(L"coredll.dll");
    if (!g || !c) return 0;

    gf.surf_ctor  = (void (*)(void *))GetProcAddressW(g, L"??0NPrimarySurface@@QAA@XZ");
    gf.surf_dtor  = (void (*)(void *))GetProcAddressW(g, L"??1NPrimarySurface@@UAA@XZ");
    gf.surf_open  = (int (*)(void *, int, int))GetProcAddressW(g, L"?Open@NPrimarySurface@@QAAHHH@Z");
    gf.surf_show  = (void (*)(void *, int))GetProcAddressW(g, L"?Show@NPrimarySurface@@QAAXH@Z");
    gf.surf_w     = (int (*)(void *))GetProcAddressW(g, L"?GetWidth@NSurface@@QAAHXZ");
    gf.surf_h     = (int (*)(void *))GetProcAddressW(g, L"?GetHeight@NSurface@@QAAHXZ");
    gf.surf_front = (unsigned (*)(void *))GetProcAddressW(g, L"?GetCurrentDisplayingAddress@NSurface@@QAAKXZ");
    gf.surf_back  = (unsigned (*)(void *))GetProcAddressW(g, L"?GetCurrent3DRenderAddress@NSurface@@QAAKXZ");
    gf.pix_create = (void *(*)(int, int, GfxSurface *))GetProcAddressW(g, L"NGFX_CreatePixmapSurface");
    gf.pix_delete = (int (*)(void *))GetProcAddressW(g, L"NGFX_DeletePixmapSurface");
    gf.ugm_ctor   = (void (*)(void *))GetProcAddressW(g, L"??0NUGMAccess@@QAA@XZ");
    gf.ugm_dtor   = (void (*)(void *))GetProcAddressW(g, L"??1NUGMAccess@@UAA@XZ");
    gf.ugm_open   = (int (*)(void *, unsigned, unsigned, unsigned *))GetProcAddressW(g, L"?Open@NUGMAccess@@QAAHKKPAK@Z");
    gf.ugm_close  = (int (*)(void *))GetProcAddressW(g, L"?Close@NUGMAccess@@QAAHXZ");
    gf.vquery     = (DWORD (*)(const void *, MemInfo *, DWORD))GetProcAddressW(c, L"VirtualQuery");
    gf.devioctl   = (BOOL (*)(HANDLE, DWORD, void *, DWORD, void *, DWORD, DWORD *, void *))GetProcAddressW(c, L"DeviceIoControl");

    if (!gf.surf_ctor || !gf.surf_dtor || !gf.surf_open || !gf.surf_show || !gf.surf_w || !gf.surf_h ||
        !gf.surf_front || !gf.surf_back || !gf.pix_create || !gf.pix_delete || !gf.ugm_ctor ||
        !gf.ugm_dtor || !gf.ugm_open || !gf.ugm_close || !gf.vquery || !gf.devioctl) {
        return 0;
    }
    resolved = 1;
    return 1;
}

static int query_car_buffers(unsigned *out_a, unsigned *out_b, int force_show) {
    static GfxObj s __attribute__((aligned(64)));
    memset(&s, 0, sizeof s);
    gf.surf_ctor(s.body);
    int ok = gf.surf_open(s.body, 1, 0) == 1 && s.body[2] == 2 &&
             gf.surf_w(s.body) == (int)DIM_W && gf.surf_h(s.body) == (int)DIM_H;
    if (ok) {
        *out_a = s.body[8];
        *out_b = s.body[9];
        if (force_show) gf.surf_show(s.body, -1);
    }
    gf.surf_dtor(s.body);
    return ok && *out_a && *out_b;
}

static void plane_release(void) {
    if (g_ours && g_dtd) {
        unsigned cur_a = 0, cur_b = 0;
        if (dtd_get(REG_FIRST, &cur_a) && dtd_get(REG_SECOND, &cur_b)) {
            if (is_our_addr(cur_a) || is_our_addr(cur_b)) {
                unsigned ca = 0, cb = 0;
                if (query_car_buffers(&ca, &cb, 0)) { g_car_phys[0] = ca; g_car_phys[1] = cb; }
                dtd_set_both(g_car_phys[0], g_car_phys[1]);
            }
        }
        Sleep(3 * REST_MS);
        delete_own_note();
        g_ours = 0;
    }
    for (int i = 1; i >= 0; --i) {
        if (g_ugm_open[i]) { gf.ugm_close(g_ugm[i].body); g_ugm_open[i] = 0; }
        if (g_ugm_built[i]) { gf.ugm_dtor(g_ugm[i].body); g_ugm_built[i] = 0; }
        if (g_pix[i]) { gf.pix_delete(g_pix[i]); g_pix[i] = 0; }
        g_vmem[i] = 0; g_our_phys[i] = 0; g_cleared_margins[i] = 0;
    }
    g_dl.dim_hud_active = 0;
}

static int plane_acquire(void) {
    if (g_ours) return 1;
    if (!resolve_gfx()) return 0;

    /* Initialize EGL once on this thread as Qt/SensusCarPlay do before GraphicsLib */
    HANDLE egl = LoadLibraryW(L"libEGL.dll");
    if (egl) {
        void *(*get_disp)(void *) = (void *(*)(void *))GetProcAddressW(egl, L"eglGetDisplay");
        unsigned (*init_egl)(void *, int *, int *) = (unsigned (*)(void *, int *, int *))GetProcAddressW(egl, L"eglInitialize");
        if (get_disp && init_egl) init_egl(get_disp(0), 0, 0);
    }

    if (!g_dtd) {
        static wchar_t ver[] = L"11.103";
        DWORD got = 0;
        HANDLE h = CreateFileW(L"DTD1:", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
        if (h == INVALID_HANDLE_VALUE) return 0;
        if (!gf.devioctl(h, IOCTL_VER, ver, sizeof ver, 0, 0, &got, 0)) {
            CloseHandle(h);
            return 0;
        }
        g_dtd = h;
    }

    unsigned ra = 0, rb = 0;
    if (!query_car_buffers(&g_car_phys[0], &g_car_phys[1], 0)) return 0;
    if (!dtd_get(REG_FIRST, &ra) || !dtd_get(REG_SECOND, &rb)) return 0;
    if (ra != g_car_phys[0] || rb != g_car_phys[1]) {
        ihu_log(L"[dim-plane] DTD1 busy (%x,%x vs car %x,%x)", ra, rb, g_car_phys[0], g_car_phys[1]);
        return 0;
    }

    for (int i = 0; i < 2; ++i) {
        GfxSurface gs; memset(&gs, 0, sizeof gs);
        unsigned vat = 0;
        g_pix[i] = gf.pix_create((int)DIM_W, (int)DIM_H, &gs);
        if (!g_pix[i]) { plane_release(); return 0; }
        g_our_phys[i] = gf.surf_back(g_pix[i]);
        memset(&g_ugm[i], 0, sizeof(GfxObj));
        gf.ugm_ctor(g_ugm[i].body);
        g_ugm_built[i] = 1;
        if (gf.ugm_open(g_ugm[i].body, g_our_phys[i], DIM_BYTES, &vat) != 1 || !vat) {
            plane_release();
            return 0;
        }
        g_ugm_open[i] = 1;
        g_vmem[i] = (unsigned *)vat;
        g_cleared_margins[i] = 0;
    }

    if (!write_own_note(g_our_phys, sizeof g_our_phys)) {
        plane_release();
        return 0;
    }
    g_next_buf = 0;
    g_last_flip_ms = GetTickCount() - REST_MS;
    g_dl.dim_hud_active = 1;
    ihu_log(L"[dim-plane] Tear-free buffers ready: car=(%x,%x) ours=(%x,%x)",
            g_car_phys[0], g_car_phys[1], g_our_phys[0], g_our_phys[1]);
    return 1;
}

/* Present buffer `idx` atomically on BOTH 0x1B6 & 0x1B7 + keep plane 1 shown */
static int plane_present(int idx) {
    unsigned a = 0, b = 0, order = 0;
    if (!dtd_get(REG_FIRST, &a) || !dtd_get(REG_SECOND, &b) || !dtd_get(REG_ORDER, &order))
        return 0;

    if (g_ours && !(is_our_addr(a) && is_our_addr(b))) {
        unsigned ca = 0, cb = 0;
        if (!query_car_buffers(&ca, &cb, 0) || a != ca || b != cb) {
            /* Another external projection app claimed DTD1; yield cleanly */
            ihu_log(L"[dim-plane] external app claimed DTD1 (%x,%x), yielding", a, b);
            return 0;
        }
        g_car_phys[0] = ca;
        g_car_phys[1] = cb;
    }

    g_changing = 1;
    __sync_synchronize();
    g_ours = 1;
    /* CRITICAL FLICKER FIX: point BOTH First & Second at completed buffer `idx`! */
    int ok = dtd_set_both(g_our_phys[idx], g_our_phys[idx]);
    __sync_synchronize();
    g_changing = 0;
    if (!ok) return 0;

    if ((order & ORD_MASK) != ORD_OURS) {
        if (order & ORD_MASK) return 0;
        unsigned ca = 0, cb = 0;
        query_car_buffers(&ca, &cb, 1); /* Re-show plane when Navi.exe hides it */
    }
    return 1;
}

/* --- Drawing into fast cached g_ram_fb (visible corridor x=88..552, y=34..414) --- */
static void fill_rect(unsigned *fb, int x0, int y0, int w, int h, unsigned argb) {
    if (x0 < 88) { w -= (88 - x0); x0 = 88; }
    if (y0 < (int)TOP_LINE) { h -= ((int)TOP_LINE - y0); y0 = (int)TOP_LINE; }
    if (x0 + w > 552) w = 552 - x0;
    if (y0 + h > (int)(TOP_LINE + VIS_LINES)) h = (int)(TOP_LINE + VIS_LINES) - y0;
    if (w <= 0 || h <= 0) return;
    for (int y = y0; y < y0 + h; ++y) {
        unsigned *row = fb + y * DIM_W + x0;
        for (int x = 0; x < w; ++x) row[x] = argb;
    }
}

static unsigned char glyph_5x7(char c, int row) {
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
        case '/': return ("\x01\x02\x02\x04\x08\x08\x10")[row];
        case ':': return ("\x00\x0C\x0C\x00\x0C\x0C\x00")[row];
        default:  return 0;
    }
}

static void draw_str(unsigned *fb, int x, int y, int sc, const char *s, unsigned col) {
    for (; *s; ++s, x += 6 * sc) {
        if (*s == ' ') continue;
        for (int r = 0; r < 7; ++r) {
            unsigned char bits = glyph_5x7(*s, r);
            for (int c = 0; c < 5; ++c) {
                if (bits & (0x10u >> c)) fill_rect(fb, x + c * sc, y + r * sc, sc, sc, col);
            }
        }
    }
}

static int fmt_i(char *b, int v) {
    char tmp[16]; int n = 0, o = 0;
    if (v < 0) { b[o++] = '-'; v = -v; }
    if (v == 0) { b[o++] = '0'; b[o] = 0; return o; }
    while (v > 0 && n < 14) { tmp[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0) b[o++] = tmp[--n];
    b[o] = 0;
    return o;
}

static void draw_bar_row(unsigned *fb, int y, const char *lbl, const char *val_str,
                         int pct, unsigned bar_col) {
    draw_str(fb, 134, y, 2, lbl, 0xFF9AA8BAu);
    draw_str(fb, 376, y, 2, val_str, 0xFFFFFFFFu);
    fill_rect(fb, 134, y + 20, 372, 13, 0xFF141E2Bu);
    if (pct < 2) pct = 2;
    if (pct > 100) pct = 100;
    fill_rect(fb, 134, y + 20, (372 * pct) / 100, 13, bar_col);
}

/* Fitted to car-verified 12.3" DIM center corridor (x=124..516, y=78..406) */
static void render_multi_gauge_ram(unsigned *fb) {
    fill_rect(fb, 88, (int)TOP_LINE, 464, (int)VIS_LINES, 0xFF05080Du);
    fill_rect(fb, 124, 78, 392, 326, 0xFF0C131Du);
    fill_rect(fb, 124, 78, 392, 3, 0xFF34D0EBu);
    fill_rect(fb, 124, 401, 392, 3, 0xFFF5B324u);

    draw_str(fb, 134, 88, 2, g_dl.demo_mode ? "DIM LINK DEMO" : "DIM LINK LIVE", 0xFFF5B324u);

    char gbuf[8] = "PN";
    int gear = (int)g_dl.gear;
    if (gear >= 1 && gear <= 8) { gbuf[0] = 'G'; gbuf[1] = (char)('0' + gear); gbuf[2] = 0; }
    else if (g_dl.in_drive == 1) { gbuf[0] = 'D'; gbuf[1] = 0; }
    fill_rect(fb, 460, 84, 46, 26, 0xFF1A293Bu);
    draw_str(fb, 470, 90, 2, gbuf, 0xFF34D0EBu);

    char b[28];
    int o = 0;

    /* Row 1: Live Engine RPM (SHCORE 66 Hz) */
    int rpm = g_dl.rpm > DL_UNSET ? (int)g_dl.rpm : 0;
    o = fmt_i(b, rpm); b[o++]=' '; b[o++]='R'; b[o++]='P'; b[o++]='M'; b[o]=0;
    draw_bar_row(fb, 120, "ENGINE SPEED", g_dl.rpm > DL_UNSET ? b : "-- RPM",
                 (rpm * 100) / 6500, rpm > 5500 ? 0xFFFF3D14u : 0xFFF5B324u);

    /* Row 2: Crank Torque Nm (SHCORE 66 Hz) */
    int trq = g_dl.torque_nm > DL_UNSET ? (int)g_dl.torque_nm : 0;
    o = fmt_i(b, trq); b[o++]=' '; b[o++]='N'; b[o++]='M'; b[o]=0;
    draw_bar_row(fb, 170, "CRANK TORQUE", g_dl.torque_nm > DL_UNSET ? b : "-- NM",
                 ((trq + 60) * 100) / 460, 0xFF34D0EBu);

    /* Row 3: Live Boost (on Powertrain/DoIP page when available) OR Car Speed km/h */
    if (g_dl.boost_bar_x100 > DL_UNSET &&
        (g_dl.page == DL_PAGE_POWERTRAIN || g_dl.page == DL_PAGE_EXT_BRIDGE)) {
        int bbar = (int)g_dl.boost_bar_x100;
        o = 0;
        if (bbar >= 0) b[o++] = '+'; else { b[o++] = '-'; bbar = -bbar; }
        o += fmt_i(b + o, bbar / 100);
        b[o++] = '.';
        b[o++] = (char)('0' + ((bbar / 10) % 10));
        b[o++] = (char)('0' + (bbar % 10));
        b[o++] = ' '; b[o++] = 'B'; b[o++] = 'A'; b[o++] = 'R'; b[o] = 0;
        draw_bar_row(fb, 220, "TURBO BOOST", b,
                     ((int)g_dl.boost_bar_x100 + 80) * 100 / 240, 0xFF38BDF8u);
    } else if (g_dl.hv_soc_x10 > DL_UNSET && g_dl.page == DL_PAGE_CABIN_TYRE) {
        int soc = (int)g_dl.hv_soc_x10;
        o = fmt_i(b, soc / 10); b[o++] = '.'; b[o++] = (char)('0' + (soc % 10));
        b[o++] = ' '; b[o++] = '%'; b[o] = 0;
        draw_bar_row(fb, 220, "HV BATTERY", b, soc / 10, 0xFF4ADE80u);
    } else if (g_dl.speed_kmh > DL_UNSET) {
        int spd = (int)g_dl.speed_kmh;
        o = fmt_i(b, spd); b[o++]=' '; b[o++]='K'; b[o++]='M'; b[o++]='/'; b[o++]='H'; b[o]=0;
        draw_bar_row(fb, 220, "CAR SPEED", b, (spd * 100) / 180, 0xFF38BDF8u);
    } else {
        draw_bar_row(fb, 220, "CAR SPEED", "-- KM/H", 4, 0xFF2A394Du);
    }

    /* Row 4: Live Coolant / Oil Temps (when DoIP/Bridge active) OR Range DTE */
    if ((g_dl.coolant_c > DL_UNSET || g_dl.oil_temp_c > DL_UNSET) &&
        (g_dl.page == DL_PAGE_POWERTRAIN || g_dl.page == DL_PAGE_EXT_BRIDGE)) {
        o = 0;
        if (g_dl.coolant_c > DL_UNSET) {
            o += fmt_i(b + o, (int)g_dl.coolant_c); b[o++] = 'C';
        } else { b[o++] = '-'; b[o++] = '-'; }
        b[o++] = '/';
        if (g_dl.oil_temp_c > DL_UNSET) {
            o += fmt_i(b + o, (int)g_dl.oil_temp_c); b[o++] = 'C';
        } else { b[o++] = '-'; b[o++] = '-'; }
        b[o] = 0;
        int ref_t = g_dl.oil_temp_c > DL_UNSET ? (int)g_dl.oil_temp_c : (int)g_dl.coolant_c;
        draw_bar_row(fb, 270, "CLT / OIL", b, (ref_t * 100) / 130, 0xFF4ADE80u);
    } else if (g_dl.range_km > DL_UNSET) {
        int rng = (int)g_dl.range_km;
        o = fmt_i(b, rng); b[o++]=' ';
        if (g_dl.range_unit) { b[o++]='M'; b[o++]='I'; } else { b[o++]='K'; b[o++]='M'; }
        b[o]=0;
        draw_bar_row(fb, 270, "RANGE DTE", b, (rng * 100) / 700, 0xFF4ADE80u);
    } else {
        draw_bar_row(fb, 270, "RANGE DTE", "-- KM", 4, 0xFF2A394Du);
    }

    /* Row 5: HV Battery SoC (on DoIP page), DIM Odometer (on Range page), OR Shaft Speed */
    if (g_dl.hv_soc_x10 > DL_UNSET && g_dl.page == DL_PAGE_EXT_BRIDGE) {
        int soc = (int)g_dl.hv_soc_x10;
        o = fmt_i(b, soc / 10); b[o++] = '.'; b[o++] = (char)('0' + (soc % 10));
        b[o++] = ' '; b[o++] = '%'; b[o] = 0;
        draw_bar_row(fb, 320, "HV BATTERY", b, soc / 10, 0xFFA78BFAu);
    } else if (g_dl.dim_odo_km > DL_UNSET && g_dl.page == DL_PAGE_RANGE_TRIP) {
        o = fmt_i(b, (int)g_dl.dim_odo_km); b[o++]=' '; b[o++]='K'; b[o++]='M'; b[o]=0;
        draw_bar_row(fb, 320, "DIM ODO", b, 100, 0xFFA78BFAu);
    } else {
        int sh = g_dl.shaft_raw > DL_UNSET ? (int)g_dl.shaft_raw : 0;
        if (sh < 0) sh = -sh;
        o = fmt_i(b, sh); b[o]=0;
        draw_bar_row(fb, 320, "SHAFT SPD", g_dl.shaft_raw > DL_UNSET ? b : "--",
                     (sh * 100) / 4500, 0xFFA78BFAu);
    }

    /* Footer */
    o = 0; b[o++]='P'; b[o++]='E'; b[o++]='A'; b[o++]='K'; b[o++]=':'; b[o++]=' ';
    o += fmt_i(b + o, (int)g_dl.peak_torque_nm); b[o++]=' '; b[o++]='N'; b[o++]='M';
    if (g_dl.dim_odo_km > DL_UNSET) {
        b[o++]=' '; b[o++]='O'; b[o++]='D'; b[o++]='O'; b[o++]=':';
        o += fmt_i(b + o, (int)g_dl.dim_odo_km);
    } else {
        b[o++]=' '; b[o++]=' '; b[o++]='P'; b[o++]=(char)('1' + g_dl.page); b[o++]='/'; b[o++]='4';
    }
    b[o]=0;
    draw_str(fb, 134, 374, 2, b, 0xFF8FA0B5u);
}

static void flush_ram_to_vram(int idx) {
    unsigned *vram = g_vmem[idx];
    if (!g_cleared_margins[idx]) {
        memset(vram, 0, DIM_BYTES);
        g_cleared_margins[idx] = 1;
    }
    /* Fast scanline burst copy of only y = TOP_LINE .. TOP_LINE + VIS_LINES */
    memcpy(vram + TOP_LINE * DIM_W,
           g_ram_fb + TOP_LINE * DIM_W,
           VIS_LINES * DIM_W * sizeof(unsigned));
}

static void check_leftover_note(void) {
    wchar_t p[340];
    DWORD sz = 0;
    note_path(p, L"plane.own");
    unsigned *prev = (unsigned *)ihu_read_file(p, &sz);
    if (!prev) return;
    if (sz == 8 && resolve_gfx()) {
        static wchar_t ver[] = L"11.103";
        DWORD got = 0;
        HANDLE h = CreateFileW(L"DTD1:", GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, 0);
        if (h != INVALID_HANDLE_VALUE) {
            if (gf.devioctl(h, IOCTL_VER, ver, sizeof ver, 0, 0, &got, 0)) {
                g_dtd = h;
                unsigned ra = 0, ca = 0, cb = 0;
                if (dtd_get(REG_FIRST, &ra) && (ra == prev[0] || ra == prev[1]) && query_car_buffers(&ca, &cb, 1)) {
                    dtd_set_both(ca, cb);
                }
            } else CloseHandle(h);
        }
    }
    ihu_free(prev);
    delete_own_note();
}

static DWORD plane_worker(void *arg) {
    (void)arg;
    if (g_dl.real_wince) {
        HANDLE c = LoadLibraryW(L"coredll.dll");
        if (c) {
            BOOL (*set_prio)(HANDLE, int) = (BOOL (*)(HANDLE, int))GetProcAddressW(c, L"CeSetThreadPriority");
            if (set_prio) set_prio((HANDLE)(size_t)0x41, 245);
        }
        check_leftover_note();
    }

    while (!g_quit) {
        if (!g_dl.dim_hud_overlay) {
            if (g_ours || g_dl.dim_hud_active) plane_release();
            Sleep(60);
            continue;
        }
        if (!g_dl.dim_hud_active && !plane_acquire()) {
            Sleep(250);
            continue;
        }

        /* Ensure previous buffer has retired from scanout (>= 22 ms since last flip) */
        DWORD now = GetTickCount();
        DWORD elapsed = now - g_last_flip_ms;
        if (elapsed < REST_MS) Sleep(REST_MS - elapsed);

        int idx = g_next_buf;
        render_multi_gauge_ram(g_ram_fb);
        flush_ram_to_vram(idx);

        if (!plane_present(idx)) {
            plane_release();
            g_dl.dim_hud_overlay = 0;
            Sleep(200);
            continue;
        }
        g_last_flip_ms = GetTickCount();
        g_next_buf ^= 1;
        Sleep(16); /* ~30-40 fps locked without tearing */
    }
    plane_release();
    if (g_dtd) { CloseHandle(g_dtd); g_dtd = 0; }
    return 0;
}

void dim_plane_init(const wchar_t *base_dir) {
    int i = 0;
    while (base_dir[i] && i < 290) { g_data_dir[i] = base_dir[i]; ++i; }
    g_data_dir[i] = 0;
    g_quit = 0;
    if (g_dl.real_wince) {
        HANDLE c = LoadLibraryW(L"coredll.dll");
        if (c) {
            typedef void *(*AddVehFn)(DWORD, LONG (*)(void **));
            AddVehFn add_veh = (AddVehFn)GetProcAddressW(c, L"AddVectoredExceptionHandler");
            if (add_veh) add_veh(1, crash_restore);
        }
    }
    DWORD tid = 0;
    g_thread = CreateThread(0, 0, plane_worker, 0, 0, &tid);
}

void dim_plane_stop(void) {
    g_quit = 1;
    if (g_thread) {
        WaitForSingleObject(g_thread, 800);
        CloseHandle(g_thread);
        g_thread = 0;
    }
}
