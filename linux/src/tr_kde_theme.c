#include "tr_kde_theme.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) ++s;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

/* Parse KDE decimal RGB triple "R,G,B" (or "R,G,B,A") into "#RRGGBB". */
static bool parse_kde_rgb_to_hex(const char *val, char *hex_out, size_t cap) {
    if (!val || !hex_out || cap < 8) return false;
    int r = -1, g = -1, b = -1;
    if (sscanf(val, " %d , %d , %d", &r, &g, &b) != 3) {
        return false;
    }
    if (r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) {
        return false;
    }
    snprintf(hex_out, cap, "#%02x%02x%02x", r, g, b);
    return true;
}

bool tr_kde_theme_config_dir(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        int n = snprintf(out, cap, "%s", xdg);
        return n > 0 && (size_t)n < cap;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    int n = snprintf(out, cap, "%s/.config", home);
    return n > 0 && (size_t)n < cap;
}

bool tr_kde_theme_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("TAILREMOTE_KDEGLOBALS_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_kde_theme_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/kdeglobals", dir);
    return n > 0 && (size_t)n < cap;
}

enum {
    SEC_NONE = 0,
    SEC_WINDOW,
    SEC_VIEW,
    SEC_SELECTION,
    SEC_GENERAL,
    SEC_KDE,
};

bool tr_kde_theme_parse_file(const char *path, tr_omarchy_theme_t *out) {
    if (!path || !path[0] || !out) return false;
    memset(out, 0, sizeof(*out));

    FILE *f = fopen(path, "r");
    if (!f) return false;

    int sec = SEC_NONE;
    char explicit_accent[16] = {0};
    char scheme_name[64] = {0};
    char laf_name[64] = {0};
    char line[512];

    while (fgets(line, sizeof(line), f)) {
        char *p = trim_ws(line);
        if (!*p || *p == '#' || *p == ';') continue;

        if (*p == '[') {
            char *rb = strchr(p, ']');
            if (!rb) {
                sec = SEC_NONE;
                continue;
            }
            *rb = '\0';
            const char *sname = p + 1;
            if (strcmp(sname, "Colors:Window") == 0) sec = SEC_WINDOW;
            else if (strcmp(sname, "Colors:View") == 0) sec = SEC_VIEW;
            else if (strcmp(sname, "Colors:Selection") == 0) sec = SEC_SELECTION;
            else if (strcmp(sname, "General") == 0) sec = SEC_GENERAL;
            else if (strcmp(sname, "KDE") == 0) sec = SEC_KDE;
            else sec = SEC_NONE;
            continue;
        }

        if (sec == SEC_NONE) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_ws(p);
        char *val = trim_ws(eq + 1);
        if (!*key || !*val) continue;

        char hex[16];
        if (sec == SEC_WINDOW) {
            if (strcmp(key, "BackgroundNormal") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->bg, sizeof(out->bg), "%s", hex);
            } else if (strcmp(key, "ForegroundNormal") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->fg, sizeof(out->fg), "%s", hex);
            } else if (strcmp(key, "ForegroundInactive") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->color8, sizeof(out->color8), "%s", hex);
            } else if (strcmp(key, "ForegroundNegative") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->color1, sizeof(out->color1), "%s", hex);
            } else if (strcmp(key, "ForegroundPositive") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->color2, sizeof(out->color2), "%s", hex);
            } else if (strcmp(key, "ForegroundNeutral") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->color3, sizeof(out->color3), "%s", hex);
            } else if (strcmp(key, "ForegroundActive") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->color4, sizeof(out->color4), "%s", hex);
            }
        } else if (sec == SEC_VIEW) {
            if (strcmp(key, "BackgroundNormal") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->surface, sizeof(out->surface), "%s", hex);
            }
        } else if (sec == SEC_SELECTION) {
            if (strcmp(key, "BackgroundNormal") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(out->accent, sizeof(out->accent), "%s", hex);
            }
        } else if (sec == SEC_GENERAL) {
            if (strcmp(key, "AccentColor") == 0 && parse_kde_rgb_to_hex(val, hex, sizeof(hex))) {
                snprintf(explicit_accent, sizeof(explicit_accent), "%s", hex);
            } else if (strcmp(key, "ColorScheme") == 0) {
                snprintf(scheme_name, sizeof(scheme_name), "%s", val);
            }
        } else if (sec == SEC_KDE) {
            if (strcmp(key, "LookAndFeelPackage") == 0) {
                snprintf(laf_name, sizeof(laf_name), "%s", val);
            }
        }
    }

    fclose(f);

    if (!out->bg[0] || !out->fg[0]) {
        return false;
    }
    if (explicit_accent[0]) {
        snprintf(out->accent, sizeof(out->accent), "%s", explicit_accent);
    } else if (!out->accent[0]) {
        snprintf(out->accent, sizeof(out->accent), "%s", out->color4[0] ? out->color4 : "#3daee9");
    }
    if (!out->surface[0]) {
        snprintf(out->surface, sizeof(out->surface), "%s", out->bg);
    }

    if (scheme_name[0]) {
        snprintf(out->theme_name, sizeof(out->theme_name), "%s", scheme_name);
    } else if (strstr(laf_name, "breezedark") != NULL) {
        snprintf(out->theme_name, sizeof(out->theme_name), "Breeze Dark");
    } else if (strstr(laf_name, "breeze") != NULL) {
        snprintf(out->theme_name, sizeof(out->theme_name), "Breeze");
    } else {
        snprintf(out->theme_name, sizeof(out->theme_name), "KDE Plasma");
    }

    out->detected = true;
    return true;
}

bool tr_kde_theme_read(tr_omarchy_theme_t *out) {
    char path[PATH_MAX];
    if (!tr_kde_theme_path(path, sizeof(path))) {
        return false;
    }
    return tr_kde_theme_parse_file(path, out);
}
