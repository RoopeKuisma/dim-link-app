/* SPDX-License-Identifier: MIT
 * DIM Link v0.2.0 — Qt 5.1 Host + Fixed Non-Recursive QIVIBuiltInDIM State Machine
 *
 * Key v0.2.0 fixes verified against QtVictoriaIF.dll (0x1001770c..0x100179c4):
 *   1. `requestSetAppItemInfoNum(8, page)` is called ONLY at init and when media focus
 *      is newly granted — NEVER inside `onGetItems`, avoiding recursive queue overflow!
 *   2. `onGetItems(start, end)` calls ONLY `requestSetAppItemInfo(start, count, items)`.
 *   3. Periodic 1 Hz tick calls `requestAppItemInfoChanged()` + `requestSetNowPlayingInfo()`.
 *   4. `installEventFilter` intercepts steering-wheel media keys (0x01000080..86) so
 *      Next/Prev switch telemetry pages hands-free!
 */
#include "qt51.h"
extern "C" {
#include "dim_bridge.h"
}

enum { SCREEN_W = 768, SCREEN_H = 1024 };

void operator delete(void *) noexcept {}
void operator delete(void *, unsigned int) noexcept {}

static wchar_t g_dir[260], g_base[260];
static QString text(const wchar_t *s) { return QString::fromWCharArray((const ushort_t *)s, (int)ihu_wcslen(s)); }

/* ---- QIVIBuiltInSystemUI ---- */
static struct {
    void (*construct)(void *);
    void (*will_done)(const void *, int);
    void (*did_done)(const void *, int);
    void (*full_screen)(const void *);
    void (*describe)(void *, void *name, void *spoken, void *icon, int slider, unsigned, unsigned, unsigned, int);
} ivi;

class SystemUi { public: Layout layout() const; };
typedef Layout (SystemUi::*LayoutFn)() const;
static LayoutFn ivi_layout;
static void *sysui;

/* ---- QIVIBuiltInDIM (IVIExtension.dll) ---- */
static struct {
    void (*ctor)(void *);
    void (*set_num)(const void *, unsigned total, unsigned current);
    bool (*set_items)(const void *, unsigned start, unsigned char count, QIVIBuiltInDIM_AppItemInfo *items);
    void (*items_changed)(const void *);
    void (*set_current)(const void *, unsigned idx);
    void (*set_now_playing)(const void *, void *s0, void *s1, void *s2, void *s3, void *s4);
} dim_api;

static void *g_dim_obj = 0;

