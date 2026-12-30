/* SPDX-License-Identifier: MIT
 * DIM Link v0.2.2 — Multi-Packet Raw-0x8001 VCM DoIP Stream Probe & Live UDS 0x22 Poller
 *
 * Built on the v0.2.1 vehicle diagnostic trace (`vcm_experiment.txt`):
 *   - `198.18.32.1:13400` closes silent connections in ~8 ms and rejects 0x0005,
 *     BUT sending raw DoIP `0x8001` (zero `0x0005`) immediately at `0 ms` after
 *     `connect()` returned `0x8002` Positive Routing ACK (`16 30 0E 80 00`) in 4 ms!
 *   - `v0.2.1` called `recv()` only once and closed at 4 ms before ECM could reply
 *     with the second DoIP packet (`0x8001` containing `62 <DID> <data>`).
 *   - `v0.2.2` implements a full TCP stream DoIP framer (`vcm_drain_frames`) that:
 *       1. Sends `0x8001` immediately (`0 ms` delay) upon TCP connect.
 *       2. Continuously parses concatenated or multi-packet DoIP frames (`0x8002` ACK,
 *          `0x8003` NACK, `0x0007`->`0x0008` Alive Check, `7F 22 78` ResponsePending,
 *          and `0x8001` UDS `0x62`/`0x7F`) for up to 380 ms (800 ms on `0x78`).
 *       3. Tests same-socket reuse across ECM (`0x1630`), TCM (`0x1632`), BECM (`0x1635`),
 *          and DIM (`0x1801`), plus alternate Source Addresses (`0x0E80`, `0x0E81`,
 *          `0x0E00`, `0x1201`) in case VCM routes `0x0E80` replies to UGW's socket.
 *       4. Provides a polite, strictly read-only (`0x22`) background poller that reuses
 *          open sockets when supported and halts socket churn automatically if `0x62`
 *          is not delivered after checking all 4 SAs.
 */
#include <ihu/ihu.h>
#include "vcm_exp.h"
#include "dim_bridge.h"

#define VCM_IP_BE      0x012012C6u /* 198.18.32.1 in network byte order */
#define VCM_PORT_BE    0x5834u     /* htons(13400) */
#define INVALID_SOCK_U (~0u)
#define FIONBIO_U      0x8004667Eu
#define MIB_TCP_ESTAB  5u

static int s_puts(char *d, int cap, int p, const char *s) {
    while (*s && p + 1 < cap) d[p++] = *s++;
    d[p] = 0;
    return p;
}
static int s_puti(char *d, int cap, int p, long v) {
    char t[16]; int n = 0;
    if (v < 0) { if (p + 1 < cap) d[p++] = '-'; v = -v; }
    if (v == 0) { if (p + 1 < cap) d[p++] = '0'; d[p] = 0; return p; }
    while (v > 0 && n < 14) { t[n++] = (char)('0' + (v % 10)); v /= 10; }
    while (n > 0 && p + 1 < cap) d[p++] = t[--n];
    d[p] = 0;
    return p;
}
static int s_puthex(char *d, int cap, int p, unsigned v, int dig) {
    static const char hx[] = "0123456789ABCDEF";
    for (int i = dig - 1; i >= 0; --i) {
        if (p + 1 < cap) d[p++] = hx[(v >> (i * 4)) & 0xFu];
    }
    d[p] = 0;
    return p;
}
static int s_putbytes(char *d, int cap, int p, const BYTE *b, int n) {
    int lim = n > 40 ? 40 : n;
    for (int i = 0; i < lim; ++i) {
        p = s_puthex(d, cap, p, b[i], 2);
        p = s_puts(d, cap, p, " ");
    }
    if (n > lim) p = s_puts(d, cap, p, "...");
    return p;
}

static int pick_usb_dir(const wchar_t *base_dir, wchar_t *out_dir) {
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
    wsprintfW(out_dir, L"%sdata", base_dir);
    CreateDirectoryW(out_dir, 0);
    return 0;
}

/* ---- Winsock2 dynamic table ---- */
typedef struct { WORD v, hv; char pad[408]; } WsaDataV;
typedef struct { short fam; unsigned short port; unsigned int addr; char zero[8]; } SockAddrV;
typedef struct { unsigned int cnt; unsigned int arr[1]; } FdSetV;
typedef struct { long sec, usec; } TimeValV;

static struct {
    int            ok;
    int          (*startup)(WORD, WsaDataV *);
    int          (*err)(void);
    unsigned int (*socket)(int, int, int);
    int          (*close)(unsigned int);
    int          (*shutdown)(unsigned int, int);
    int          (*connect)(unsigned int, const SockAddrV *, int);
    int          (*send)(unsigned int, const void *, int, int);
    int          (*recv)(unsigned int, void *, int, int);
    int          (*select)(int, FdSetV *, FdSetV *, FdSetV *, const TimeValV *);
    int          (*ioctl)(unsigned int, DWORD, unsigned *);
    int          (*getopt)(unsigned int, int, int, void *, int *);
} vws;

