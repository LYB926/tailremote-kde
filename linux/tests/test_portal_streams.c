#include "portal/tr_portal_streams.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

static void make_display(tr_display_t *d, const char *id, int x, int y,
                         int w, int h, float scale, bool primary) {
    memset(d, 0, sizeof(*d));
    snprintf(d->id, sizeof(d->id), "%s", id);
    snprintf(d->name, sizeof(d->name), "%s", id);
    d->x = x;
    d->y = y;
    d->width = w;
    d->height = h;
    d->scale = scale;
    d->primary = primary;
}

int main(void) {
    tr_display_t displays[3];
    /* Left negative-coord 1080p monitor, center 4K @ 140% primary, right vertical 1440p monitor */
    make_display(&displays[0], "HDMI-A-1", -1920, 0, 1920, 1080, 1.0f, false);
    make_display(&displays[1], "DP-1",     0,     0, 3840, 2160, 1.4f, true);
    make_display(&displays[2], "DP-2",     2743, -200, 1440, 2560, 1.0f, false);

    tr_portal_stream_entry_t streams[3];
    memset(streams, 0, sizeof(streams));
    /* Deliberately shuffled order vs displays[] */
    streams[0].node_id = 101;
    streams[0].pos_x = 2743;
    streams[0].pos_y = -200;
    streams[0].logical_w = 1440;
    streams[0].logical_h = 2560;
    streams[0].has_position = true;

    streams[1].node_id = 102;
    streams[1].pos_x = -1920;
    streams[1].pos_y = 0;
    streams[1].logical_w = 1920;
    streams[1].logical_h = 1080;
    streams[1].has_position = true;

    streams[2].node_id = 103;
    streams[2].pos_x = 0;
    streams[2].pos_y = 0;
    streams[2].logical_w = 2743; /* 3840 / 1.4 = 2742.857 */
    streams[2].logical_h = 1543; /* 2160 / 1.4 = 1542.857 */
    streams[2].has_position = true;

    bool exact = false;
    CHECK(tr_portal_match_stream(streams, 3, displays, 3, "DP-1", &exact) == 2 && exact);
    CHECK(tr_portal_match_stream(streams, 3, displays, 3, "HDMI-A-1", &exact) == 1 && exact);
    CHECK(tr_portal_match_stream(streams, 3, displays, 3, "DP-2", &exact) == 0 && exact);
    /* Empty display_id selects primary display (DP-1 -> stream 2) */
    CHECK(tr_portal_match_stream(streams, 3, displays, 3, "", &exact) == 2 && exact);

    /* Unmatched display (not in negotiated stream set) falls back to index 0 with exact=false */
    tr_portal_stream_entry_t single[1] = { streams[2] };
    CHECK(tr_portal_match_stream(single, 1, displays, 3, "HDMI-A-1", &exact) == 0 && !exact);
    CHECK(tr_portal_match_stream(single, 1, displays, 3, "DP-1", &exact) == 0 && exact);

    /* Stream without position matches uniquely by size */
    tr_portal_stream_entry_t no_pos[2];
    memset(no_pos, 0, sizeof(no_pos));
    no_pos[0].node_id = 201;
    no_pos[0].logical_w = 1920;
    no_pos[0].logical_h = 1080;
    no_pos[1].node_id = 202;
    no_pos[1].logical_w = 2743;
    no_pos[1].logical_h = 1543;
    CHECK(tr_portal_match_stream(no_pos, 2, displays, 3, "DP-1", &exact) == 1 && exact);
    CHECK(tr_portal_match_stream(no_pos, 2, displays, 3, "HDMI-A-1", &exact) == 0 && exact);

    /* Ambiguous identical-size streams without position: exact=false */
    no_pos[1].logical_w = 1920;
    no_pos[1].logical_h = 1080;
    CHECK(tr_portal_match_stream(no_pos, 2, displays, 3, "HDMI-A-1", &exact) == 0 && !exact);

    /* Direct mapping_id match takes precedence */
    snprintf(no_pos[1].mapping_id, sizeof(no_pos[1].mapping_id), "HDMI-A-1");
    CHECK(tr_portal_match_stream(no_pos, 2, displays, 3, "HDMI-A-1", &exact) == 1 && exact);

    /* Empty stream list */
    CHECK(tr_portal_match_stream(streams, 0, displays, 3, "DP-1", &exact) == -1 && !exact);

    /* Real KDE Plasma 6.8 scenario: KScreen reports eDP-1 at (-960, 7) rotated 1200x1920 @ 1.25x
     * and DP-1 at (0, 0) 3840x2160 @ 1.4x, while Portal normalizes origin to (0, 0):
     * DP-1 at (960, 0) and eDP-1 at (0, 7). */
    tr_display_t kde_disp[2];
    make_display(&kde_disp[0], "DP-1",  0,    0, 3840, 2160, 1.4f,  true);
    make_display(&kde_disp[1], "eDP-1", -960, 7, 1200, 1920, 1.25f, false);

    tr_portal_stream_entry_t kde_streams[2];
    memset(kde_streams, 0, sizeof(kde_streams));
    kde_streams[0].node_id = 106;
    kde_streams[0].pos_x = 960;
    kde_streams[0].pos_y = 0;
    kde_streams[0].logical_w = 2743;
    kde_streams[0].logical_h = 1543;
    kde_streams[0].has_position = true;

    kde_streams[1].node_id = 101;
    kde_streams[1].pos_x = 0;
    kde_streams[1].pos_y = 7;
    kde_streams[1].logical_w = 960;
    kde_streams[1].logical_h = 1536;
    kde_streams[1].has_position = true;

    CHECK(tr_portal_match_stream(kde_streams, 2, kde_disp, 2, "DP-1", &exact) == 0 && exact);
    CHECK(tr_portal_match_stream(kde_streams, 2, kde_disp, 2, "eDP-1", &exact) == 1 && exact);

    printf("test_portal_streams: OK\n");
    return 0;
}
