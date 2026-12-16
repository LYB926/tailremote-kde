#include "tr_desktop_backend.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

tr_desktop_backend_t tr_desktop_backend_resolve(const char *env_override,
                                                const char *xdg_current_desktop,
                                                const char *hyprland_sig,
                                                bool has_portal_compiled) {
    if (env_override && env_override[0] != '\0') {
        if (strcasecmp(env_override, "hyprland") == 0 ||
            strcasecmp(env_override, "wlroots") == 0) {
            return TR_BACKEND_HYPRLAND;
        }
        if (strcasecmp(env_override, "portal") == 0 ||
            strcasecmp(env_override, "kde") == 0) {
            return has_portal_compiled ? TR_BACKEND_PORTAL : TR_BACKEND_HYPRLAND;
        }
    }

    if ((hyprland_sig && hyprland_sig[0] != '\0') ||
        str_contains_ci(xdg_current_desktop, "hyprland")) {
        return TR_BACKEND_HYPRLAND;
    }

    if (has_portal_compiled) {
        return TR_BACKEND_PORTAL;
    }

    return TR_BACKEND_HYPRLAND;
}

tr_desktop_backend_t tr_desktop_backend_active(void) {
#ifdef TAILREMOTE_HAS_PORTAL
    const bool has_portal = true;
#else
    const bool has_portal = false;
#endif
    return tr_desktop_backend_resolve(getenv("TAILREMOTE_BACKEND"),
                                      getenv("XDG_CURRENT_DESKTOP"),
                                      getenv("HYPRLAND_INSTANCE_SIGNATURE"),
                                      has_portal);
}

const char *tr_desktop_backend_name(tr_desktop_backend_t backend) {
    switch (backend) {
        case TR_BACKEND_PORTAL:   return "portal";
        case TR_BACKEND_HYPRLAND: return "hyprland";
        default:                  return "unknown";
    }
}

bool tr_desktop_is_kde(void) {
    const char *cur = getenv("XDG_CURRENT_DESKTOP");
    if (str_contains_ci(cur, "kde") || str_contains_ci(cur, "plasma")) {
        return true;
    }
    const char *sess = getenv("XDG_SESSION_DESKTOP");
    if (str_contains_ci(sess, "kde") || str_contains_ci(sess, "plasma")) {
        return true;
    }
    return false;
}