static int vws_init(void) {
    if (vws.ok) return vws.ok > 0;
    vws.ok = -1;
    HANDLE m = LoadLibraryW(L"WS2.dll");
    if (!m) return 0;
    vws.startup  = (int (*)(WORD, WsaDataV *))GetProcAddressW(m, L"WSAStartup");
    vws.err      = (int (*)(void))GetProcAddressW(m, L"WSAGetLastError");
    vws.socket   = (unsigned int (*)(int, int, int))GetProcAddressW(m, L"socket");
    vws.close    = (int (*)(unsigned int))GetProcAddressW(m, L"closesocket");
    vws.shutdown = (int (*)(unsigned int, int))GetProcAddressW(m, L"shutdown");
    vws.connect  = (int (*)(unsigned int, const SockAddrV *, int))GetProcAddressW(m, L"connect");
    vws.send     = (int (*)(unsigned int, const void *, int, int))GetProcAddressW(m, L"send");
    vws.recv     = (int (*)(unsigned int, void *, int, int))GetProcAddressW(m, L"recv");
    vws.select   = (int (*)(int, FdSetV *, FdSetV *, FdSetV *, const TimeValV *))GetProcAddressW(m, L"select");
    vws.ioctl    = (int (*)(unsigned int, DWORD, unsigned *))GetProcAddressW(m, L"ioctlsocket");
    vws.getopt   = (int (*)(unsigned int, int, int, void *, int *))GetProcAddressW(m, L"getsockopt");
    if (!vws.startup || !vws.err || !vws.socket || !vws.close || !vws.shutdown ||
        !vws.connect || !vws.send || !vws.recv || !vws.select || !vws.ioctl || !vws.getopt)
        return 0;
    WsaDataV d; memset(&d, 0, sizeof d);
    if (vws.startup(0x0202, &d) != 0) return 0;
    vws.ok = 1;
    return 1;
}

/* ---- Read-only iphlpapi.dll TCP table count ---- */
typedef struct {
    DWORD state, local_addr, local_port, remote_addr, remote_port;
} MibTcpRow;

typedef struct {
    DWORD     num_entries;
    MibTcpRow table[256];
} MibTcpTableBuf;

static int read_vcm_estab_count(void) {
    static MibTcpTableBuf buf;
    HANDLE m = LoadLibraryW(L"iphlpapi.dll");
    if (!m) return -1;
    DWORD (*get_tcp)(MibTcpTableBuf *, DWORD *, BOOL) =
        (DWORD (*)(MibTcpTableBuf *, DWORD *, BOOL))GetProcAddressW(m, L"GetTcpTable");
    if (!get_tcp) return -1;
    DWORD sz = sizeof buf;
    if (get_tcp(&buf, &sz, 0) != 0) return -1;
    int cnt = 0;
    unsigned lim = buf.num_entries > 256u ? 256u : buf.num_entries;
    for (unsigned i = 0; i < lim; ++i) {
        MibTcpRow *r = &buf.table[i];
        if (r->remote_addr == VCM_IP_BE && (r->remote_port & 0xFFFFu) == VCM_PORT_BE &&
            r->state == MIB_TCP_ESTAB) {
            cnt++;
        }
    }
    return cnt;
}

static const SockAddrV g_vcm_sa = { 2, VCM_PORT_BE, VCM_IP_BE, { 0 } };

static int vcm_tcp_open(unsigned int *out_sock, int timeout_ms) {
    *out_sock = INVALID_SOCK_U;
    unsigned int s = vws.socket(2, 1, 6);
    if (s == INVALID_SOCK_U) return vws.err();
    unsigned nb = 1;
    vws.ioctl(s, FIONBIO_U, &nb);
    int e = vws.connect(s, &g_vcm_sa, sizeof g_vcm_sa) ? vws.err() : 0;
    if (e == 10035) {
        FdSetV wf = { 1, { s } }, ef = { 1, { s } };
        TimeValV tv = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
        int r = vws.select(0, 0, &wf, &ef, &tv);
        if (r <= 0) e = 10060;
        else {
            int so_err = 0, optlen = sizeof so_err;
            if (vws.getopt(s, 0xFFFF, 0x1007, &so_err, &optlen) != 0) e = 10061;
            else if (so_err != 0) e = so_err;
            else if (ef.cnt != 0 && wf.cnt == 0) e = 10061;
            else e = 0;
        }
    }
    if (e != 0) {
        vws.close(s);
        return e;
    }
    *out_sock = s;
    return 0;
}

static void vcm_tcp_close(unsigned int s) {
    if (s == INVALID_SOCK_U) return;
    vws.shutdown(s, 1);
    vws.close(s);
}

static int vcm_recv_step(unsigned int s, BYTE *buf, int cap, int wait_ms, int *out_err) {
    *out_err = 0;
    FdSetV rf = { 1, { s } };
    TimeValV tv = { wait_ms / 1000, (wait_ms % 1000) * 1000 };
    int r = vws.select(0, &rf, 0, 0, &tv);
    if (r == 0) return 0;
    if (r < 0) { *out_err = vws.err(); return -2; }
    int n = vws.recv(s, buf, cap, 0);
    if (n > 0) return n;
    if (n == 0) return -1;
    int e = vws.err();
    if (e == 10035) return 0;
    *out_err = e;
    return -2;
}

static int send_raw_8001_22(unsigned int s, unsigned sa, unsigned ta, unsigned did) {
    BYTE pkt[15] = {
        0x02, 0xFD, 0x80, 0x01, 0x00, 0x00, 0x00, 0x07,
        (BYTE)(sa >> 8),  (BYTE)(sa & 0xFFu),
        (BYTE)(ta >> 8),  (BYTE)(ta & 0xFFu),
        0x22,
        (BYTE)(did >> 8), (BYTE)(did & 0xFFu)
    };
    return vws.send(s, pkt, sizeof pkt, 0) == (int)sizeof(pkt);
}

