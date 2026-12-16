#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TR_PORTAL_DEFAULT_APP_ID "tailremote"

typedef struct {
    char restore_token[1024];
    char virtual_restore_token[1024];
    char app_id[128];
    bool has_geometry;
    int32_t pos_x;
    int32_t pos_y;
    int32_t logical_w;
    int32_t logical_h;
} tr_portal_store_t;

/* Resolve `~/.config/tailremote/portal.json` (or TAILREMOTE_PORTAL_PATH override). */
bool tr_portal_store_path(char *out, size_t cap);

/* Resolve active Portal app_id (TAILREMOTE_PORTAL_APP_ID or TR_PORTAL_DEFAULT_APP_ID). */
void tr_portal_resolve_app_id(char *out, size_t cap);

/* Load portal.json into *out (zeroes *out first). Returns true if file existed and parsed. */
bool tr_portal_store_load(tr_portal_store_t *out);

/* Atomically write portal.json with 0600 permissions. */
bool tr_portal_store_save(const tr_portal_store_t *in);

/* Clear stored physical restore_token while preserving app_id and virtual_restore_token. */
bool tr_portal_store_clear_token(void);

/* Clear stored virtual_restore_token while preserving app_id and physical restore_token. */
bool tr_portal_store_clear_virtual_token(void);

#ifdef __cplusplus
}
#endif
