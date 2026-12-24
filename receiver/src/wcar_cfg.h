/* wcar_cfg.h - receiver identity shared by the session layer (/info) and the
 * Bonjour advertisement (_airplay._tcp TXT). One struct so the two can never
 * disagree: the phone looks up the _airplay._tcp record whose `deviceid`
 * matches the AirPlay-Receiver-Device-ID it was sent in /ctrl-int/1/connect.
 *
 * Provenance of the defaults (see BUILD_MANIFEST.md "Wire-format evidence"):
 *  - TXT key set deviceid/features/flags/model/pi/srcvers: FACT-ARTIFACT, MIB3
 *    320.17.3 _UpdateBonjourAirPlay (libext.apple.carplay.airplay.so 0xd4fc) and
 *    FACT-UPSTREAM MH2p 320.17.1 (airplay-dio.md P-404).
 *  - features base 0x61_04040280: FACT-ARTIFACT, MIB3 AirPlayGetFeatures constant
 *    (0xd354..0xd360); the platform part ORed in at run time is UNKNOWN, so the
 *    value is a HYPOTHESIS and overridable with -F.
 *  - model AirPlayGeneric1,1: FACT-ARTIFACT (MIB3 0x24196; K4525 receiver_start).
 *  - srcvers 320.17.3: FACT-ARTIFACT (MIB3 User-Agent "AirPlay/320.17.3"). */
#ifndef WCAR_CFG_H
#define WCAR_CFG_H
#include "plat.h"

typedef struct {
    char name[64];          /* Bonjour instance name and /info name */
    char ifname[16];        /* advertise / browse on this interface (uap0) */
    u8   mac[6];            /* deviceID (raw) */
    char devid[18];         /* "02:00:5E:00:B3:01" (TXT deviceid, pairing identifier) */
    char devid_dec[24];     /* same 48-bit value in decimal: AirPlay-Receiver-Device-ID ("%llu", MIB3 0x25811) */
    char model[32];
    char srcvers[16];
    u32  features_lo, features_hi;
    u32  status_flags;      /* TXT flags (omitted when 0, as Apple does) and /info statusFlags */
    u32  info_features_lo, info_features_hi;   /* D-067: /info "features" (LIVI: richer than the TXT value) */
    char protovers[8];      /* D-067: TXT protovers ("" = omitted) */
    char profile[8];        /* D-067: "livi" (default) or "mib3" - which receiver identity is presented */
    char pi[40];            /* pairing identity UUID (derived from the Ed25519 key) */
    u8   pk[32];            /* accessory Ed25519 public key (/info pk) */
    u32  disp_w, disp_h;    /* /info displays[0] pixels (-W/-H; stage H2's wcar_hmi.txt wins: 1264x640 on K4525) */
    char btmac[18];         /* D-066: the car's Bluetooth MAC for /info bluetoothIDs ("" = omitted) */
    u32  disp_mm_w, disp_mm_h;   /* /info widthPhysical/heightPhysical in mm (0 = omitted; from wcar_hmi.txt) */
    u16  port;              /* control port the daemon listens on */
    int  media;             /* -X / W2_MEDIA: PCM-only audioFormats in /info + the render plumbing */
    int  iapchan;           /* D-071: -Y engine socket given: enable "iAPChannel", run the type-130 iAP2 tunnel */
    /* D-073: the CarPlay OEM app tile (iOS shows it because we announce enhancedRequestCarUI; a tap sends requestUI).
     * Label + the car's own icon (stock dio_manager.json oem.iconPath /etc/eso/media/carplay_oemicon.png, read at start) */
    char oem_label[48];     /* -L; "" = no OEM keys in /info */
    const u8 *oem_png;      /* -O file contents (PNG), NULL = label only */
    u32  oem_png_len, oem_w, oem_h;
    int  oem_livi;          /* D-074: 0 = the stock form (legacy "oemIcon" = the PNG, as K4525 libairplay 210.81 sends
                             * it), 1 = LIVI's "oemIcons" [{imageData, size, prerendered}] (-Z livi) */
    int  audio_stock;       /* D-080: 1 = the pre-2.21 /info audio (3 latencies, stock masks 0x8010/0x10); 0 = LIVI's set */
    int  noopus;            /* D-082: 1 = no Opus bits in /info audioFormats (-o off); 0 = offered as MIB3/LIVI/DiPlay */
    int  noopusin;          /* D-084: 1 = PCM-only microphone inputs (-q off, 2.24); 0 = Opus on default/telephony/speech inputs */
    int  no102;             /* D-081: 1 = no type-102 (AAC-LC "media") entries in /info (-f off); 0 = offered */
    int  keepalive_mib3;    /* D-081: 1 = /info keepAliveLowPower/keepAliveSendStatsAsBody true (MIB3, 2.11-2.21); 0 = LIVI false/false;
                             * 2 = D-098 "stats": LowPower false, SendStatsAsBody true (the phone reports its link estimate) */
    int  legacy_wire;       /* D-083: 1 = 2.23's wire details (Server AirTunes/320.17.3, RECORD Audio-Latency, the eight /info keys
                             * LIVI does not send, our latency values); 0 = one identity + LIVI's /info key set and latencies */
    u32  max_fps;           /* D-075: /info displays[0] maxFPS (-V 30|60; 0 = 30, the stock dio_manager.json value) */
    int  night;             /* D-079: the car's day/night (stage H, datapool 1583): /info nightMode + appearance */
    int  car_nav;           /* D-079: the car's own navigation is guiding at session start: /info appState 3 state */
} wcar_cfg;
#define OEM_PNG_MAX (48 * 1024)     /* larger icons are refused at start (stock MIB3's VW icon: 6253 B, 104x104) */

#endif
