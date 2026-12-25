/* iap2btd.h -- test-visible surface of the iAP2-over-Bluetooth on-car daemon. */
#ifndef IAP2BTD_H
#define IAP2BTD_H

#include "iap2.h"

struct acp_s;   /* I2C ACP backend state; defined in iap2btd.c */

struct btd {
    int bridge_fd;
    struct acp_s *acp;     /* allocated by the daemon (host mock or real unit backend) */
    iap2_acc acc;
    int acp_open_failed;
    int start_incomplete_logged;
    struct {
        char ssid[33], passphrase[65];   /* passphrase NEVER logged */
        unsigned char security, channel;
        char name[40], model[40], manufacturer[40], serial[40], fw[16], hw[16];
        unsigned char bt_mac[6]; int have_bt_mac;
        char start_ip[48]; unsigned int start_port; char start_devid[32], start_pubkey[96];
        int have_start;
        char start_file[96];             /* --start: live CarPlayStartSession data, re-read at 4300 */
        char guard_path[96];
        char mfi_lock[96];               /* --mfi-lock: cross-instance chip lock file ("" = none) */
        char apch_file[96];              /* D-092 --apch: the AP's live channel, re-read at every 5702 */
    } cfg;
    /* --tunnel: iAP2 over the CarPlay iAP DataStream (wcard_v2's relay socket) instead of Bluetooth */
    int tunnel;
    int mfi_locked;        /* we hold cfg.mfi_lock right now */
    int mfi_held;                        /* D-110: the closed guard is already in the log */
    unsigned int ev_mask;  /* seen engine events (1 << ev) */
    /* "wcar-status/2" producer state (stage-H design 3.2/3.3): --status/--run */
    char status_path[96];
    char run_id[24];
    int  stage;           /* 1 ARMED .. 4 WIFI_SENT; 0 while not linked */
    char err[24];         /* last error code ("" = none) */
    char ev_name[24];     /* last raw event (diagnostics only) */
    unsigned seq, hb;
    long last_hb_ms;
    /* D-073 --nowplaying: the phone's NowPlayingUpdate for stage H (cluster title/artist) */
    char np_path[96];
    unsigned np_seq;
    /* D-079 --gps: the car's NMEA sentences from stage H (tunnel instance: LocationInformation for the phone) */
    char gps_path[96];
    /* D-079 --routeguidance: the phone's route guidance for stage H (cluster), any CarPlay navigation app */
    char rg_path[96];
    unsigned rg_seq;
    /* D-090 --comms: the phone's carrier name + signal for stage H (the cluster's phone screen) */
    char comm_path[96];
    unsigned comm_seq;
    /* D-097 --phone / --phonereq: calls + recents for the cluster; the wheel's dial/accept/end requests */
    char tel_path[96], tel_req[96];
    unsigned tel_seq;
};

/* D-073: one atomic now-playing snapshot (np NULL or no updates = cleared); no-op without --nowplaying */
void btd_np_write(struct btd *b, const iap2_np *np);
/* D-090: one atomic communications snapshot (c NULL or no updates = cleared); no-op without --comms */
void btd_comm_write(struct btd *b, const iap2_comm *c);
/* D-097: one atomic calls + recents snapshot (t NULL or no updates = cleared); no-op without --phone */
void btd_tel_write(struct btd *b, const iap2_tel *t);
/* D-097: takes the request file away and returns its IAP2_TEL_* operation (num filled for a dial) */
int  btd_tel_take(struct btd *b, char *num, size_t cap);
/* D-079: one atomic route-guidance snapshot (rg NULL or no updates = cleared); no-op without --routeguidance */
void btd_rg_write(struct btd *b, const iap2_rg *rg);
/* D-079: the NMEA lines of the --gps file (proto=1 ... version= complete snapshots only); length or -1 */
int  btd_loc_read(struct btd *b, char *out, size_t cap, uint32_t *seq);

/* in-memory INI loader (safe: never echoes values) + ident defaults */
void btd_load_config(struct btd *b, const char *path);
void btd_defaults(struct btd *b);
/* D-092: the channel 5703 announces: the --apch file's number (1..196) when present, else the config's (11 if none) */
unsigned btd_wifi_channel(struct btd *b);

/* the run loop; returns after run_ms (0 = forever). bridge_path = AF_LOCAL socket
 * served by libbtiap.so inside btstack. */
int iap2btd_run(struct btd *b, const char *bridge_path, int run_ms);

/* one atomic complete status snapshot (version= last); no-op without --status */
void btd_status_write(struct btd *b, int bump_seq);

/* map one engine event to the stage/err codes (design 3.3); exposed for the host test */
void btd_status_event(struct btd *b, int ev, const char *text);

#endif
