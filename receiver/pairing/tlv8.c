#include "tlv8.h"

int tlv8_put(u8 *buf, u32 len, u32 cap, u8 type, const u8 *val, u32 vlen)
{
    u32 done = 0;
    do {
        u32 chunk = vlen - done;
        if (chunk > 255) chunk = 255;
        if (len + 2 + chunk > cap) return -1;
        buf[len++] = type;
        buf[len++] = (u8)chunk;
        for (u32 i = 0; i < chunk; i++) buf[len++] = val[done + i];
        done += chunk;
    } while (done < vlen);
    return (int)len;
}

int tlv8_get(const u8 *buf, u32 len, u8 type, u8 *out, u32 outcap)
{
    u32 i = 0, total = 0;
    int found = 0;
    int prev_match = 0;
    while (i < len) {
        if (i + 2 > len) return -2;
        u8 t = buf[i], l = buf[i + 1];
        if (i + 2 + l > len) return -2;
        if (t == type) {
            /* a repeat of the type directly after a 255-byte fragment continues the value;
               a repeat otherwise is a second value, which we ignore */
            if (!found || prev_match) {
                if (total + l > outcap) return -3;
                for (u32 k = 0; k < l; k++) out[total + k] = buf[i + 2 + k];
                total += l;
                found = 1;
                prev_match = (l == 255);
            }
        } else {
            prev_match = 0;
        }
        i += 2 + l;
    }
    return found ? (int)total : -1;
}
