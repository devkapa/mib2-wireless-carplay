/* tlv8.h - HomeKit/AirPlay TLV8 codec.
 * Item = [type:1][len:1][value:len]. Values longer than 255 bytes are split
 * into consecutive same-type fragments; a different type (or a type-0
 * separator) ends a value. Parsing copies fragments, so a 384-byte SRP
 * public key comes back whole. */
#ifndef TLV8_H
#define TLV8_H
#include "crypto_wcar.h"

#define TLV_METHOD        0x00
#define TLV_IDENTIFIER    0x01
#define TLV_SALT          0x02
#define TLV_PUBLIC_KEY    0x03
#define TLV_PROOF         0x04
#define TLV_ENCRYPTED     0x05
#define TLV_STATE         0x06
#define TLV_ERROR         0x07
#define TLV_RETRY_DELAY   0x08
#define TLV_SIGNATURE     0x0A
#define TLV_PERMISSIONS   0x0B
#define TLV_FLAGS         0x13

#define TLVERR_AUTHENTICATION 0x02
#define TLVERR_BACKOFF        0x03
#define TLVERR_MAX_TRIES      0x05
#define TLVERR_UNAVAILABLE    0x06
#define TLVERR_BUSY           0x07

/* Append one value (fragmenting as needed). Returns new length or -1 if it
 * would exceed cap. A zero-length value emits a single empty item. */
int tlv8_put(u8 *buf, u32 len, u32 cap, u8 type, const u8 *val, u32 vlen);

/* Copy the first value of `type` into out. Returns its length, -1 if absent,
 * -2 if malformed buffer, -3 if it does not fit in outcap. */
int tlv8_get(const u8 *buf, u32 len, u8 type, u8 *out, u32 outcap);

#endif
