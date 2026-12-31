/* D-133: short sounds of the phone on stream 101 (Waze alerts, spoken directions). The car opens its own sound channel
 * for them (HMI, channel 155) and that takes a while; what is played before is not heard. The sound therefore waits in
 * the ring until the HMI says "open", at most ALERT_HOLD_MS, and what is still queued when the phone closes the stream
 * is played to its end. Pure, host-tested. */
#ifndef WCAR_ALERT_H
#define WCAR_ALERT_H
#define ALERT_HOLD_MS   1500
#define ALERT_EARLY_MS  1500    /* alt=1 from the stream's SETUP on, before the first sound */
#define ALERT_DRAIN_MS  2500
typedef struct {
    int  held;
    long since;                 /* of the hold */
    long early;                 /* alt=1 until then without any sound; 0 = no */
    long drain;                 /* the stream is gone, the rest plays until then; 0 = no */
} alert_st;
/* open: 1 the car's channel is open, 0 not yet, -1 nobody tells us (older HMI, sound switched off) */
static inline int alert_begin(alert_st *a, int open, long now)
{
    if (a->held || open != 0) return 0;
    a->held = 1; a->since = now;
    return 1;
}
/* 0 = go on waiting, 1 = open, 2 = waited long enough */
static inline int alert_release(alert_st *a, int open, long now)
{
    int r = open != 0 ? 1 : now - a->since >= ALERT_HOLD_MS || now < a->since ? 2 : 0;
    if (r) a->held = 0;
    return r;
}
static inline int alert_wanted(const alert_st *a, int playing, long last_ms, long now)
{
    return (a->early && now < a->early) || (playing && (a->held || a->drain || now - last_ms < 1000));
}
#endif
