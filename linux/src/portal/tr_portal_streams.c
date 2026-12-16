#include "tr_portal_streams.h"

#include <math.h>
#include <string.h>

static const tr_display_t *find_target_display(const tr_display_t *displays, int display_count,
                                               const char *display_id) {
    if (!displays || display_count <= 0) {
        return NULL;
    }
    if (display_id && display_id[0]) {
        for (int i = 0; i < display_count; ++i) {
            if (strcmp(displays[i].id, display_id) == 0) {
                return &displays[i];
            }
        }
        for (int i = 0; i < display_count; ++i) {
            if (displays[i].name[0] && strcmp(displays[i].name, display_id) == 0) {
                return &displays[i];
            }
        }
        return NULL;
    }
    for (int i = 0; i < display_count; ++i) {
        if (displays[i].primary) {
            return &displays[i];
        }
    }
    return &displays[0];
}

int tr_portal_match_stream(const tr_portal_stream_entry_t *streams, int stream_count,
                           const tr_display_t *displays, int display_count,
                           const char *display_id, bool *out_exact) {
    if (out_exact) *out_exact = false;
    if (!streams || stream_count <= 0) {
        return -1;
    }

    int first_valid = -1;
    for (int i = 0; i < stream_count; ++i) {
        if (streams[i].node_id != 0) {
            first_valid = i;
            break;
        }
    }
    if (first_valid < 0) {
        return -1;
    }

    /* Tier 0: direct mapping_id match if portal populates output name */
    if (display_id && display_id[0]) {
        for (int i = 0; i < stream_count; ++i) {
            if (streams[i].node_id != 0 && streams[i].mapping_id[0] &&
                strcmp(streams[i].mapping_id, display_id) == 0) {
                if (out_exact) *out_exact = true;
                return i;
            }
        }
    }

    const tr_display_t *target = find_target_display(displays, display_count, display_id);
    if (!target) {
        if (out_exact) {
            *out_exact = (!display_id || !display_id[0]) && (stream_count == 1);
        }
        return first_valid;
    }

    double scale = (target->scale > 0.05f) ? (double)target->scale : 1.0;
    double tx = (double)target->x;
    double ty = (double)target->y;
    double tw = (double)target->width / scale;
    double th = (double)target->height / scale;

    /* KScreen can report negative coordinates relative to primary (e.g. eDP-1 at x=-960,
     * DP-1 at x=0), whereas xdg-desktop-portal-kde shifts stream positions to a non-negative
     * (0, 0) bounding-box origin (eDP-1 at x=0, DP-1 at x=960). Accept either coordinate origin. */
    double min_x = (double)displays[0].x;
    double min_y = (double)displays[0].y;
    for (int i = 1; i < display_count; ++i) {
        if ((double)displays[i].x < min_x) min_x = (double)displays[i].x;
        if ((double)displays[i].y < min_y) min_y = (double)displays[i].y;
    }
    double tx_norm = tx - min_x;
    double ty_norm = ty - min_y;

    /* Fractional scaling (e.g. 3840 / 1.4 = 2742.857) rounds by 1..2 px across KScreen vs Portal */
    const double kTol = 4.0;

    int best_tier1 = -1;
    double best_score1 = 1e9;

    int best_tier2 = -1;
    double best_score2 = 1e9;
    int tier2_count = 0;

    int best_tier3 = -1;
    double best_score3 = 1e9;

    for (int i = 0; i < stream_count; ++i) {
        const tr_portal_stream_entry_t *st = &streams[i];
        if (st->node_id == 0) continue;

        bool have_size = (st->logical_w > 0 && st->logical_h > 0);
        double dw = have_size ? fabs((double)st->logical_w - tw) : 0.0;
        double dh = have_size ? fabs((double)st->logical_h - th) : 0.0;
        bool size_ok = have_size && (dw <= kTol && dh <= kTol);

        if (st->has_position) {
            double dx_raw = fabs((double)st->pos_x - tx);
            double dy_raw = fabs((double)st->pos_y - ty);
            double dx_norm = fabs((double)st->pos_x - tx_norm);
            double dy_norm = fabs((double)st->pos_y - ty_norm);
            bool raw_ok = (dx_raw <= kTol && dy_raw <= kTol);
            bool norm_ok = (dx_norm <= kTol && dy_norm <= kTol);
            bool pos_ok = raw_ok || norm_ok;
            double pos_err = (dx_raw + dy_raw < dx_norm + dy_norm)
                                 ? (dx_raw + dy_raw)
                                 : (dx_norm + dy_norm);

            if (pos_ok && size_ok) {
                double score = pos_err + dw + dh;
                if (best_tier1 < 0 || score < best_score1) {
                    best_tier1 = i;
                    best_score1 = score;
                }
            } else if (pos_ok) {
                if (best_tier3 < 0 || pos_err < best_score3) {
                    best_tier3 = i;
                    best_score3 = pos_err;
                }
            }
        } else if (size_ok) {
            double score = dw + dh;
            tier2_count++;
            if (best_tier2 < 0 || score < best_score2) {
                best_tier2 = i;
                best_score2 = score;
            }
        }
    }

    if (best_tier1 >= 0) {
        if (out_exact) *out_exact = true;
        return best_tier1;
    }
    if (best_tier3 >= 0) {
        if (out_exact) *out_exact = true;
        return best_tier3;
    }
    if (best_tier2 >= 0) {
        /* Size-only match is exact only if unique among streams */
        if (out_exact) *out_exact = (tier2_count == 1);
        return best_tier2;
    }

    return first_valid;
}