static int send_alive_0008(unsigned int s, unsigned sa) {
    BYTE pkt[10] = {
        0x02, 0xFD, 0x00, 0x08, 0x00, 0x00, 0x00, 0x02,
        (BYTE)(sa >> 8), (BYTE)(sa & 0xFFu)
    };
    return vws.send(s, pkt, sizeof pkt, 0) == (int)sizeof(pkt);
}

/* ---- Volvo SPA T8 + WWH-OBD Read-Only UDS 0x62 Decoder ---- */
static void decode_uds_62(unsigned src_ecu, const BYTE *uds, int uds_len) {
    (void)src_ecu;
    if (uds_len < 3 || uds[0] != 0x62 || g_dl.demo_mode) return;
    unsigned did  = ((unsigned)uds[1] << 8) | uds[2];
    const BYTE *d = uds + 3;
    int dlen      = uds_len - 3;

    switch (did) {
        case 0xF405: /* ECM Coolant Temp (1B: raw - 40 C) */
            if (dlen >= 1) g_dl.coolant_c = (long)d[0] - 40L;
            break;

        case 0xD9DC: /* ECM Volvo SPA Engine Oil Temp (2B BE: 0.1 K or 0.1 C) */
            if (dlen >= 2) {
                int u = ((int)d[0] << 8) | d[1];
                short s = (short)u;
                if (u >= 2200 && u <= 5000) g_dl.oil_temp_c = (u - 2731) / 10;
                else if (s >= -400 && s <= 2000) g_dl.oil_temp_c = s / 10;
            }
            break;

        case 0xF45C: /* ECM WWH-OBD Engine Oil Temp (1B: raw - 40 C) */
            if (dlen >= 1) g_dl.oil_temp_c = (long)d[0] - 40L;
            break;

        case 0xEF4E: /* ECM Volvo SPA Oil Pressure (2B BE: 0.1 kPa) */
            if (dlen >= 2) g_dl.oil_press_kpa = (long)(((int)d[0] << 8) | d[1]) / 10L;
            break;

        case 0x033E: /* ECM Volvo SPA Boost / Intake Pressure (2B BE: raw/128 kPa abs) */
            if (dlen >= 2) {
                long raw = (long)(((unsigned)d[0] << 8) | d[1]);
                g_dl.boost_bar_x100 = ((raw * 100L) / 128L - 10130L) / 100L;
            }
            break;

        case 0xF40B: /* ECM WWH-OBD Intake Manifold Absolute Pressure (1B: kPa -> 0.01 bar) */
            if (dlen >= 1) g_dl.boost_bar_x100 = (long)d[0] - 101L;
            break;

        case 0xF442: /* ECM WWH-OBD 12V Control Module Supply (2B BE: mV) */
            if (dlen >= 2) g_dl.batt_12v_mv = (long)(((unsigned)d[0] << 8) | d[1]);
            break;

        case 0xF45B: /* ECM WWH-OBD Hybrid Battery Remaining Charge (1B: 0..255 -> 0.1%) */
            if (dlen >= 1) g_dl.hv_soc_x10 = ((long)d[0] * 1000L) / 255L;
            break;

        case 0x4801: /* BECM T8 HV Battery SoC (2B BE) */
            if (dlen >= 2) {
                long raw = (long)(((unsigned)d[0] << 8) | d[1]);
                long soc10 = raw / 50L;
                if (soc10 >= 0 && soc10 <= 1000) g_dl.hv_soc_x10 = soc10;
            }
            break;

        case 0x4802: /* BECM T8 HV Pack Current (2B BE signed) */
            if (dlen >= 2) {
                short s = (short)(((unsigned)d[0] << 8) | d[1]);
                g_dl.hv_curr_x10 = ((long)s * 2L) / 10L;
            }
            break;

        case 0x4803: /* BECM T8 HV Pack Voltage (2B BE) */
            if (dlen >= 2) g_dl.hv_volt_v = (long)(((unsigned)d[0] << 8) | d[1]);
            break;

        case 0xDA85: /* TCM Gear (2B: d[1] = 1..8) */
            if (dlen >= 2 && d[1] <= 8u) g_dl.gear = (long)d[1];
            break;

        case 0xDA3B: /* TCM ATF Temp (2B BE signed) */
            if (dlen >= 2) {
                short s = (short)(((unsigned)d[0] << 8) | d[1]);
                if (s >= -50 && s <= 220) g_dl.atf_temp_c = (long)s;
            }
            break;

        case 0xDD01: /* DIM Odometer (3B BE km) */
            if (dlen >= 3) {
                g_dl.dim_odo_km = ((long)d[0] << 16) | ((long)d[1] << 8) | (long)d[2];
            }
            break;

        default:
            break;
    }

    g_dl.raw_doip_rx_cnt++;
    g_dl.raw_doip_state = RAW_DOIP_LIVE_62;
}

typedef struct {
    int   pkt_cnt;
    int   got_ack_8002;
    int   nack_8003;
    int   got_uds_62;
    int   uds_nrc;
    int   sock_closed; /* 0 = open, 1 = FIN, 2 = RST/garbled */
    int   wsa_err;
    DWORD ack_ms;
    DWORD uds_ms;
    DWORD close_ms;
} DoipDrainResult;

/* Multi-packet TCP stream DoIP reader: keeps reading past `0x8002` ACK until `0x62`,
 * terminal `0x7F`, `0x8003` NACK, TCP FIN/RST, or `max_wait_ms`! */
