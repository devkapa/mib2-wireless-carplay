/* sdp_record.h -- iAP2 accessory SDP record, built at runtime in writable static memory.
 * Source of the wire bytes: MH2p btstack .data @0x1f9230 (ServiceClassIDList) and the
 * reference design research/notes/2026-10-08_WCAR_IOS_TRIGGER_RESEARCH.md Q2, LIVI bt.rs
 * IAP_RECORD. Layout of SdpAttribute/SdpRecord: FACT-ARTIFACT from this binary's sdpserv
 * search handlers (12-byte attributes; record = node/num/attribs; HF's static array at
 * 0x2bd5b4 provided the worked example).
 */
#ifndef BTIAP_SDP_RECORD_H
#define BTIAP_SDP_RECORD_H

#include <stdint.h>

/* iAP2 accessory service class UUID128: 00000000-deca-fade-deca-deafdecacaff */
static const uint8_t IAP2_ACCESSORY_UUID128[16] = {
    0x00,0x00,0x00,0x00,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xff
};

/* Attribute values (writable: the PDL server-channel byte is patched after allocation). */
static uint8_t sdp_av_classid[19] = {                 /* attr 0x0001 */
    0x35,0x11, 0x1c, 0x00,0x00,0x00,0x00,0xde,0xca,0xfa,0xde,0xde,0xca,0xde,0xaf,0xde,0xca,0xca,0xff
};
static uint8_t sdp_av_pdl[14] = {                     /* attr 0x0004; last byte = SCN */
    0x35,0x0c, 0x35,0x03, 0x19,0x01,0x00, 0x35,0x05, 0x19,0x00,0x03, 0x08,0x00
};
#define SDP_PDL_SCN_OFF 13
static uint8_t sdp_av_browse[5] = { 0x35,0x03, 0x19,0x10,0x02 };          /* attr 0x0005 */
static uint8_t sdp_av_profile[10] = {                                      /* attr 0x0009 */
    0x35,0x08, 0x35,0x06, 0x19,0x11,0x01, 0x09,0x01,0x00
};
/* 2026-10-09 O6 fix: the stock HF record (attribute array at 0x2bd5b4 in btstack
 * dd80ce8f...) encodes ServiceName as a data element -- 0x25 (text string), length,
 * bytes ("25 10 'Hands-Free unit'"). Our old value was the raw text without the
 * 25 <len> header, which no SDP client would render as a name. LanguageBaseAttribute
 * IDList (0x0006) is included as well, in the stock form: sequence "en" (0x656e),
 * charset 0x006a (UTF-8), base offset 0x0100. */
static uint8_t sdp_av_langbase[11] = {                                     /* attr 0x0006 */
    0x35,0x09, 0x09,0x65,0x6e, 0x09,0x00,0x6a, 0x09,0x01,0x00
};
static uint8_t sdp_av_name[14] = {                                         /* attr 0x0100 */
    0x25,0x0c,'W','i','r','e','l','e','s','s',' ','i','A','P'
};

/* SdpAttribute: { U16 id; U16 len; const U8 *value; U16 flags; } -- 12 bytes on ARM32
 * (Blue SDK's internal `flags` field + 2 bytes padding).
 * 2026-10-13 fix (BT chain review B2): the old struct had no `flags` member and was 8 bytes,
 * so attributes 1..5 were read at the wrong offsets. FACT-ARTIFACT (btstack dd80ce8f):
 * SDP_AddRecord 0x20725c walks the array with stride 12 (`add r3,r4,r4,lsl#1; lsl#2`) and
 * clears the halfword at attrib+8 (0x207320..0x207344); the validator 0x204ad0 uses the same
 * stride (0x204b44..0x204b48) and requires attrib[0].id == 1, strictly ascending ids, never 2. */
typedef struct { uint16_t id; uint16_t len; uint8_t *value; uint16_t flags; uint16_t pad; } btiap_sdp_attrib;
#ifndef BTIAP_HOST_TEST
_Static_assert(sizeof(btiap_sdp_attrib) == 12, "Blue SDK SdpAttribute is 12 bytes on ARM32");
#endif
static btiap_sdp_attrib sdp_attribs[6] = {
    { 0x0001, sizeof sdp_av_classid,  sdp_av_classid,  0, 0 },
    { 0x0004, sizeof sdp_av_pdl,      sdp_av_pdl,      0, 0 },
    { 0x0005, sizeof sdp_av_browse,   sdp_av_browse,   0, 0 },
    { 0x0006, sizeof sdp_av_langbase, sdp_av_langbase, 0, 0 },
    { 0x0009, sizeof sdp_av_profile,  sdp_av_profile,  0, 0 },
    { 0x0100, sizeof sdp_av_name,     sdp_av_name,     0, 0 },
};

/* SdpRecord: ListEntry node[2]@0, U8 num@+8, SdpAttribute *attribs@+0xc, masks@+0x1c/1e/20
 * (masks 0 = no remote-cache invalidation; a fresh service is in no phone's cache).
 * The handle/other fields the server fills in live past +0xc inside our zeroed blob. */
static struct __attribute__((aligned(8))) {
    void    *node0, *node1;
    uint8_t  num;
    uint8_t  pad0[3];
    btiap_sdp_attrib *attribs;
    uint8_t  pad1[0x28 - 0x14];
} btiap_sdp_record;

static void btiap_sdp_record_init(void)
{
    uint8_t *p = (uint8_t *)&btiap_sdp_record;
    for (unsigned i = 0; i < sizeof btiap_sdp_record; i++) p[i] = 0;
    btiap_sdp_record.num = 6;
    btiap_sdp_record.attribs = sdp_attribs;
}

#endif /* BTIAP_SDP_RECORD_H */
