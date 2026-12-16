#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_portal_session tr_portal_session_t;

typedef struct {
    uint32_t node_id;
    int32_t  logical_w;
    int32_t  logical_h;
    int32_t  pos_x;
    int32_t  pos_y;
    bool     has_position;
    uint32_t devices;
    char     mapping_id[128];
    bool     remote_desktop;
    bool     cursor_embedded;
} tr_portal_stream_info_t;

/* Open a combined RemoteDesktop+ScreenCast (or ScreenCast-only fallback) portal session.
 * Loads restore_token from portal.json unless force_reprompt is true, and persists the
 * rotated restore_token on success. Returns refcounted handle (refcount = 1), or NULL. */
tr_portal_session_t *tr_portal_session_open(bool want_remote_desktop,
                                            bool show_cursor,
                                            bool force_reprompt,
                                            int consent_timeout_sec);

/* Reference counting */
tr_portal_session_t *tr_portal_session_ref(tr_portal_session_t *s);
void tr_portal_session_unref(tr_portal_session_t *s);

/* Track active host portal session so fallback input can share it with capture. */
void tr_portal_session_set_active(tr_portal_session_t *s);
tr_portal_session_t *tr_portal_session_acquire_active(void);

/* Query negotiated PipeWire node & geometry metadata. */
bool tr_portal_session_info(const tr_portal_session_t *s, tr_portal_stream_info_t *out);

/* Take ownership of the PipeWire remote FD (returns >= 0 once, then -1). */
int tr_portal_session_take_pw_fd(tr_portal_session_t *s);

/* True while the Portal session is still alive (not closed by compositor/user). */
bool tr_portal_session_alive(tr_portal_session_t *s);

/* Request EIS Unix FD via RemoteDesktop.ConnectToEIS. Caller owns returned FD (>= 0). */
int tr_portal_session_connect_eis(tr_portal_session_t *s);

/* Portal RemoteDesktop D-Bus input fallback methods (only valid when ConnectToEIS was not called). */
int tr_portal_session_notify_pointer_abs(tr_portal_session_t *s, double logical_x, double logical_y);
int tr_portal_session_notify_pointer_button(tr_portal_session_t *s, int32_t evdev_btn, bool pressed);
int tr_portal_session_notify_pointer_axis(tr_portal_session_t *s, double dx, double dy);
int tr_portal_session_notify_key(tr_portal_session_t *s, int32_t evdev_keycode, bool pressed);

/* Interactive local authorization helper for `tailremote authorize`. Returns 0 on success. */
int tr_portal_session_authorize(bool force_reprompt);

/* Lightweight D-Bus ScreenSaver idle inhibitor (org.freedesktop.ScreenSaver.Inhibit). */
typedef struct tr_dbus_idle_inhibit tr_dbus_idle_inhibit_t;
tr_dbus_idle_inhibit_t *tr_dbus_idle_inhibit_create(void);
void tr_dbus_idle_inhibit_set(tr_dbus_idle_inhibit_t *inh, bool active);
void tr_dbus_idle_inhibit_destroy(tr_dbus_idle_inhibit_t *inh);

#ifdef __cplusplus
}
#endif
