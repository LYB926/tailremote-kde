#pragma once

#include "tr_omarchy.h"

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Resolve the directory containing kdeglobals ($XDG_CONFIG_HOME or ~/.config). */
bool tr_kde_theme_config_dir(char *out, size_t cap);

/* Resolve path to kdeglobals ($TAILREMOTE_KDEGLOBALS_PATH or <config_dir>/kdeglobals). */
bool tr_kde_theme_path(char *out, size_t cap);

/* Parse a KDE kdeglobals file into tr_omarchy_theme_t (returns true when valid bg+fg found). */
bool tr_kde_theme_parse_file(const char *path, tr_omarchy_theme_t *out);

/* Read current KDE Plasma color scheme from kdeglobals if present. */
bool tr_kde_theme_read(tr_omarchy_theme_t *out);

#ifdef __cplusplus
}
#endif
