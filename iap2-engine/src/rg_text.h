/* The route guidance snapshot stage H reads: one format for the wireless link (iap2btd) and the cable (libwirednav).
 * Fills m[] with the maneuvers shown (current one first) and returns the length as snprintf does. */
#ifndef RG_TEXT_H
#define RG_TEXT_H
static int rg_text(char *out, size_t cap, const iap2_rg *rg, unsigned seq, const char *version, const iap2_rg_man *m[3])
{
    int live = rg && rg->updates;
    m[0] = m[1] = m[2] = 0;
    if (live && rg->cur >= 0) {   /* D-125: only the turn the phone names, and the two right after it; never a later one in its place */
        for (int i = 0; i < IAP2_RG_MAN; i++) {
            int k = rg->man[i].idx - rg->cur;
            if (rg->man[i].idx >= 0 && k >= 0 && k < 3) m[k] = &rg->man[i];
        }
    } else if (live) {            /* an app that never names one: only if there is a single turn to choose from */
        int n1 = 0;
        for (int i = 0; i < IAP2_RG_MAN; i++) if (rg->man[i].idx >= 0) { n1++; m[0] = &rg->man[i]; }
        if (n1 != 1) m[0] = 0;
    }
    int n = snprintf(out, cap,
        "proto=1\nseq=%u\nlive=%d\napp=%s\nappsupp=%d\nstate=%d\nmstate=%d\nvisible=%d\ndist_m=%lld\ndist_unit=%d\n"
        "man_dist_m=%lld\nman_dist_unit=%d\ntleft_s=%lld\neta=%lld\ncur=%d\ncount=%d\n",
        seq, live, live ? rg->app : "", live ? rg->app_supp : -1, live ? rg->state : -1, live ? rg->mstate : -1,
        live ? rg->visible : -1, live ? (long long)rg->dist_m : -1LL, live ? rg->dist_unit : -1,
        live ? (long long)rg->man_dist_m : -1LL, live ? rg->man_dist_unit : -1, live ? (long long)rg->tleft_s : -1LL,
        live ? (long long)rg->eta : -1LL, live ? rg->cur : -1, live ? rg->count : -1);
    for (int k = 0; k < 3 && n > 0 && n < (int)cap; k++) {
        const iap2_rg_man *x = m[k];
        n += snprintf(out + n, cap - (size_t)n, "m%d_idx=%d\nm%d_type=%d\nm%d_side=%d\nm%d_junction=%d\nm%d_angle=%d\nm%d_dist_m=%lld\n",
                      k + 1, x ? x->idx : -1, k + 1, x ? x->type : -1, k + 1, x ? x->side : -1, k + 1, x ? x->junction : -1,
                      k + 1, x ? x->exit_angle : IAP2_RG_NOANGLE, k + 1, x ? (long long)x->dist_m : -1LL);
    }
    if (n > 0 && n < (int)cap) {
        /* D-100: the lanes to show now, "position,status,highlight,angle/angle;..." */
        n += snprintf(out + n, cap - (size_t)n, "lanes=");
        for (int i = 0; live && rg->lane_show == 1 && rg->lane_sel >= 0 && i < IAP2_LANE_SETS; i++) {
            const iap2_lane_set *s = &rg->lanes[i];
            if (s->idx != rg->lane_sel) continue;
            for (int k = 0; k < s->n && n < (int)cap; k++) {
                const iap2_lane *l = &s->lane[k];
                n += snprintf(out + n, cap - (size_t)n, "%s%d,%d,%d,", k ? ";" : "", l->pos, l->status, l->hl);
                for (int j = 0; j < l->nang && n < (int)cap; j++)
                    n += snprintf(out + n, cap - (size_t)n, "%s%d", j ? "/" : "", l->ang[j]);
            }
        }
        if (n < (int)cap)
            n += snprintf(out + n, cap - (size_t)n, "\nm1_exit=%s\n", m[0] ? m[0]->exit : "");
    }
    if (n > 0 && n < (int)cap)
        n += snprintf(out + n, cap - (size_t)n, "road=%s\ndest=%s\nm1_desc=%s\nm1_after=%s\nm2_after=%s\nversion=%s\n",
                      live ? rg->road : "", live ? rg->dest : "", m[0] ? m[0]->desc : "", m[0] ? m[0]->after : "",
                      m[1] ? m[1]->after : "", version);
    return n;
}
#endif