static bool load_ivi() {
    HANDLE dll = LoadLibraryW(L"IVIExtension.dll");
    if (!dll) return false;
    void *layout = 0;
    const struct { void **to; const wchar_t *name; } want[] = {
        { (void **)&ivi.construct,   L"??0QIVIBuiltInSystemUI@@QAA@XZ" },
        { &layout,                   L"?getWidgetAttribute@QIVIBuiltInSystemUI@@QBA?AUSystemUI_LayoutInfo@@XZ" },
        { (void **)&ivi.will_done,   L"?reportWillSetWidgetStateCompleted@QIVIBuiltInSystemUI@@QBAXW4PausingResult@1@@Z" },
        { (void **)&ivi.did_done,    L"?reportDidSetWidgetStateCompleted@QIVIBuiltInSystemUI@@QBAXW4DrawingResult@1@@Z" },
        { (void **)&ivi.full_screen, L"?requestFullScreenView@QIVIBuiltInSystemUI@@QBAXXZ" },
        { (void **)&ivi.describe,    L"?registerAppDescriptions@QIVIBuiltInSystemUI@@QAAXVQString@@00W4SliderType@1@III_N@Z" },
    };
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++)
        if (!(*want[i].to = GetProcAddressW(dll, want[i].name))) return false;
    memcpy(&ivi_layout, &layout, sizeof layout);
    sysui = ihu_alloc(1024);
    ivi.construct(sysui);

    if (g_dl.real_wince) {
        dim_api.ctor            = (void (*)(void *))GetProcAddressW(dll, L"??0QIVIBuiltInDIM@@QAA@XZ");
        dim_api.set_num         = (void (*)(const void *, unsigned, unsigned))GetProcAddressW(dll, L"?requestSetAppItemInfoNum@QIVIBuiltInDIM@@QBAXII@Z");
        dim_api.set_items       = (bool (*)(const void *, unsigned, unsigned char, QIVIBuiltInDIM_AppItemInfo *))GetProcAddressW(dll, L"?requestSetAppItemInfo@QIVIBuiltInDIM@@QBA_NIEPAUQIVIBuiltInDIM_AppItemInfo@@@Z");
        dim_api.items_changed   = (void (*)(const void *))GetProcAddressW(dll, L"?requestAppItemInfoChanged@QIVIBuiltInDIM@@QBAXXZ");
        dim_api.set_current     = (void (*)(const void *, unsigned))GetProcAddressW(dll, L"?requestSetCurrentAppItem@QIVIBuiltInDIM@@QBAXI@Z");
        dim_api.set_now_playing = (void (*)(const void *, void *, void *, void *, void *, void *))GetProcAddressW(dll, L"?requestSetNowPlayingInfo@QIVIBuiltInDIM@@QBAXVQString@@0000@Z");

        if (dim_api.ctor && dim_api.set_num && dim_api.set_items &&
            dim_api.items_changed && dim_api.set_current && dim_api.set_now_playing) {
            g_dim_obj = ihu_alloc(256);
            dim_api.ctor(g_dim_obj);
            g_dl.dim_connected = 1;
            ihu_log(L"[host] QIVIBuiltInDIM bound in IVIExtension.dll!");
        }
    }
    return true;
}

static void dim_announce_list_count(void) {
    if (!g_dim_obj) return;
    dim_api.set_num(g_dim_obj, DL_ITEM_COUNT, (unsigned)g_dl.page);
}

/* Strictly answers notifyGetAppItemInfo WITHOUT calling set_num or items_changed! */
static void reply_dim_items(unsigned start_idx, unsigned end_idx) {
    if (!g_dim_obj) return;
    if (start_idx >= DL_ITEM_COUNT) start_idx = 0;
    if (end_idx >= DL_ITEM_COUNT || end_idx < start_idx) end_idx = DL_ITEM_COUNT - 1;
    unsigned count = end_idx - start_idx + 1;
    if (count > 15) count = 15;

    char raw_items[15 * sizeof(QIVIBuiltInDIM_AppItemInfo)];
    QIVIBuiltInDIM_AppItemInfo *items = reinterpret_cast<QIVIBuiltInDIM_AppItemInfo *>(raw_items);
    wchar_t wbuf[96];

    for (unsigned i = 0; i < count; ++i) {
        unsigned idx = start_idx + i;
        dim_bridge_format_menu_row(idx, wbuf, 90);
        items[i].id = idx;
        new (&items[i].text) QString(text(wbuf));
    }

    dim_api.set_items(g_dim_obj, start_idx, (unsigned char)count, items);

    for (unsigned i = 0; i < count; ++i) {
        items[i].text.~QString();
    }
}

static void push_dim_now_playing(void) {
    if (!g_dim_obj) return;
    wchar_t l0[96], l1[96], l2[96], l3[96], bmp[320];
    dim_bridge_build_sound_area(l0, l1, l2, l3, bmp);

    void *s[5];
    new (&s[0]) QString(text(l0));
    new (&s[1]) QString(text(l1));
    new (&s[2]) QString(text(l2));
    new (&s[3]) QString(text(l3));
    new (&s[4]) QString(text(bmp));
    dim_api.set_now_playing(g_dim_obj, &s[0], &s[1], &s[2], &s[3], &s[4]);
}

static void notify_dim_refresh(void) {
    if (!g_dim_obj) return;
    dim_api.set_current(g_dim_obj, (unsigned)g_dl.page);
    dim_api.items_changed(g_dim_obj);
    push_dim_now_playing();
}

