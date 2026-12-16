#pragma once

#include "portal/tr_portal_streams.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_portal_session tr_portal_session_t;

typedef enum {
    TR_PORTAL_SOURCE_MONITOR = 1u,
    TR_PORTAL_SOURCE_WINDOW  = 2u,
    TR_PORTAL_SOURCE_VIRTUAL = 4u,
} tr_portal_source_type_t;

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
    uint32_t source_types;
    int      stream_count;
    tr_portal_stream_entry_t streams[TR_PORTAL_MAX_STREAMS];
} tr_portal_stream_info_t;

/* Extended Portal session opener supporting MONITOR / VIRTUAL sources and multi-monitor streams.
 * Loads restore_token (or virtual_restore_token for VIRTUAL) from portal.json unless
 * force_reprompt is true, and persists the rotated token on success. */
tr_portal_session_t *tr_portal_session_open_ex(uint32_t source_types,
                                               bool want_remote_desktop,
                                               bool show_cursor,
                                               bool multiple,
                                               bool force_reprompt,
                                               int consent_timeout_sec);

/* Convenience wrapper for physical monitor RemoteDesktop+ScreenCast session. */
tr_portal_session_t *tr_portal_session_open(bool want_remote_desktop,
                                            bool show_cursor,
                                            bool force_reprompt,
                                            int consent_timeout_sec);

/* Reference counting */
tr_portal_session_t *tr_portal_session_ref(tr_portal_session_t *s);
void tr_portal_session_unref(tr_portal_session_t *s);

/* Track active host portal session so fallback input and multi-monitor switches can share it. */
void tr_portal_session_set_active(tr_portal_session_t *s);
void tr_portal_session_clear_active_if(tr_portal_session_t *s);
tr_portal_session_t *tr_portal_session_acquire_active(void);

/* Query negotiated PipeWire node & geometry metadata. */
bool tr_portal_session_info(const tr_portal_session_t *s, tr_portal_stream_info_t *out);

/* Select the stream matching display_id from an open session (using KDE display geometry).
 * Sets *out_exact = true when display_id matched unambiguously. */
bool tr_portal_session_select_stream(const tr_portal_session_t *s,
                                     const char *display_id,
                                     tr_portal_stream_entry_t *out,
                                     bool *out_exact);

/* Open a fresh PipeWire remote FD via ScreenCast.OpenPipeWireRemote (caller owns FD). */
int tr_portal_session_open_pw_fd(tr_portal_session_t *s);

/* Take ownership of the initial PipeWire remote FD (falls back to open_pw_fd if already taken). */
int tr_portal_session_take_pw_fd(tr_portal_session_t *s);

/* True while the Portal session is still alive (not closed by compositor/user). */
bool tr_portal_session_alive(tr_portal_session_t *s);

/* Portal VIRTUAL virtual monitor lifecycle (kept alive until removed or host stops). */
int tr_portal_virtual_ensure(int width, int height, int fps, float scale, bool headless,
                             char *out_name, size_t out_cap);
int tr_portal_virtual_remove(const char *name);
tr_portal_session_t *tr_portal_virtual_acquire(const char *display_id);

/* Request EIS Unix FD via RemoteDesktop.ConnectToEIS. Caller owns returned FD (>= 0). */
int tr_portal_session_connect_eis(tr_portal_session_t *s);

/* Portal RemoteDesktop D-Bus input fallback methods (only valid when ConnectToEIS was not called). */
int tr_portal_session_notify_pointer_abs(tr_portal_session_t *s, double logical_x, double logical_y);
int tr_portal_session_notify_pointer_button(tr_portal_session_t *s, int32_t evdev_btn, bool pressed);
int tr_portal_session_notify_pointer_axis(tr_portal_session_t *s, double dx, double dy);
int tr_portal_session_notify_key(tr_portal_session_t *s, int32_t evdev_keycode, bool pressed);

/* Interactive local authorization helper for `tailremote authorize`. Returns 0 on success. */
int tr_portal_session_authorize(bool force_reprompt);
int tr_portal_authorize_headless(void);

/* Lightweight D-Bus ScreenSaver idle inhibitor (org.freedesktop.ScreenSaver.Inhibit). */
typedef struct tr_dbus_idle_inhibit tr_dbus_idle_inhibit_t;
tr_dbus_idle_inhibit_t *tr_dbus_idle_inhibit_create(void);
void tr_dbus_idle_inhibit_set(tr_dbus_idle_inhibit_t *inh, bool active);
void tr_dbus_idle_inhibit_destroy(tr_dbus_idle_inhibit_t *inh);

#ifdef __cplusplus
}
#endif
