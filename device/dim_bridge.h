/* SPDX-License-Identifier: MIT
 * DIM Link v0.2.3 — Zero-Dongle 66 Hz SHCORE Power/Torque/RPM, T8 Hybrid State,
 *                   0-100 Timer, 2-Axis G-Meter, GNSS Trip, APS & Tear-Free DIM HUD
 */
#pragma once
#include <ihu/ihu.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DL_UNSET (-9999)

enum {
    DL_PAGE_POWERTRAIN  = 0, /* 66 Hz Power (HP/kW), Crank Torque, RPM, T8 Mode */
    DL_PAGE_PERFORMANCE = 1, /* Speed, 0-100 Timer, Long/Lat G-Meter, GNSS Trip */
    DL_PAGE_HYBRID_TRIP = 2, /* T8 Propulsion, Range DTE, Avg Speed, Fuel & Tank */
    DL_PAGE_CABIN_TYRE  = 3, /* Doors, Tyres, Climate/Driver Temp, Illum & Compass */
    DL_PAGE_COUNT       = 4
};

enum {
    DL_T8_PARK      = 0,
    DL_T8_IDLE_WARM = 1,
    DL_T8_PURE_EV   = 2,
    DL_T8_EV_READY  = 3,
    DL_T8_REGEN     = 4,
    DL_T8_TWIN_ICE  = 5
};

enum {
    DL_Z100_WAIT    = 0,
    DL_Z100_ARMED   = 1,
    DL_Z100_TIMING  = 2,
    DL_Z100_DONE    = 3
};

enum {
    DL_ITEM_HERO_A      = 0,
    DL_ITEM_HERO_B      = 1,
    DL_ITEM_HERO_C      = 2,
    DL_ITEM_NEXT_PAGE   = 3,
    DL_ITEM_RESET_PEAKS = 4,
    DL_ITEM_TOGGLE_HUD  = 5,
    DL_ITEM_DROP_MARKER = 6,
    DL_ITEM_RUN_PROBE   = 7,
    DL_ITEM_COUNT       = 8
};