/* ---- Dedicated QMetaObject for QIVIBuiltInDIM signals ---- */
#define DIM_NAMES "DimReceiver\0onGetItems\0\0onSelectItem\0start\0end\0id"
#define N_DIM_STRS 7
#define DENTRY(i, at, n) { -1, n, 0, N_DIM_STRS * 16 - (i) * 16 + (at) }

static const struct { QByteArrayData d[N_DIM_STRS]; char s[sizeof DIM_NAMES]; } dim_strings = {
    {
        DENTRY(0, 0,  11), /* DimReceiver  */
        DENTRY(1, 12, 10), /* onGetItems   */
        DENTRY(2, 23, 0),  /* ""           */
        DENTRY(3, 24, 12), /* onSelectItem */
        DENTRY(4, 37, 5),  /* start        */
        DENTRY(5, 43, 3),  /* end          */
        DENTRY(6, 47, 2),  /* id           */
    },
    DIM_NAMES
};

/* 14 header + 2 * 5 method words = 24 -> params at 24, 29 */
static const unsigned dim_meta_data[] = {
    7, 0, 0, 0, 2, 14, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 2, 24, 2, 0x0a, /* onGetItems(uint,uint) */
    3, 1, 29, 2, 0x0a, /* onSelectItem(uint)    */
    43, 3, 3, 4, 5,    /* void, uint, uint      */
    43, 3, 6,          /* void, uint            */
    0
};

static void dim_metacall(QObject *o, QMetaObject::Call c, int id, void **a);
extern const QMetaObject *const object_meta __asm__("__imp_?staticMetaObject@QObject@@2UQMetaObject@@B");
static QMetaObject dim_meta = { 0, &dim_strings, dim_meta_data, dim_metacall, 0, 0 };

class DimReceiver : public QObject {
public:
    DimReceiver() : QObject(0) {}
    const QMetaObject *metaObject() const override { return &dim_meta; }
    int qt_metacall(QMetaObject::Call c, int id, void **a) override {
        id = QObject::qt_metacall(c, id, a);
        if (id >= 0 && c == QMetaObject::InvokeMetaMethod) {
            if (id < 2) dim_metacall(this, c, id, a);
            id -= 2;
        }
        return id;
    }
    void onGetItems(unsigned s, unsigned e) {
        g_dl.dim_req_cnt++;
        ihu_log(L"[dim-rx] notifyGetAppItemInfo(%u, %u)", s, e);
        reply_dim_items(s, e);
    }
    void onSelectItem(unsigned item_id) {
        dim_bridge_on_dim_select(item_id);
        notify_dim_refresh();
    }
protected:
    void timerEvent(QTimerEvent *) override {}
};

static void dim_metacall(QObject *o, QMetaObject::Call c, int id, void **a) {
    DimReceiver *r = static_cast<DimReceiver *>(o);
    if (c != QMetaObject::InvokeMetaMethod) return;
    switch (id) {
        case 0: r->onGetItems(*(const unsigned *)a[1], *(const unsigned *)a[2]); break;
        case 1: r->onSelectItem(*(const unsigned *)a[1]); break;
    }
}

/* ---- TileShell QMetaObject ---- */
static void describe(bool collapsed) {
    wchar_t icon[300];
    void *s[3];
    wsprintfW(icon, L"%stile.png", g_dir);
    new (&s[0]) QString(text(collapsed ? L"DIM Link" : L""));
    new (&s[1]) QString(text(L""));
    new (&s[2]) QString(text(collapsed ? icon : L""));
    ivi.describe(sysui, &s[0], &s[1], &s[2], 0, 0, 0, 0, 0);
}

#define TILE_NAMES "TileShell\0onWill\0\0onDid\0onFrame\0onFull\0onPage\0onMedia\0onHud\0onDemo\0onMarker\0onProbe\0onReset"
#define N_TILE_STRS 13
#define TENTRY(i, at, n) { -1, n, 0, N_TILE_STRS * 16 - (i) * 16 + (at) }

