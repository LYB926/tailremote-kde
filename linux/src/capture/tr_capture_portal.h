#pragma once

#include "tr_capture.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_capture_portal tr_capture_portal_t;

tr_capture_portal_t *tr_capture_portal_create(const char *display_id, int target_fps,
                                              tr_frame_cb on_frame, tr_cursor_cb on_cursor,
                                              void *userdata);
int tr_capture_portal_start(tr_capture_portal_t *cap);
void tr_capture_portal_stop(tr_capture_portal_t *cap);
void tr_capture_portal_set_show_cursor(tr_capture_portal_t *cap, bool show);
void tr_capture_portal_disable_dmabuf(tr_capture_portal_t *cap);
void tr_capture_portal_request_settle(tr_capture_portal_t *cap);
void tr_capture_portal_destroy(tr_capture_portal_t *cap);

#ifdef __cplusplus
}
#endif
