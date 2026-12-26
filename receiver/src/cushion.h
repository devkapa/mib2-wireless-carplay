/* D-125: how much of the ring the output may take now. The output starts only once a small cushion has been collected,
 * and collects a new one after it ran dry: without that every late packet was a hole (rough sound in the first seconds
 * of a session, clicks while the unit is busy with the parking picture). A sound shorter than the cushion still plays:
 * the first byte never waits longer than the cushion is. Pure, host-tested. */
#ifndef WCAR_CUSHION_H
#define WCAR_CUSHION_H
typedef struct {
    unsigned want;          /* bytes to collect */
    unsigned waited;        /* bytes of silence given since the first byte of this cushion arrived */
    int filling;
    unsigned dry;           /* how often the output ran dry */
} cushion;
static inline void cushion_init(cushion *c, unsigned rate, unsigned channels, unsigned ms)
{
    c->want = rate * channels * 2u / 1000u * ms; c->waited = 0; c->filling = 1; c->dry = 0;
}
static inline unsigned cushion_take(cushion *c, unsigned have, unsigned bytes)
{
    if (c->filling && have) {
        if (have >= c->want || c->waited >= c->want) c->filling = 0;
        else c->waited += bytes;
    }
    if (c->filling) return 0;
    if (have >= bytes) return bytes;
    c->filling = 1; c->waited = 0; c->dry++;
    return have;
}
#endif