static const struct { QByteArrayData d[N_TILE_STRS]; char s[sizeof TILE_NAMES]; } tile_strings = {
    {
        TENTRY(0,  0,  9),  /* TileShell */
        TENTRY(1,  10, 6),  /* onWill    */
        TENTRY(2,  17, 0),  /* ""        */
        TENTRY(3,  18, 5),  /* onDid     */
        TENTRY(4,  24, 7),  /* onFrame   */
        TENTRY(5,  32, 6),  /* onFull    */
        TENTRY(6,  39, 6),  /* onPage    */
        TENTRY(7,  46, 7),  /* onMedia   */
        TENTRY(8,  54, 5),  /* onHud     */
        TENTRY(9,  60, 6),  /* onDemo    */
        TENTRY(10, 67, 8),  /* onMarker  */
        TENTRY(11, 76, 7),  /* onProbe   */
        TENTRY(12, 84, 7),  /* onReset   */
    },
    TILE_NAMES
};

/* 14 header + 11 * 5 method words = 69 -> params start at 69 */
static const unsigned tile_data[] = {
    7, 0, 0, 0, 11, 14, 0, 0, 0, 0, 0, 0, 0, 0,
    1,  0, 69, 2, 0x0a,
    3,  0, 70, 2, 0x0a,
    4,  0, 71, 2, 0x0a,
    5,  0, 72, 2, 0x0a,
    6,  0, 73, 2, 0x0a,
    7,  0, 74, 2, 0x0a,
    8,  0, 75, 2, 0x0a,
    9,  0, 76, 2, 0x0a,
    10, 0, 77, 2, 0x0a,
    11, 0, 78, 2, 0x0a,
    12, 0, 79, 2, 0x0a,
    43, 43, 43, 43, 43, 43, 43, 43, 43, 43, 43,
    0
};

static void tile_metacall(QObject *o, QMetaObject::Call c, int id, void **a);
static QMetaObject tile_meta = { 0, &tile_strings, tile_data, tile_metacall, 0, 0 };

enum { COLLAPSED = 2, TILE = 3, FULL = 4 };

class TileShell : public QObject {
public:
    explicit TileShell(QQuickView *v)
        : QObject(0), view(v), last(), shown(false), changing(false),
          described(0), frames(0), settle(0), blank(0), dim_tick(0), prev_media_owned(0) {
        for (int i = 0; i < NPROP; i++) prev[i] = -999999;
    }
    const QMetaObject *metaObject() const override { return &tile_meta; }
    int qt_metacall(QMetaObject::Call c, int id, void **a) override {
        id = QObject::qt_metacall(c, id, a);
        if (id >= 0 && c == QMetaObject::InvokeMetaMethod) {
            if (id < 11) tile_metacall(this, c, id, a);
            id -= 11;
        }
        return id;
    }

    bool eventFilter(QObject *o, QEvent *e) override {
        if (e) {
            QEvent::Type t = e->type();
            if (t == QEvent::KeyPress || t == QEvent::KeyRelease) {
                QKeyEvent *ke = reinterpret_cast<QKeyEvent *>(e);
                int k = ke->key();
                /* Steering wheel media buttons: 0x01000080..0x01000086 */
                if (k >= 0x01000080 && k <= 0x01000086) {
                    if (t == QEvent::KeyPress && !ke->isAutoRepeat()) {
                        dim_bridge_on_wheel_key(k);
                        notify_dim_refresh();
                        status();
                    }
                    return true;
                }
            }
        }
        return QObject::eventFilter(o, e);
    }

    void onWill()   { changing = true; described = 0; settle = SETTLE; ivi.will_done(sysui, 1); }
    void onDid()    { changing = false; look(); ivi.did_done(sysui, 0); settle = SETTLE; }
    void onFrame()  { if (!frames++) ihu_log(L"[host] first frame rendered"); }
    void onFull()   { if (sysui) ivi.full_screen(sysui); }
    void onPage()   { dim_bridge_next_page(); notify_dim_refresh(); status(); }
    void onMedia()  { dim_bridge_toggle_media_focus(); status(); }
    void onHud()    { dim_bridge_toggle_hud(); status(); }
    void onDemo()   { dim_bridge_toggle_demo(); notify_dim_refresh(); status(); }
    void onMarker() { dim_bridge_drop_marker("IHU_TOUCH"); notify_dim_refresh(); status(); }
    void onProbe()  { dim_bridge_trigger_probe(); status(); }
    void onReset()  { dim_bridge_reset_peaks(); notify_dim_refresh(); status(); }

