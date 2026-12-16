#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_BACKEND_HYPRLAND = 0,
    TR_BACKEND_PORTAL   = 1,
} tr_desktop_backend_t;

/* Pure backend resolution helper for deterministic unit testing. */
tr_desktop_backend_t tr_desktop_backend_resolve(const char *env_override,
                                                const char *xdg_current_desktop,
                                                const char *hyprland_sig,
                                                bool has_portal_compiled);

/* Runtime active backend (reads TAILREMOTE_BACKEND, XDG_CURRENT_DESKTOP, HYPRLAND_INSTANCE_SIGNATURE). */
tr_desktop_backend_t tr_desktop_backend_active(void);

const char *tr_desktop_backend_name(tr_desktop_backend_t backend);

/* True when running inside a KDE Plasma session (XDG_CURRENT_DESKTOP / XDG_SESSION_DESKTOP). */
bool tr_desktop_is_kde(void);

#ifdef __cplusplus
}
#endif
