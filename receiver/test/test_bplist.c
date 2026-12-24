/* bplist reader/writer against python plistlib (test/gen_vectors.py), plus a
 * writer -> reader round trip and malformed-input rejection. */
#include "t.h"
#include "vectors_gen.h"
#include "bplist.h"
#include "session.h"

static int text_has(const char *t, const char *needle)
{
    u32 n = 0; while (needle[n]) n++;
    for (u32 i = 0; t[i]; i++) { u32 k = 0; while (k < n && t[i + k] == needle[k]) k++; if (k == n) return 1; }
    return 0;
}

int main(void)
{
    static bp_doc d;
    static char txt[4096];
    char s[64]; u64 v; const u8 *p; u32 pl;

    /* python-written SETUP #1 */
    int r = bp_parse(&d, BPL_SETUP1, sizeof(BPL_SETUP1));
    T_OK(r >= 0, "BPL_SETUP1 did not parse");
    T_OK(bp_dict_str(&d, r, "deviceID", s, sizeof(s)) == 0 && !strcmp(s, "11:22:33:44:55:66"), "deviceID '%s'", s);
    T_OK(bp_dict_str(&d, r, "name", s, sizeof(s)) == 0 && !strcmp(s, "Sam?s iPhone"), "UTF-16 name narrowed: '%s'", s);
    T_OK(bp_dict_int(&d, r, "timingPort", 0) == 50123, "timingPort");
    T_OK(bp_dict_int(&d, r, "et", 0) == 32, "et");
    T_OK(bp_dict_int(&d, r, "big", 0) == (1ull << 40), "2^40");
    T_OK(bp_dict_int(&d, r, "neg", 0) == (u64)0 - 7, "negative int");
    T_OK(bp_get_int(&d, bp_dict_get(&d, r, "isScreenActive"), &v) == 0 && v == 1, "bool true");
    T_OK(bp_get_data(&d, bp_dict_get(&d, r, "ekey"), &p, &pl) == 0 && pl == 72 && p[0] == 0 && p[71] == 71, "ekey data 72 bytes");
    T_OK(bp_dict_get(&d, r, "absent") < 0, "absent key");
    bp_to_text(&d, r, txt, sizeof(txt));
    T_OK(text_has(txt, "\"latencyMs\": 1.500"), "real rendered as 1.500: %s", txt);
    T_OK(text_has(txt, "\"neg\": -7"), "negative rendered");
    T_OK(text_has(txt, "\"ekey\": <72B 00010203"), "data rendered");

    /* SETUP #2: streams array */
    r = bp_parse(&d, BPL_SETUP2, sizeof(BPL_SETUP2));
    int st = bp_dict_get(&d, r, "streams");
    T_OK(bp_array_count(&d, st) == 3, "3 streams");
    T_OK(bp_dict_int(&d, bp_array_item(&d, st, 0), "type", 0) == 110, "stream 0 = 110");
    T_OK(bp_dict_int(&d, bp_array_item(&d, st, 0), "streamConnectionID", 0) == 0x1122334455667788ull, "64-bit scid");
    T_OK(bp_dict_int(&d, bp_array_item(&d, st, 1), "spf", 0) == 480, "spf");
    T_OK(bp_dict_str(&d, bp_array_item(&d, st, 1), "audioType", s, sizeof(s)) == 0 && !strcmp(s, "media"), "audioType");
    T_OK(bp_dict_int(&d, bp_array_item(&d, st, 2), "type", 0) == 130, "stream 2 = 130");

    /* writer -> reader */
    {
        static bpw w; static u8 out[2048];
        bpw_init(&w);
        int root = bpw_dict(&w);
        bpw_kstr(&w, root, "short", "abc");
        bpw_kstr(&w, root, "long", "a string longer than fifteen chars");
        bpw_kint(&w, root, "u8", 200); bpw_kint(&w, root, "u16", 60000); bpw_kint(&w, root, "u32", 4000000000u);
        bpw_kint(&w, root, "u64", 0x0123456789abcdefull);
        bpw_kint(&w, root, "u64big", 0xF00DCAFE12345678ull);      /* >= 2^63: written as a 16-byte int (D-068) */
        bpw_kbool(&w, root, "f", 0);
        u8 blob[20]; for (int i = 0; i < 20; i++) blob[i] = (u8)(0xa0 + i);
        bpw_kdata(&w, root, "blob", blob, 20);
        int arr = bpw_add(&w, root, "arr", bpw_array(&w));
        int inner = bpw_add(&w, arr, 0, bpw_dict(&w));
        bpw_kint(&w, inner, "type", 110);
        bpw_add(&w, arr, 0, bpw_int(&w, 7));
        int n = bpw_write(&w, root, out, sizeof(out));
        T_OK(n > 40, "writer produced %d bytes", n);
        r = bp_parse(&d, out, (u32)n);
        T_OK(r >= 0, "own output parses");
        T_OK(bp_dict_str(&d, r, "long", s, sizeof(s)) == 0 && !strcmp(s, "a string longer than fifteen chars"), "long string");
        T_OK(bp_dict_int(&d, r, "u16", 0) == 60000 && bp_dict_int(&d, r, "u32", 0) == 4000000000u &&
             bp_dict_int(&d, r, "u64", 0) == 0x0123456789abcdefull && bp_dict_int(&d, r, "u8", 0) == 200, "int widths");
        T_OK(bp_dict_int(&d, r, "u64big", 0) == 0xF00DCAFE12345678ull, "u64 >= 2^63 round trip (16-byte int)");
        T_OK(bp_get_data(&d, bp_dict_get(&d, r, "blob"), &p, &pl) == 0 && pl == 20 && p[19] == 0xb3, "blob");
        int a2 = bp_dict_get(&d, r, "arr");
        T_OK(bp_array_count(&d, a2) == 2 && bp_dict_int(&d, bp_array_item(&d, a2, 0), "type", 0) == 110, "nested dict in array");
        T_OK(bp_get_int(&d, bp_dict_get(&d, r, "f"), &v) == 0 && v == 0, "bool false");
        /* malformed: truncated, corrupted trailer, ref out of range */
        T_OK(bp_parse(&d, out, (u32)n - 1) < 0, "truncated accepted");
        u8 bad[2048]; memcpy(bad, out, (u32)n);
        bad[n - 9] = 0xff;                                   /* offset table offset beyond the buffer */
        T_OK(bp_parse(&d, bad, (u32)n) < 0, "bad trailer accepted");
        memcpy(bad, out, (u32)n); bad[n - 17] = 0xff;     /* top object index out of range */
        T_OK(bp_parse(&d, bad, (u32)n) < 0, "bad top object accepted");
        T_OK(bp_parse(&d, (const u8 *)"bplist00", 8) < 0, "header-only accepted");
        /* writer overflow is reported, not overrun */
        T_OK(bpw_write(&w, root, out, 30) < 0, "writer overflow not reported");
    }
    printf("bplist: python plistlib vectors + round trip + malformed rejection\n");
    return t_done("test_bplist");
}