    void begin() {
        if (sysui) look();
        else { Layout all = { 0, 0, SCREEN_W, SCREEN_H, 0, 0, FULL }; put(all); }
        settle = SETTLE;
        dim_announce_list_count();
        push_dim_now_playing();
        startTimer(40, Qt::CoarseTimer);
    }

protected:
    void timerEvent(QTimerEvent *) override {
        if (settle > 0) {
            settle--;
            if (settle % 12 == 0 && sysui) look();
            if (shown && !frames && ++blank % 100 == 0) {
                view->as<QWindow>()->hide();
                view->as<QWindow>()->show();
                if (blank < 500) settle = SETTLE;
            }
        }
        /* Main-thread QtVictoriaIF tick (CarStat + CarSignal + Entertainment focus) */
        dim_bridge_gui_tick();

        /* Re-announce 8-item list whenever Entertainment focus transitions 0 -> 1 */
        long owned_now = g_dl.media_owned;
        if (owned_now && !prev_media_owned) {
            dim_announce_list_count();
            push_dim_now_playing();
        }
        prev_media_owned = owned_now;

        /* Refresh DIM SoundArea + signal item changes once per second */
        if (++dim_tick >= 25) {
            dim_tick = 0;
            if (g_dim_obj && g_dl.media_focus) {
                dim_api.items_changed(g_dim_obj);
                push_dim_now_playing();
            }
        }
        if (shown) status();
    }

private:
    enum { NPROP = 49, SETTLE = 300 };

    void status() {
        QObject *root = reinterpret_cast<QObject *>(view->rootObject());
        if (!root) return;
        const struct { const char *name; long val; } row[] = {
            { "page",           g_dl.page },
            { "demoMode",       g_dl.demo_mode },
            { "mediaFocus",     g_dl.media_focus },
            { "mediaOwned",     g_dl.media_owned },
            { "dimHudOverlay",  g_dl.dim_hud_overlay },
            { "shcoreOk",       g_dl.shcore_ok },
            { "carstatOk",      g_dl.carstat_ok },
            { "apsOk",          g_dl.aps_ok },
            { "dimConnected",   g_dl.dim_connected },
            { "dimHudActive",   g_dl.dim_hud_active },
            { "probeState",     g_dl.probe_state },
            { "probeSnapCnt",   g_dl.probe_snap_cnt },
            { "rpm",            g_dl.rpm },
            { "torqueNm",       g_dl.torque_nm },
            { "peakTorqueNm",   g_dl.peak_torque_nm },
            { "powerHp",        g_dl.power_hp },
            { "powerKwX10",     g_dl.power_kw_x10 },
            { "peakPowerHp",    g_dl.peak_power_hp },
            { "peakPowerKwX10", g_dl.peak_power_kw_x10 },
            { "shaftRaw",       g_dl.shaft_raw },
            { "inDrive",        g_dl.in_drive },
            { "t8Mode",         g_dl.t8_mode },
            { "speedKmh",       g_dl.speed_kmh },
            { "topSpeedKmh",    g_dl.top_speed_kmh },
            { "headingDeg10",   g_dl.heading_deg10 },
            { "accelMg",        g_dl.accel_mg },
            { "latGMg",         g_dl.lat_g_mg },
            { "peakGMg",        g_dl.peak_g_mg },
            { "z100State",      g_dl.z100_state },
            { "z100Ms",         g_dl.z100_ms },
            { "bestZ100Ms",     g_dl.best_z100_ms },
            { "tripDistM",      g_dl.trip_dist_m },
            { "gpsFixes",       g_dl.gps_fixes },
            { "rangeKm",        g_dl.range_km },
            { "rangeUnit",      g_dl.range_unit },
            { "fuelNowRaw",     g_dl.fuel_now_raw },
            { "fuelAvgRaw",     g_dl.fuel_avg_raw },
            { "speedAvgKmh",    g_dl.speed_avg_kmh },
            { "tankLiters",     g_dl.tank_liters },
            { "polestarLv",     g_dl.polestar_lv },
            { "powerMode",      g_dl.power_mode },
            { "climateRaw",     g_dl.climate_raw },
            { "driverTempRaw",  g_dl.driver_temp_raw },
            { "openDoorsCnt",   g_dl.open_doors_cnt },
            { "apsTyreKpa",     g_dl.aps_tyre_kpa },
            { "dayNight",       g_dl.day_night },
            { "illumLevel",     g_dl.illum_level },
            { "dimSelCnt",      g_dl.dim_sel_cnt },
            { "markerCnt",      g_dl.marker_cnt },
        };
        static_assert(sizeof(row) / sizeof(row[0]) == NPROP, "NPROP mismatch");
        for (int i = 0; i < NPROP; i++) {
            if (row[i].val != prev[i]) {
                prev[i] = row[i].val;
                root->setProperty(row[i].name, QVariant((int)row[i].val));
            }
        }
    }