static void vcm_drain_frames(unsigned int s, unsigned sa, DWORD max_wait_ms,
                             int pulse_alive_5ms, char *rep, int cap, int *io_p,
                             DoipDrainResult *res) {
    BYTE stream[512];
    int  have = 0;
    memset(res, 0, sizeof *res);
    res->nack_8003 = -1;
    res->uds_nrc   = -1;

    DWORD t0         = GetTickCount();
    DWORD deadline   = t0 + max_wait_ms;
    DWORD last_alive = t0;

    for (;;) {
        while (have >= 8) {
            DWORD dt = GetTickCount() - t0;
            if ((stream[0] ^ stream[1]) != 0xFFu || stream[4] != 0 || stream[5] != 0) {
                if (rep && io_p) {
                    int p = *io_p;
                    p = s_puts(rep, cap, p, "      garbled @ ");
                    p = s_puti(rep, cap, p, (long)dt);
                    p = s_puts(rep, cap, p, " ms: ");
                    p = s_putbytes(rep, cap, p, stream, have);
                    *io_p = s_puts(rep, cap, p, "\r\n");
                }
                res->sock_closed = 2;
                res->close_ms    = dt;
                return;
            }
            unsigned ptype = ((unsigned)stream[2] << 8) | stream[3];
            unsigned plen  = ((unsigned)stream[6] << 8) | stream[7];
            if (plen > 240u) {
                res->sock_closed = 2;
                res->close_ms    = dt;
                return;
            }
            if ((unsigned)have < 8u + plen) break; /* Wait for remaining TCP bytes */

            int tot = 8 + (int)plen;
            res->pkt_cnt++;

            if (rep && io_p) {
                int p = *io_p;
                p = s_puts(rep, cap, p, "      pkt#");
                p = s_puti(rep, cap, p, res->pkt_cnt);
                p = s_puts(rep, cap, p, " @ ");
                p = s_puti(rep, cap, p, (long)dt);
                p = s_puts(rep, cap, p, " ms [0x");
                p = s_puthex(rep, cap, p, ptype, 4);
                p = s_puts(rep, cap, p, " len=");
                p = s_puti(rep, cap, p, (long)plen);
                p = s_puts(rep, cap, p, "]: ");
                p = s_putbytes(rep, cap, p, stream, tot);
                *io_p = s_puts(rep, cap, p, "\r\n");
            }

            int done_now = 0;
            if (ptype == 0x0007u) {
                send_alive_0008(s, sa);
            } else if (ptype == 0x8002u) {
                if (plen >= 5u && stream[12] == 0x00u) {
                    res->got_ack_8002 = 1;
                    res->ack_ms       = dt;
                }
            } else if (ptype == 0x8003u) {
                res->nack_8003 = (plen >= 5u) ? (int)stream[12] : 0xFF;
                done_now = 1;
            } else if (ptype == 0x8001u && plen >= 5u) {
                unsigned src_ecu = ((unsigned)stream[8] << 8) | stream[9];
                const BYTE *uds  = stream + 12;
                int uds_len      = (int)plen - 4;
                if (uds_len >= 3 && uds[0] == 0x7Fu && uds[1] == 0x22u) {
                    if (uds[2] == 0x78u) {
                        /* UDS ResponsePending: extend wait window */
                        deadline = GetTickCount() + 800u;
                    } else {
                        res->uds_nrc = (int)uds[2];
                        res->uds_ms  = dt;
                        done_now     = 1;
                    }
                } else if (uds_len >= 3 && uds[0] == 0x62u) {
                    decode_uds_62(src_ecu, uds, uds_len);
                    res->got_uds_62 = 1;
                    res->uds_ms     = dt;
                    done_now        = 1;
                }
            }

            for (int k = tot; k < have; ++k) stream[k - tot] = stream[k];
            have -= tot;

            if (done_now) return;
        }

        DWORD now = GetTickCount();
        if (now >= deadline) {
            if (rep && io_p) {
                int p = *io_p;
                p = s_puts(rep, cap, p, "      hold @ ");
                p = s_puti(rep, cap, p, (long)(now - t0));
                *io_p = s_puts(rep, cap, p, " ms: SOCKET STILL OPEN (timeout reached)\r\n");
            }
            return;
        }

        if (pulse_alive_5ms && (now - last_alive >= 5u)) {
            send_alive_0008(s, sa);
            last_alive = now;
        }

        DWORD rem   = deadline - now;
        int wait_ms = (int)(rem > 25u ? 25u : rem);
        if (pulse_alive_5ms && wait_ms > 5) wait_ms = 5;

        int werr = 0;
        int room = (int)sizeof(stream) - have;
        if (room <= 0) return;
        int n = vcm_recv_step(s, stream + have, room, wait_ms, &werr);
        if (n > 0) {
            have += n;
        } else if (n == -1) {
            res->sock_closed = 1;
            res->close_ms    = GetTickCount() - t0;
            if (rep && io_p) {
                int p = *io_p;
                p = s_puts(rep, cap, p, "      closed @ ");
                p = s_puti(rep, cap, p, (long)res->close_ms);
                *io_p = s_puts(rep, cap, p, " ms: CLOSED BY PEER (TCP FIN)\r\n");
            }
            return;
        } else if (n == -2) {
            res->sock_closed = 2;
            res->wsa_err     = werr;
            res->close_ms    = GetTickCount() - t0;
            if (rep && io_p) {
                int p = *io_p;
                p = s_puts(rep, cap, p, "      closed @ ");
                p = s_puti(rep, cap, p, (long)res->close_ms);
                p = s_puts(rep, cap, p, " ms: RESET BY PEER (WSAError=");
                p = s_puti(rep, cap, p, werr);
                *io_p = s_puts(rep, cap, p, ")\r\n");
            }
            return;
        }
    }
}

