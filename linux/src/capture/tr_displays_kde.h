#pragma once

#include "tr_capture.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Parse `kscreen-doctor -j` JSON output into tr_display_t array.
 * Returns count written (>= 0), or -1 on invalid JSON. */
int tr_displays_kde_parse_json(const char *json, size_t json_len,
                               tr_display_t *out, int max_out);

/* Enumerate active KDE/Wayland displays (`kscreen-doctor -j`, fallback to wl_output). */
int tr_displays_kde_list(tr_display_t *out, int max_out);

/* Compute the logical desktop bounding box and target display logical rectangle
 * for multi-monitor uinput absolute pointer mapping. */
bool tr_displays_kde_map_geometry(const tr_display_t *displays, int count,
                                  const char *display_id,
                                  double *out_desk_x, double *out_desk_y,
                                  double *out_desk_w, double *out_desk_h,
                                  double *out_mon_x, double *out_mon_y,
                                  double *out_mon_w, double *out_mon_h);

#ifdef __cplusplus
}
#endif