    void set(const char *name, int v) {
        QObject *root = reinterpret_cast<QObject *>(view->rootObject());
        if (root) root->setProperty(name, QVariant(v));
    }

    void look() {
        SystemUi *ui = reinterpret_cast<SystemUi *>(sysui);
        Layout l = (ui->*ivi_layout)();
        int now = l.state == COLLAPSED ? 1 : 2;
        if (described != now) { described = now; describe(now == 1); }
        if (changing && l.state != TILE && l.state != FULL) return;
        put(l);
    }

    void put(const Layout &l) {
        bool visible = (l.state == TILE || l.state == FULL) && l.w > 0 && l.h > 0;
        if (memcmp(&l, &last, sizeof l)) {
            last = l;
            if (visible) {
                place = l;
                int banner = 0;
                if (l.state == TILE && l.free_y > l.y && l.free_y < l.y + l.h) {
                    banner = l.free_y - l.y;
                    place.y += banner;
                    place.h -= banner;
                }
                if (place.w > SCREEN_W) place.w = SCREEN_W;
                if (place.h > SCREEN_H) place.h = SCREEN_H;
                set("placeX", place.x);
                set("placeY", place.y);
                set("placeWidth", place.w);
                set("placeHeight", place.h);
                set("banner", banner);
                set("full", l.state == FULL);
            }
        }
        if (visible == shown) return;
        shown = visible;
        if (!shown) { view->as<QWindow>()->hide(); return; }
        status();
        view->as<QWindow>()->show();
        view->as<QWindow>()->requestActivate();
    }

    QQuickView *view;
    Layout last, place;
    bool shown, changing;
    int described;
    unsigned frames;
    int settle, blank, dim_tick;
    long prev_media_owned;
    long prev[NPROP];
};

static void tile_metacall(QObject *o, QMetaObject::Call c, int id, void **a) {
    TileShell *t = static_cast<TileShell *>(o);
    (void)a;
    if (c != QMetaObject::InvokeMetaMethod) return;
    switch (id) {
        case 0: t->onWill();   break;
        case 1: t->onDid();    break;
        case 2: t->onFrame();  break;
        case 3: t->onFull();   break;
        case 4: t->onPage();   break;
        case 5: t->onMedia();  break;
        case 6: t->onHud();    break;
        case 7: t->onDemo();   break;
        case 8:  t->onMarker(); break;
        case 9:  t->onProbe();  break;
        case 10: t->onReset();  break;
    }
}

static void link(void *from, const char *signal, QObject *to, const char *slot) {
    QObject::connect(reinterpret_cast<QObject *>(from), signal, to, slot, Qt::AutoConnection);
}

static void on_qt_message(QtMsgType kind, const QMessageLogContext &, const QString &s) {
    ihu_log(L"[qt %d] %s", (int)kind, (const wchar_t *)s.utf16());
}

static char *g_argv[18];
static int   g_argc;