/* =========================================================================
 * Polite Live Raw-0x8001 Background Poller (Runs on bridge_worker thread)
 * ========================================================================= */
typedef struct {
    unsigned short ta;
    unsigned short did;
    unsigned char  every_n; /* 1 = every pass, 8 = every 8th pass (odometer) */
} RawDidEntry;

static const RawDidEntry g_poll_dids[] = {
    { 0x1630u, 0xF405u, 1u }, /* ECM Coolant Temp C */
    { 0x1630u, 0xD9DCu, 1u }, /* ECM Volvo Oil Temp C */
    { 0x1630u, 0xF45Cu, 2u }, /* ECM OBD Oil Temp C fallback */
    { 0x1630u, 0x033Eu, 1u }, /* ECM Volvo Boost bar */
    { 0x1630u, 0xF40Bu, 1u }, /* ECM WWH-OBD MAP Boost bar */
    { 0x1632u, 0xDA85u, 1u }, /* TCM Gear 1..8 */
    { 0x1635u, 0x4801u, 2u }, /* BECM T8 HV Battery SoC */
    { 0x1630u, 0xF45Bu, 2u }, /* ECM WWH-OBD Hybrid SoC */
    { 0x1630u, 0xF442u, 4u }, /* ECM 12V Supply mV */
    { 0x1801u, 0xDD01u, 8u }, /* DIM Odometer km */
};
#define N_POLL_DIDS ((int)(sizeof(g_poll_dids) / sizeof(g_poll_dids[0])))

static const unsigned short g_cand_sas[4] = { 0x0E80u, 0x0E81u, 0x0E00u, 0x1201u };

static unsigned int g_poll_sock      = INVALID_SOCK_U;
static DWORD        g_boot_tick      = 0;
static DWORD        g_last_poll_ms   = 0;
static int          g_disc_idx       = 0;
static int          g_disc_saw_8002  = 0;
static unsigned     g_live_sa        = 0;
static int          g_poll_idx       = 0;
static unsigned     g_poll_pass      = 0;
static int          g_consec_misses  = 0;

void vcm_raw_poller_close(void) {
    if (g_poll_sock != INVALID_SOCK_U) {
        vcm_tcp_close(g_poll_sock);
        g_poll_sock = INVALID_SOCK_U;
    }
}

void vcm_raw_poller_reset(void) {
    vcm_raw_poller_close();
    g_disc_idx      = 0;
    g_disc_saw_8002 = 0;
    g_live_sa       = 0;
    g_consec_misses = 0;
    g_last_poll_ms  = 0;
    g_dl.raw_doip_state = RAW_DOIP_PROBING;
}

void vcm_raw_poll_step(DWORD now) {
    if (!g_dl.real_wince || g_dl.demo_mode || !g_dl.doip_poll_en) {
        vcm_raw_poller_close();
        return;
    }
    if (!g_boot_tick) g_boot_tick = now | 1u;
    /* Wait 1.2s after launch so UI & SHCORE settle first */
    if (now - g_boot_tick < 1200u) return;

    /* Polite stop if all 4 SAs were probed without any 0x62 delivery */
    if (g_dl.raw_doip_state == RAW_DOIP_ACK_ONLY || g_dl.raw_doip_state == RAW_DOIP_OFFLINE) {
        return;
    }

    DWORD interval = g_live_sa ? 180u : 260u;
    if (g_consec_misses >= 6) interval = 5000u; /* Polite 5s cooldown on ignition cycle */
    if (g_last_poll_ms && (now - g_last_poll_ms < interval)) return;
    g_last_poll_ms = now | 1u;

    if (!vws_init()) {
        g_dl.raw_doip_state = RAW_DOIP_OFFLINE;
        return;
    }

    /* Phase 1: Auto-discover which SA delivers 0x62 frames on our socket */
    if (!g_live_sa) {
        if (g_disc_idx >= 4) {
            g_dl.raw_doip_state = g_disc_saw_8002 ? RAW_DOIP_ACK_ONLY : RAW_DOIP_OFFLINE;
            vcm_raw_poller_close();
            return;
        }
        unsigned sa = g_cand_sas[g_disc_idx++];
        vcm_raw_poller_close();
        if (vcm_tcp_open(&g_poll_sock, 220) != 0) return;

        DoipDrainResult dr;
        if (!send_raw_8001_22(g_poll_sock, sa, 0x1630u, 0xF405u)) {
            vcm_raw_poller_close();
            return;
        }
        vcm_drain_frames(g_poll_sock, sa, 240u, 0, 0, 0, 0, &dr);
        if (dr.got_ack_8002) g_disc_saw_8002 = 1;
        if (dr.sock_closed) vcm_raw_poller_close();

        if (dr.got_uds_62 || dr.uds_nrc >= 0) {
            g_live_sa        = sa;
            g_dl.raw_doip_sa = (long)sa;
            if (dr.got_uds_62) g_dl.raw_doip_state = RAW_DOIP_LIVE_62;
            g_consec_misses  = 0;
            ihu_log(L"[raw-doip] LIVE 0x8001 return path unlocked on SA=0x%x!", sa);
        } else if (g_disc_idx >= 4) {
            g_dl.raw_doip_state = g_disc_saw_8002 ? RAW_DOIP_ACK_ONLY : RAW_DOIP_OFFLINE;
            vcm_raw_poller_close();
            ihu_log(L"[raw-doip] discovery done: state=%d (zero background churn)",
                    (int)g_dl.raw_doip_state);
        }
        return;
    }

    /* Phase 2: Round-robin read-only 0x22 polling using winning `g_live_sa` */
    const RawDidEntry *ent = 0;
    for (int tries = 0; tries < N_POLL_DIDS; ++tries) {
        const RawDidEntry *cand = &g_poll_dids[g_poll_idx];
        g_poll_idx++;
        if (g_poll_idx >= N_POLL_DIDS) {
            g_poll_idx = 0;
            g_poll_pass++;
        }
        if ((g_poll_pass % cand->every_n) == 0u) {
            ent = cand;
            break;
        }
    }
    if (!ent) ent = &g_poll_dids[0];

    if (g_poll_sock == INVALID_SOCK_U) {
        if (vcm_tcp_open(&g_poll_sock, 200) != 0) {
            g_consec_misses++;
            return;
        }
    }

    if (!send_raw_8001_22(g_poll_sock, g_live_sa, ent->ta, ent->did)) {
        vcm_raw_poller_close();
        if (vcm_tcp_open(&g_poll_sock, 200) != 0 ||
            !send_raw_8001_22(g_poll_sock, g_live_sa, ent->ta, ent->did)) {
            vcm_raw_poller_close();
            g_consec_misses++;
            return;
        }
    }

    DoipDrainResult dr;
    vcm_drain_frames(g_poll_sock, g_live_sa, 180u, 0, 0, 0, 0, &dr);
    if (dr.sock_closed) vcm_raw_poller_close();

    if (dr.got_uds_62 || dr.uds_nrc >= 0) {
        g_consec_misses = 0;
    } else {
        vcm_raw_poller_close();
        g_consec_misses++;
    }
}

