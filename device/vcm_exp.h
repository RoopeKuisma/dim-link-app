/* SPDX-License-Identifier: MIT
 * DIM Link v0.2.2 — Read-Only Multi-Packet Raw-0x8001 DoIP Probe & Live UDS 0x22 Poller
 */
#pragma once
#include <ihu/ihu.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    VCM_EXP_IDLE         = 0,
    VCM_EXP_RUNNING      = 1,
    VCM_EXP_ANS_UDS      = 2, /* VCM routed UDS 0x22 and returned 0x62! */
    VCM_EXP_DONE_REPORT  = 3, /* Multi-packet diagnostic trace saved to USB */
    VCM_EXP_REFUSED_PARK = 4, /* Safety gate: car must be parked */
    VCM_EXP_ERR          = 5  /* Winsock unavailable */
};

enum {
    RAW_DOIP_PROBING  = 0,
    RAW_DOIP_ACK_ONLY = 1, /* 0x8002 Positive ACK received, 0x62 not delivered to socket */
    RAW_DOIP_LIVE_62  = 2, /* Live UDS 0x62 telemetry active! */
    RAW_DOIP_OFFLINE  = 3  /* Unreachable or politely paused */
};

void vcm_exp_run_now(const wchar_t *base_dir);
void vcm_raw_poll_step(DWORD now);
void vcm_raw_poller_close(void);
void vcm_raw_poller_reset(void);

#ifdef __cplusplus
}
#endif