typedef struct {
    /* User / UI controls */
    volatile long page;              /* 0..3 active gauge page on IHU + DIM */
    volatile long demo_mode;         /* 0 = Strict Live on Car, 1 = Force Demo */
    volatile long media_focus;       /* 1 = Claim Entertainment focus for DIM Menu */
    volatile long dim_hud_overlay;   /* 0 = Dormant (safe), 1 = Tear-free 640x480 DTD1 HUD */

    /* Hardware & bus status */
    volatile long real_wince;        /* 1 on real WinCE 7 IHU, 0 on desktop preview */
    volatile long shcore_ok;         /* 0 = init, 1 = LIVE 0xE80AF000, 2 = bench */
    volatile long carstat_ok;        /* bit0 = CarStat, bit1 = CarSignal, bit2 = GNSS */
    volatile long aps_ok;            /* 1 = AppSettingLib.dll shared memory bound */
    volatile long media_owned;       /* 1 = Entertainment audio focus granted */
    volatile long dim_connected;     /* 1 = QIVIBuiltInDIM bound in IVIExtension.dll */
    volatile long dim_hud_active;    /* 1 = DTD1 center cluster plane acquired */
    volatile long probe_state;       /* 0 = idle, 1 = dumping, 2 = saved USB, 3 = local */
    volatile long probe_snap_cnt;    /* Count of 4 KB SHCORE + APS snapshots written */

    /* 1. Live 66 Hz SHCORE 0xE80AF380 Powertrain & Mechanical Power */
    volatile long rpm;               /* Engine RPM (0..7500) */
    volatile long torque_nm;         /* Crankshaft Torque Nm (-120..500) */
    volatile long peak_torque_nm;    /* Session peak Crank Torque Nm */
    volatile long power_hp;          /* Live mechanical crankshaft power HP */
    volatile long power_kw_x10;      /* Live mechanical crankshaft power (0.1 kW) */
    volatile long peak_power_hp;     /* Session peak mechanical HP */
    volatile long peak_power_kw_x10; /* Session peak mechanical power (0.1 kW) */
    volatile long shaft_raw;         /* Propulsion shaft speed raw */
    volatile long in_drive;          /* 0 = P/N, 1 = Drive */
    volatile long t8_mode;           /* DL_T8_* real-time propulsion mode */

    /* 2. Performance: Speed, Auto 0-100 Timer, 2-Axis G-Meter & GNSS Trip */
    volatile long speed_kmh;         /* Live vehicle speed km/h */
    volatile long top_speed_kmh;     /* Session top speed km/h */
    volatile long heading_deg10;     /* Compass heading 0..3599 (0.1 deg) */
    volatile long accel_mg;          /* Longitudinal accel (+)/braking (-) milli-g */
    volatile long lat_g_mg;          /* Lateral cornering milli-g (speed x yaw rate) */
    volatile long peak_g_mg;         /* Session peak combined G vector milli-g */
    volatile long z100_state;        /* DL_Z100_WAIT / ARMED / TIMING / DONE */
    volatile long z100_ms;           /* Current / last 0-100 km/h (0-60 mph) time ms */
    volatile long best_z100_ms;      /* Session best 0-100 run ms (0 = none yet) */
    volatile long trip_dist_m;       /* Precision GNSS trip distance in meters */
    volatile long gps_fixes;         /* Count of GNSS fixes received */

    /* 3. Live QtVictoriaIF + AppSettingLib (APS) Range, Fuel, Cabin & Chassis */
    volatile long range_km;          /* Distance To Empty (DTE) km/mi */
    volatile long range_unit;        /* 0 = km, 1 = miles */
    volatile long fuel_now_raw;      /* Instant fuel/energy consumption */
    volatile long fuel_avg_raw;      /* Average fuel/energy consumption */
    volatile long speed_avg_kmh;     /* Trip average speed km/h */
    volatile long tank_liters;       /* Fuel tank capacity L from APS CarConfig */
    volatile long polestar_lv;       /* Polestar level byte from APS CarConfig */
    volatile long power_mode;        /* 8585 Power/Usage mode from CarSignal */
    volatile long climate_raw;       /* CarSignal A899 climate sensor (0.1 C) */
    volatile long driver_temp_raw;   /* APS UserData driver temp setpoint */
    volatile long doors_mask;        /* Packed 5 doors + sunroof nibbles */
    volatile long open_doors_cnt;    /* Number of open doors/tailgate/roof (0..6) */
    volatile long tyres_packed;      /* Packed 4 tyre status bytes */
    volatile long aps_tyre_kpa;      /* APS tyre pressure kPa if fitted (<252), else DL_UNSET */
    volatile long day_night;         /* 0 = night, 1 = day */
    volatile long illum_level;       /* 0..15 cluster/symbol illumination */
    volatile long speed_updates;     /* Count of QVICIFCarStat callbacks */

    /* 4. Native DIM <-> IHU Interaction Counters */
    volatile long dim_req_cnt;       /* notifyGetAppItemInfo requests from DIM */
    volatile long dim_sel_cnt;       /* notifySelectAppItem wheel clicks from DIM -> IHU */
    volatile long dim_last_item;     /* Last DIM item ID clicked on steering wheel */
    volatile long dim_push_cnt;      /* Menu + SoundArea updates pushed IHU -> DIM */
    volatile long wheel_key_cnt;     /* Steering-wheel media Next/Prev/Play key events */
    volatile long marker_cnt;        /* Telemetry snapshots saved to USB / CSV */
} DimLinkState;

extern DimLinkState g_dl;

void dim_bridge_init(const wchar_t *base_dir);
void dim_bridge_gui_tick(void);
void dim_bridge_shutdown(void);

/* UI / DIM / Steering-Wheel actions */
void dim_bridge_next_page(void);
void dim_bridge_prev_page(void);
void dim_bridge_set_page(int p);
void dim_bridge_reset_peaks(void);
void dim_bridge_toggle_demo(void);
void dim_bridge_toggle_media_focus(void);
void dim_bridge_toggle_hud(void);
void dim_bridge_drop_marker(const char *source_tag);
void dim_bridge_trigger_probe(void);
void dim_bridge_on_dim_select(unsigned int item_id);
void dim_bridge_on_wheel_key(int key_code);

/* Formats the 8 native DIM menu rows & 4 SoundArea lines + writes fresh 160x160 BMP */
void dim_bridge_format_menu_row(unsigned int idx, wchar_t *out, int max_chars);
int  dim_bridge_build_sound_area(wchar_t *line0, wchar_t *line1, wchar_t *line2,
                                 wchar_t *line3, wchar_t *bmp_path);

#ifdef __cplusplus
}
#endif