static void read_arguments(void) {
    static char buf[1200];
    int o = 0;
    bool quoted = false;
    g_argc = 0;
    g_argv[g_argc++] = buf;
    const char *name = "dimlink.exe";
    while ((buf[o++] = *name++)) {}
    for (const wchar_t *c = ihu_cmdline; c && *c && g_argc < 17 && o < 1190;) {
        if (*c == ' ' || *c == '\t') { c++; continue; }
        g_argv[g_argc++] = buf + o;
        for (; *c && o < 1190 && (quoted || (*c != ' ' && *c != '\t')); c++) {
            if (*c == '"') quoted = !quoted;
            else buf[o++] = *c < 128 ? (char)*c : '?';
        }
        buf[o++] = 0;
    }
}

extern "C" int ihu_main(void) {
    wchar_t path[320];
    int n = (int)GetModuleFileNameW(0, g_dir, 260);
    while (n > 0 && g_dir[n - 1] != L'\\') n--;
    g_dir[n] = 0;
    for (n--; n > 0 && g_dir[n - 1] != L'\\'; n--) {}
    for (int i = 0; i < n; i++) g_base[i] = g_dir[i];
    wsprintfW(path, L"%sdata", g_base);
    CreateDirectoryW(path, 0);
    wsprintfW(path, L"%sdata\\view.log", g_base);
    DeleteFileW(path);
    ihu_log_to_file(path);
    ihu_log(L"[host] DIM Link v0.2.3 starting in %s, cmdline=%s", g_dir, ihu_cmdline ? ihu_cmdline : L"");

    read_arguments();
    dim_bridge_init(g_base);

    qInstallMessageHandler(on_qt_message);
    new (ihu_alloc(1024)) QGuiApplication(g_argc, g_argv, 0x050100);
    QQuickView *view = new (ihu_alloc(1024)) QQuickView(0);
    view->setResizeMode(QQuickView::SizeRootObjectToView);
    view->as<QWindow>()->resize(SCREEN_W, SCREEN_H);
    view->as<QQuickWindow>()->setColor(QColor(Qt::transparent));

    bool hmi = load_ivi();
    tile_meta.superdata = object_meta;
    dim_meta.superdata  = object_meta;

    TileShell *shell = new (ihu_alloc(sizeof(TileShell) + 64)) TileShell(view);
    view->as<QObject>()->installEventFilter(shell);
    link(view, "2frameSwapped()", shell, "1onFrame()");
    if (hmi) {
        link(sysui, "2notifyWillSetWidgetState()", shell, "1onWill()");
        link(sysui, "2notifyDidSetWidgetState()", shell, "1onDid()");
    } else sysui = 0;

    if (g_dim_obj) {
        DimReceiver *dim_rx = new (ihu_alloc(sizeof(DimReceiver) + 64)) DimReceiver();
        link(g_dim_obj, "2notifyGetAppItemInfo(uint,uint)", dim_rx, "1onGetItems(uint,uint)");
        link(g_dim_obj, "2notifySelectAppItem(uint)",       dim_rx, "1onSelectItem(uint)");
    }

    wsprintfW(path, L"%sqml\\main.qml", g_dir);
    view->setSource(QUrl::fromLocalFile(text(path)));
    if (view->rootObject()) {
        link(view->rootObject(), "2wantsFullScreen()", shell, "1onFull()");
        link(view->rootObject(), "2wantsPage()",       shell, "1onPage()");
        link(view->rootObject(), "2wantsMedia()",      shell, "1onMedia()");
        link(view->rootObject(), "2wantsHud()",        shell, "1onHud()");
        link(view->rootObject(), "2wantsDemo()",       shell, "1onDemo()");
        link(view->rootObject(), "2wantsMarker()",     shell, "1onMarker()");
        link(view->rootObject(), "2wantsProbe()",      shell, "1onProbe()");
        link(view->rootObject(), "2wantsReset()",      shell, "1onReset()");
    } else {
        ihu_log(L"[host] main.qml failed to load");
    }

    shell->begin();
    int rc = QGuiApplication::exec();
    dim_bridge_shutdown();
    return rc;
}
