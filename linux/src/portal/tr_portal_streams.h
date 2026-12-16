#pragma once

#include "tr_capture.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_PORTAL_MAX_STREAMS 8

typedef struct {
    uint32_t node_id;
    int32_t  logical_w;
    int32_t  logical_h;
    int32_t  pos_x;
    int32_t  pos_y;
    bool     has_position;
    char     mapping_id[128];
} tr_portal_stream_entry_t;

/* Match requested display_id against negotiated Portal ScreenCast streams using
 * display logical geometry (x, y, width/scale, height/scale).
 * Returns index in [0, stream_count - 1], or -1 if no valid stream exists.
 * Sets *out_exact = true when a display matched unambiguously by mapping_id or geometry. */
int tr_portal_match_stream(const tr_portal_stream_entry_t *streams, int stream_count,
                           const tr_display_t *displays, int display_count,
                           const char *display_id, bool *out_exact);

#ifdef __cplusplus
}
#endif
