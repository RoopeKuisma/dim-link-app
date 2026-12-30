/* SPDX-License-Identifier: GPL-3.0-or-later
 * DIM Link v0.2.2 — Live SHCORE + QtVictoriaIF + Raw-0x8001 VCM DoIP Telemetry,
 *                   Tear-Free DIM HUD, Media Audio Focus & Multi-Packet USB Dumper
 */
#pragma once
#include <ihu/ihu.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DL_UNSET (-9999)

enum {
    DL_PAGE_POWERTRAIN = 0,
    DL_PAGE_RANGE_TRIP = 1,
    DL_PAGE_CABIN_TYRE = 2,
    DL_PAGE_EXT_BRIDGE = 3,
    DL_PAGE_COUNT      = 4
};

enum {
    DL_ITEM_HERO_A      = 0,
    DL_ITEM_HERO_B      = 1,
    DL_ITEM_HERO_C      = 2,
    DL_ITEM_NEXT_PAGE   = 3,
    DL_ITEM_DROP_MARKER = 4,
    DL_ITEM_TOGGLE_HUD  = 5,
    DL_ITEM_RUN_PROBE   = 6,
    DL_ITEM_LINK_STATUS = 7,
    DL_ITEM_COUNT       = 8
};

typedef struct {
    /* User / UI controls */
    volatile long page;            /* 0..3 active gauge page on IHU + DIM */
    volatile long demo_mode;       /* 0 = Strict Live on Car (Demo only on PC), 1 = Force Demo */
    volatile long media_focus;     /* 1 = Claim QVICIFResourceStat Entertainment for DIM Menu */
    volatile long dim_hud_overlay; /* 0 = Dormant (safe), 1 = Tear-free 640x480 DTD1 HUD ON */
    volatile long doip_poll_en;    /* 1 = Polite raw-0x8001 UDS 0x22 background poller ON */

    /* Hardware link status */
    volatile long real_wince;      /* 1 on real WinCE 7 IHU, 0 on desktop preview */
    volatile long shcore_ok;       /* 0 = init, 1 = LIVE 0xE80AF000, 2 = bench/unmapped */
    volatile long carstat_ok;      /* bit0 = QVICIFCarStat, bit1 = QVICIFCarSignal */
    volatile long media_owned;     /* 1 = Entertainment audio focus granted by QtArbiter/AMM */
    volatile long dim_connected;   /* 1 = QIVIBuiltInDIM bound in IVIExtension.dll */
    volatile long dim_hud_active;  /* 1 = DTD1 center cluster plane acquired */
    volatile long probe_state;     /* 0 = idle, 1 = dumping, 2 = saved USB, 3 = saved local */
    volatile long probe_snap_cnt;  /* Count of 4 KB SHCORE snapshots written to USB */
    volatile long vcm_exp_state;   /* 0 = idle, 1 = running, 2 = UDS 0x62!, 3 = report saved, 4 = not parked, 5 = err */
    volatile long raw_doip_state;  /* 0 = probing, 1 = 0x8002 ACK only, 2 = LIVE 0x62!, 3 = offline */
    volatile long raw_doip_rx_cnt; /* Count of UDS 0x62 frames decoded via raw-0x8001 DoIP */
    volatile long raw_doip_sa;     /* Active DoIP Source Address (e.g. 0x0E80, 0x0E81, 0x1201) */
    volatile long apix_50000_open; /* 1 if 198.18.24.1:50000 SOME/IP reachable */
    volatile long udp_rx_cnt;      /* Optional UDP :55555 external CAN/DIM bridge packets */

    /* 1. Live SHCORE 0xE80AF380 (66 Hz on Car, Zero DoIP!) */
    volatile long rpm;             /* Engine RPM (0..7500) */
    volatile long torque_nm;       /* Crank Torque Nm (-120..500) */
    volatile long peak_torque_nm;  /* Session peak Crank Torque Nm */
    volatile long shaft_raw;       /* Propulsion shaft speed raw */
    volatile long in_drive;        /* 0 = P/N, 1 = Drive */

    /* 2. Live QtVictoriaIF (QVICIFCarStat + QVICIFCarSignal, Zero DoIP!) */
    volatile long speed_kmh;       /* Live vehicle speed km/h */
    volatile long heading_deg10;   /* Compass heading 0..3599 (0.1 deg) */
    volatile long accel_mg;        /* Longitudinal accel/braking milli-g */
    volatile long range_km;        /* Distance To Empty (DTE) km/mi */
    volatile long range_unit;      /* 0 = km, 1 = miles */
    volatile long fuel_now_raw;    /* Instant fuel/energy consumption raw */
    volatile long fuel_avg_raw;    /* Average fuel/energy consumption raw */
    volatile long speed_avg_kmh;   /* Trip average speed */
    volatile long climate_raw;     /* 16-bit A899 climate air temp raw */
    volatile long doors_mask;      /* Packed 5 doors + sunroof nibbles */
    volatile long tyres_packed;    /* Packed 4 tyre status/pressure bytes */
    volatile long day_night;       /* 0 = night, 1 = day */
    volatile long illum_level;     /* 0..15 cluster/symbol illumination */
    volatile long speed_updates;   /* Count of QVICIFCarStat callbacks */

    /* 3. Live Raw-0x8001 VCM DoIP UDS 0x22 + Optional UDP :55555 Bridge Channels
     *    Strictly DL_UNSET (-9999 -> "--") until a real packet arrives! */
    volatile long coolant_c;       /* Coolant Temp C (0x1630: 0xF405) */
    volatile long oil_temp_c;      /* Engine Oil Temp C (0x1630: 0xD9DC / 0xF45C) */
    volatile long oil_press_kpa;   /* Engine Oil Pressure kPa (0x1630: 0xEF4E) */
    volatile long boost_bar_x100;  /* Manifold Boost bar * 100 (0x1630: 0x033E / 0xF40B) */
    volatile long batt_12v_mv;     /* 12V Supply mV (0x1630: 0xF442) */
    volatile long hv_soc_x10;      /* T8 HV Battery SoC % * 10 (0x1635: 0x4801 / 0x1630: 0xF45B) */
    volatile long hv_volt_v;       /* T8 HV Pack Voltage V (0x1635: 0x4803) */
    volatile long hv_curr_x10;     /* T8 HV Pack Current 0.1 A (0x1635: 0x4802) */
    volatile long gear;            /* Transmission gear 1..8 (0x1632: 0xDA85) */
    volatile long atf_temp_c;      /* Transmission ATF Temp C (0x1632: 0xDA3B) */
    volatile long dim_odo_km;      /* Real DIM Odometer km (0x1801: 0xDD01) */

    /* 4. Native DIM <-> IHU Interaction Counters */
    volatile long dim_req_cnt;     /* notifyGetAppItemInfo requests from DIM */
    volatile long dim_sel_cnt;     /* notifySelectAppItem wheel clicks from DIM -> IHU */
    volatile long dim_last_item;   /* Last DIM item ID clicked on steering wheel (-1 = none) */
    volatile long dim_push_cnt;    /* Menu + SoundArea updates pushed IHU -> DIM */
    volatile long wheel_key_cnt;   /* Steering-wheel media Next/Prev/Play key events */
    volatile long marker_cnt;      /* Telemetry snapshots saved to USB / CSV */
} DimLinkState;

extern DimLinkState g_dl;

void dim_bridge_init(const wchar_t *base_dir);
void dim_bridge_gui_tick(void);
void dim_bridge_shutdown(void);

/* UI / DIM / Steering-Wheel actions */
void dim_bridge_next_page(void);
void dim_bridge_prev_page(void);
void dim_bridge_set_page(int p);
void dim_bridge_toggle_demo(void);
void dim_bridge_toggle_media_focus(void);
void dim_bridge_toggle_hud(void);
void dim_bridge_drop_marker(const char *source_tag);
void dim_bridge_trigger_probe(void);
void dim_bridge_trigger_vcm_exp(void);
void dim_bridge_on_dim_select(unsigned int item_id);
void dim_bridge_on_wheel_key(int key_code);

/* Formats the 8 native DIM menu rows & 4 SoundArea lines + writes fresh 160x160 BMP */
void dim_bridge_format_menu_row(unsigned int idx, wchar_t *out, int max_chars);
int  dim_bridge_build_sound_area(wchar_t *line0, wchar_t *line1, wchar_t *line2,
                                 wchar_t *line3, wchar_t *bmp_path);

#ifdef __cplusplus
}
#endif