/* =========================================================================
 * Definitive Parked Multi-Packet DoIP Matrix -> \UH*\dim-link\vcm_experiment.txt
 * ========================================================================= */
static void run_single_did_query(unsigned int *io_sock, unsigned sa, unsigned ta,
                                 unsigned did, const char *label, DWORD wait_ms,
                                 int pulse_alive, char *rep, int cap, int *io_p,
                                 DoipDrainResult *out_dr) {
    memset(out_dr, 0, sizeof *out_dr);
    out_dr->nack_8003 = -1;
    out_dr->uds_nrc   = -1;

    int reopened = 0;
    if (*io_sock == INVALID_SOCK_U) {
        int ce = vcm_tcp_open(io_sock, 320);
        reopened = 1;
        if (ce != 0) {
            int p = *io_p;
            p = s_puts(rep, cap, p, "    ");
            p = s_puts(rep, cap, p, label);
            p = s_puts(rep, cap, p, ": connect err=");
            p = s_puti(rep, cap, p, ce);
            *io_p = s_puts(rep, cap, p, "\r\n");
            return;
        }
    }

    /* CRITICAL: Send raw 0x8001 immediately (0 ms delay) to beat VCM's 8ms idle reaper! */
    int sent = send_raw_8001_22(*io_sock, sa, ta, did);
    int p = *io_p;
    p = s_puts(rep, cap, p, "    ");
    p = s_puts(rep, cap, p, label);
    p = s_puts(rep, cap, p, reopened ? " [new TCP, SA=0x" : " [reused TCP, SA=0x");
    p = s_puthex(rep, cap, p, sa, 4);
    p = s_puts(rep, cap, p, " -> 0x");
    p = s_puthex(rep, cap, p, ta, 4);
    p = s_puts(rep, cap, p, " 22 ");
    p = s_puthex(rep, cap, p, did, 4);
    p = s_puts(rep, cap, p, sent ? "]:\r\n" : "] SEND FAILED\r\n");
    *io_p = p;

    if (!sent) {
        vcm_tcp_close(*io_sock);
        *io_sock = INVALID_SOCK_U;
        return;
    }

    vcm_drain_frames(*io_sock, sa, wait_ms, pulse_alive, rep, cap, io_p, out_dr);
    if (out_dr->sock_closed) {
        vcm_tcp_close(*io_sock);
        *io_sock = INVALID_SOCK_U;
    }
}

static void sweep_multi_ecu_dids(unsigned int *io_sock, unsigned sa,
                                 char *rep, int cap, int *io_p, int *io_got_62) {
    static const struct { unsigned short ta, did; const char *lbl; } sweep[] = {
        { 0x1630u, 0xF40Bu, "Sweep ECM MAP/Boost (0xF40B)"   },
        { 0x1630u, 0x033Eu, "Sweep ECM Volvo Boost (0x033E)" },
        { 0x1630u, 0xD9DCu, "Sweep ECM Volvo Oil (0xD9DC)"   },
        { 0x1630u, 0xF45Cu, "Sweep ECM OBD Oil (0xF45C)"     },
        { 0x1630u, 0xF45Bu, "Sweep ECM Hybrid SoC (0xF45B)"  },
        { 0x1630u, 0xF442u, "Sweep ECM 12V Supply (0xF442)"  },
        { 0x1632u, 0xDA85u, "Sweep TCM Gear (0xDA85)"        },
        { 0x1635u, 0x4801u, "Sweep BECM HV SoC (0x4801)"     },
        { 0x1801u, 0xDD01u, "Sweep DIM Odometer (0xDD01)"    },
    };
    for (unsigned i = 0; i < sizeof(sweep) / sizeof(sweep[0]); ++i) {
        DoipDrainResult dr;
        run_single_did_query(io_sock, sa, sweep[i].ta, sweep[i].did,
                             sweep[i].lbl, 260u, 0, rep, cap, io_p, &dr);
        if (dr.got_uds_62) *io_got_62 = 1;
    }
}

