#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_tray_sni tr_tray_sni_t;

typedef void (*tr_tray_quit_cb)(void *userdata);

/* Start a KDE StatusNotifierItem (SNI) + dbusmenu system tray thread over libdbus-1.
 * Returns NULL if D-Bus is unavailable or disabled via TAILREMOTE_NO_TRAY=1. */
tr_tray_sni_t *tr_tray_sni_start(uint16_t host_port,
                                 const char *initial_url,
                                 tr_tray_quit_cb on_quit,
                                 void *userdata);

/* Update tooltip URL and active viewer connection count (emits SNI NewToolTip). */
void tr_tray_sni_update(tr_tray_sni_t *tray, const char *url, int connections);

/* Stop tray thread and release D-Bus resources. */
void tr_tray_sni_destroy(tr_tray_sni_t *tray);

#ifdef __cplusplus
}
#endif
