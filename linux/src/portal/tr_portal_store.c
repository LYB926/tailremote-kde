#include "tr_portal_store.h"
#include "tr_json.h"
#include "tr_settings.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool tr_portal_store_path(char *out, size_t cap) {
    if (!out || cap == 0) return false;
    const char *override = getenv("TAILREMOTE_PORTAL_PATH");
    if (override && override[0]) {
        int n = snprintf(out, cap, "%s", override);
        return n > 0 && (size_t)n < cap;
    }
    char dir[PATH_MAX];
    if (!tr_settings_config_dir(dir, sizeof(dir))) return false;
    int n = snprintf(out, cap, "%s/portal.json", dir);
    return n > 0 && (size_t)n < cap;
}

void tr_portal_resolve_app_id(char *out, size_t cap) {
    if (!out || cap == 0) return;
    const char *env_id = getenv("TAILREMOTE_PORTAL_APP_ID");
    if (env_id && env_id[0] && strlen(env_id) < cap) {
        snprintf(out, cap, "%s", env_id);
        return;
    }
    snprintf(out, cap, "%s", TR_PORTAL_DEFAULT_APP_ID);
}

bool tr_portal_store_load(tr_portal_store_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    tr_portal_resolve_app_id(out->app_id, sizeof(out->app_id));

    char path[PATH_MAX];
    if (!tr_portal_store_path(path, sizeof(path))) return false;

    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    enum { kMaxBytes = 32768 };
    char *buf = (char *)malloc(kMaxBytes);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t n = fread(buf, 1, kMaxBytes - 1, fp);
    fclose(fp);
    if (n == 0) {
        free(buf);
        return false;
    }
    buf[n] = '\0';

    tr_jv_t *root = tr_json_parse(buf, n);
    free(buf);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return false;
    }

    const char *tok = tr_jv_str(tr_jv_get(root, "restoreToken"), "");
    if (tok[0]) {
        snprintf(out->restore_token, sizeof(out->restore_token), "%s", tok);
    }

    const char *vtok = tr_jv_str(tr_jv_get(root, "virtualRestoreToken"), "");
    if (vtok[0]) {
        snprintf(out->virtual_restore_token, sizeof(out->virtual_restore_token), "%s", vtok);
    }

    const char *saved_app = tr_jv_str(tr_jv_get(root, "appId"), "");
    if (saved_app[0]) {
        /* If user explicitly switched app_id, invalidate tokens from a different app_id */
        if (strcmp(saved_app, out->app_id) != 0) {
            out->restore_token[0] = '\0';
            out->virtual_restore_token[0] = '\0';
        }
    }

    const tr_jv_t *geom = tr_jv_get(root, "geometry");
    if (tr_jv_is_obj(geom)) {
        out->has_geometry = true;
        out->pos_x = (int32_t)tr_jv_i64(tr_jv_get(geom, "x"), 0);
        out->pos_y = (int32_t)tr_jv_i64(tr_jv_get(geom, "y"), 0);
        out->logical_w = (int32_t)tr_jv_i64(tr_jv_get(geom, "width"), 0);
        out->logical_h = (int32_t)tr_jv_i64(tr_jv_get(geom, "height"), 0);
    }

    tr_json_free(root);
    return true;
}

bool tr_portal_store_save(const tr_portal_store_t *in) {
    if (!in) return false;
    char path[PATH_MAX];
    if (!tr_portal_store_path(path, sizeof(path))) return false;

    int lock_fd = tr_settings_lock_acquire(path);
    if (lock_fd < 0) return false;

    char app_id[128];
    if (in->app_id[0]) {
        snprintf(app_id, sizeof(app_id), "%s", in->app_id);
    } else {
        tr_portal_resolve_app_id(app_id, sizeof(app_id));
    }

    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_str(&jb, "appId", app_id);
    tr_jb_kv_str(&jb, "restoreToken", in->restore_token);
    if (in->virtual_restore_token[0]) {
        tr_jb_kv_str(&jb, "virtualRestoreToken", in->virtual_restore_token);
    }
    if (in->has_geometry) {
        tr_jb_kv_obj_begin(&jb, "geometry");
        tr_jb_kv_int(&jb, "x", in->pos_x);
        tr_jb_kv_int(&jb, "y", in->pos_y);
        tr_jb_kv_int(&jb, "width", in->logical_w);
        tr_jb_kv_int(&jb, "height", in->logical_h);
        tr_jb_obj_end(&jb);
    }
    tr_jb_obj_end(&jb);

    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    bool ok = false;
    if (json) {
        ok = tr_settings_write_atomic_0600(path, json, len);
        free(json);
    }

    tr_settings_lock_release(lock_fd);
    return ok;
}

bool tr_portal_store_clear_token(void) {
    tr_portal_store_t st;
    (void)tr_portal_store_load(&st);
    st.restore_token[0] = '\0';
    st.has_geometry = false;
    return tr_portal_store_save(&st);
}

bool tr_portal_store_clear_virtual_token(void) {
    tr_portal_store_t st;
    (void)tr_portal_store_load(&st);
    st.virtual_restore_token[0] = '\0';
    return tr_portal_store_save(&st);
}