void vcm_exp_run_now(const wchar_t *base_dir) {
    static char rep[16384];
    int p = 0;
    int got_uds_answer = 0;
    int saw_8002_ack   = 0;
    unsigned winning_sa = 0;

    /* Pause background poller cleanly before running parked diagnostic matrix */
    vcm_raw_poller_close();

    g_dl.vcm_exp_state = VCM_EXP_RUNNING;
    DWORD t_start = GetTickCount();

    p = s_puts(rep, sizeof rep, p,
        "=== READ-ONLY MULTI-PACKET RAW-0x8001 VCM (198.18.32.1:13400) PROBE v0.2.2 ===\r\n");
    p = s_puts(rep, sizeof rep, p, "StartTickMs: ");
    p = s_puti(rep, sizeof rep, p, (long)t_start);
    p = s_puts(rep, sizeof rep, p, "\r\n\r\n");

    if (!g_dl.demo_mode && (g_dl.in_drive != 0 || (g_dl.speed_kmh > 0))) {
        p = s_puts(rep, sizeof rep, p, "ABORTED: Car must be parked in P/N.\r\n");
        g_dl.vcm_exp_state = VCM_EXP_REFUSED_PARK;
        goto write_out;
    }

    if (!g_dl.real_wince || !vws_init()) {
        p = s_puts(rep, sizeof rep, p, "ABORTED: WS2.dll unavailable.\r\n");
        g_dl.vcm_exp_state = VCM_EXP_ERR;
        goto write_out;
    }

    /* [1] Read-only TCP table snapshot */
    {
        int estab = read_vcm_estab_count();
        p = s_puts(rep, sizeof rep, p, "[1] Existing TCP Connections to 198.18.32.1:13400 (GetTcpTable):\r\n");
        p = s_puts(rep, sizeof rep, p, "  ESTAB count = ");
        p = s_puti(rep, sizeof rep, p, estab);
        p = s_puts(rep, sizeof rep, p, "\r\n\r\n");
    }

    /* [2] Test 1: Raw 0x8001 Multi-Packet Drain with SA = 0x0E80 (0 ms send, NO 0x0005) */
    p = s_puts(rep, sizeof rep, p, "[2] Test 1 — Raw 0x8001 Multi-Packet Stream (SA=0x0E80, no 0x0005):\r\n");
    DoipDrainResult dr1a;
    memset(&dr1a, 0, sizeof dr1a);
    {
        unsigned int s = INVALID_SOCK_U;
        run_single_did_query(&s, 0x0E80u, 0x1630u, 0xF405u,
                             "1a) ECM Coolant (0xF405)", 380u, 0, rep, sizeof rep, &p, &dr1a);
        if (dr1a.got_ack_8002) saw_8002_ack = 1;
        if (dr1a.got_uds_62 || dr1a.uds_nrc >= 0) {
            if (dr1a.got_uds_62) got_uds_answer = 1;
            sweep_multi_ecu_dids(&s, 0x0E80u, rep, sizeof rep, &p, &got_uds_answer);
            if (got_uds_answer) winning_sa = 0x0E80u;
        } else {
            /* Also test 0x1801 DIM Odometer on same socket (if still open) or fresh socket */
            DoipDrainResult dr_dim;
            run_single_did_query(&s, 0x0E80u, 0x1801u, 0xDD01u,
                                 "1b) DIM Odometer (0xDD01)", 320u, 0, rep, sizeof rep, &p, &dr_dim);
            if (dr_dim.got_ack_8002) saw_8002_ack = 1;
            if (dr_dim.got_uds_62) {
                got_uds_answer = 1;
                winning_sa     = 0x0E80u;
            }
        }
        vcm_tcp_close(s);
        p = s_puts(rep, sizeof rep, p, "\r\n");
    }

    /* [3] Test 2..4: Alternate Source Addresses (0x0E81, 0x0E00, 0x1201) */
    p = s_puts(rep, sizeof rep, p, "[3] Alternate Source Address Routing Tests (0x0E81, 0x0E00, 0x1201):\r\n");
    {
        static const struct { unsigned short sa, ta, did; const char *lbl; } alt[] = {
            { 0x0E81u, 0x1630u, 0xF405u, "2a) Secondary Tester SA=0x0E81 -> ECM" },
            { 0x0E00u, 0x1630u, 0xF405u, "3a) External Tester  SA=0x0E00 -> ECM" },
            { 0x1201u, 0x1630u, 0xF405u, "4a) IHU Native LA    SA=0x1201 -> ECM" },
            { 0x1201u, 0x1801u, 0xDD01u, "4b) IHU Native LA    SA=0x1201 -> DIM" },
        };
        for (unsigned i = 0; i < sizeof(alt) / sizeof(alt[0]); ++i) {
            unsigned int s = INVALID_SOCK_U;
            DoipDrainResult dr;
            run_single_did_query(&s, alt[i].sa, alt[i].ta, alt[i].did,
                                 alt[i].lbl, 320u, 0, rep, sizeof rep, &p, &dr);
            if (dr.got_ack_8002) saw_8002_ack = 1;
            if (dr.got_uds_62) {
                got_uds_answer = 1;
                if (!winning_sa) {
                    winning_sa = alt[i].sa;
                    sweep_multi_ecu_dids(&s, alt[i].sa, rep, sizeof rep, &p, &got_uds_answer);
                }
            }
            vcm_tcp_close(s);
        }
        p = s_puts(rep, sizeof rep, p, "\r\n");
    }

    /* [4] Conditional Test 5: 5 ms 0x0008 Alive-Pulse Keepalive (ONLY if Test 1a got 0x8002
     *     and was closed by VCM's 8ms reaper in < 30 ms before ECM could answer!) */
    if (!got_uds_answer && dr1a.got_ack_8002 && dr1a.sock_closed == 1 && dr1a.close_ms < 30u) {
        p = s_puts(rep, sizeof rep, p, "[4] Test 5 — 5 ms DoIP 0x0008 Alive-Pulse Keepalive Check:\r\n");
        unsigned int s = INVALID_SOCK_U;
        DoipDrainResult dr5;
        run_single_did_query(&s, 0x0E80u, 0x1630u, 0xF405u,
                             "5a) ECM Coolant + 5ms 0x0008 pulse", 180u, 1, rep, sizeof rep, &p, &dr5);
        if (dr5.got_uds_62) {
            got_uds_answer = 1;
            winning_sa     = 0x0E80u;
            sweep_multi_ecu_dids(&s, 0x0E80u, rep, sizeof rep, &p, &got_uds_answer);
        }
        vcm_tcp_close(s);
        p = s_puts(rep, sizeof rep, p, "\r\n");
    }

    /* [5] Decoded Values & Verdict Summary */
    p = s_puts(rep, sizeof rep, p, "[Summary]\r\n  DurationMs: ");
    p = s_puti(rep, sizeof rep, p, (long)(GetTickCount() - t_start));
    p = s_puts(rep, sizeof rep, p, "\r\n  WinningSA: 0x");
    p = s_puthex(rep, sizeof rep, p, winning_sa, 4);
    p = s_puts(rep, sizeof rep, p, "\r\n  Decoded: CoolantC=");
    p = s_puti(rep, sizeof rep, p, g_dl.coolant_c);
    p = s_puts(rep, sizeof rep, p, "  OilTempC=");
    p = s_puti(rep, sizeof rep, p, g_dl.oil_temp_c);
    p = s_puts(rep, sizeof rep, p, "  BoostX100=");
    p = s_puti(rep, sizeof rep, p, g_dl.boost_bar_x100);
    p = s_puts(rep, sizeof rep, p, "  HVSoCX10=");
    p = s_puti(rep, sizeof rep, p, g_dl.hv_soc_x10);
    p = s_puts(rep, sizeof rep, p, "  Gear=");
    p = s_puti(rep, sizeof rep, p, g_dl.gear);
    p = s_puts(rep, sizeof rep, p, "  Batt12VmV=");
    p = s_puti(rep, sizeof rep, p, g_dl.batt_12v_mv);
    p = s_puts(rep, sizeof rep, p, "  DIMOdoKm=");
    p = s_puti(rep, sizeof rep, p, g_dl.dim_odo_km);
    p = s_puts(rep, sizeof rep, p, "\r\n  Diagnostic Conclusion: ");

    if (got_uds_answer) {
        p = s_puts(rep, sizeof rep, p,
            "BREAKTHROUGH CONFIRMED — Full UDS 0x62 responses received over raw-0x8001 DoIP!\r\n");
        g_dl.vcm_exp_state  = VCM_EXP_ANS_UDS;
        g_live_sa           = winning_sa;
        g_dl.raw_doip_sa    = (long)winning_sa;
        g_dl.raw_doip_state = RAW_DOIP_LIVE_62;
        g_consec_misses     = 0;
    } else if (saw_8002_ack) {
        p = s_puts(rep, sizeof rep, p,
            "VCM returned 0x8002 Positive Routing ACK on raw 0x8001, but 0x62 reply did not arrive on 2nd socket.\r\n");
        g_dl.vcm_exp_state  = VCM_EXP_DONE_REPORT;
        g_dl.raw_doip_state = RAW_DOIP_ACK_ONLY;
    } else {
        p = s_puts(rep, sizeof rep, p,
            "No 0x8002 ACK or 0x62 reply received on 198.18.32.1:13400.\r\n");
        g_dl.vcm_exp_state  = VCM_EXP_DONE_REPORT;
        g_dl.raw_doip_state = RAW_DOIP_OFFLINE;
    }

write_out:
    {
        wchar_t out_dir[320], out_file[360];
        int on_usb = pick_usb_dir(base_dir, out_dir);
        wsprintfW(out_file, L"%s\\vcm_experiment.txt", out_dir);
        HANDLE hf = CreateFileW(out_file, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
        if (hf != INVALID_HANDLE_VALUE) {
            DWORD put = 0;
            WriteFile(hf, rep, (DWORD)p, &put, 0);
            FlushFileBuffers(hf);
            CloseHandle(hf);
        }
        if (on_usb) {
            wsprintfW(out_file, L"%sdata\\vcm_experiment.txt", base_dir);
            HANDLE h2 = CreateFileW(out_file, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
            if (h2 != INVALID_HANDLE_VALUE) {
                DWORD put = 0;
                WriteFile(h2, rep, (DWORD)p, &put, 0);
                CloseHandle(h2);
            }
        }
        ihu_log(L"[vcm-exp] finished state=%d, winSA=0x%x, usb=%d, bytes=%d",
                (int)g_dl.vcm_exp_state, winning_sa, on_usb, p);
    }
}
