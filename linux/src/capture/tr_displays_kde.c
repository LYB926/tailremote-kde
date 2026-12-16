#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_displays_kde.h"
#include "tr_json.h"
#include "tr_proc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wayland-client.h>

enum {
    TR_KSCREEN_TIMEOUT_MS = 2000,
    TR_KSCREEN_MAX_BYTES  = 1024 * 1024,
    TR_WL_OUT_MAX         = 16,
};

static bool is_virtual_output_name(const char *name) {
    if (!name || !name[0]) return false;
    return strncasecmp(name, "Virtual", 7) == 0 ||
           strncasecmp(name, "HEADLESS", 8) == 0 ||
           strcmp(name, "TAILREMOTE") == 0;
}

static int32_t find_mode_refresh_hz(const tr_jv_t *output_obj, const char *cur_mode_id) {
    if (!cur_mode_id || !cur_mode_id[0]) {
        return 60;
    }
    const tr_jv_t *modes = tr_jv_get(output_obj, "modes");
    if (!tr_jv_is_arr(modes)) {
        return 60;
    }
    size_t n = tr_jv_len(modes);
    for (size_t i = 0; i < n; ++i) {
        const tr_jv_t *m = tr_jv_at(modes, i);
        if (!tr_jv_is_obj(m)) continue;
        const char *mid = tr_jv_str(tr_jv_get(m, "id"), "");
        if (strcmp(mid, cur_mode_id) == 0) {
            double hz = tr_jv_num(tr_jv_get(m, "refreshRate"), 60.0);
            int32_t rounded = (int32_t)lround(hz);
            return rounded > 0 ? rounded : 60;
        }
    }
    return 60;
}

int tr_displays_kde_parse_json(const char *json, size_t json_len,
                               tr_display_t *out, int max_out) {
    if (!json || json_len == 0 || !out || max_out <= 0) {
        return -1;
    }

    tr_jv_t *root = tr_json_parse(json, json_len);
    if (!tr_jv_is_obj(root)) {
        tr_json_free(root);
        return -1;
    }

    const tr_jv_t *outputs = tr_jv_get(root, "outputs");
    if (!tr_jv_is_arr(outputs)) {
        tr_json_free(root);
        return -1;
    }

    int count = 0;
    int primary_idx = -1;
    int64_t best_priority = 0;

    size_t n = tr_jv_len(outputs);
    for (size_t i = 0; i < n && count < max_out; ++i) {
        const tr_jv_t *o = tr_jv_at(outputs, i);
        if (!tr_jv_is_obj(o)) continue;

        bool connected = tr_jv_bool(tr_jv_get(o, "connected"), true);
        bool enabled   = tr_jv_bool(tr_jv_get(o, "enabled"), false);
        if (!connected || !enabled) continue;

        const char *name = tr_jv_str(tr_jv_get(o, "name"), "");
        const tr_jv_t *sz = tr_jv_get(o, "size");
        int32_t w = (int32_t)tr_jv_i64(tr_jv_get(sz, "width"), 0);
        int32_t h = (int32_t)tr_jv_i64(tr_jv_get(sz, "height"), 0);
        if (!name[0] || w <= 0 || h <= 0) continue;

        int64_t rot = tr_jv_i64(tr_jv_get(o, "rotation"), 1);
        /* KScreen rotation bitmask: 1=None, 2=Left(90), 4=Inverted(180), 8=Right(270) */
        if (rot == 2 || rot == 8) {
            int32_t tmp = w;
            w = h;
            h = tmp;
        }

        const tr_jv_t *pos = tr_jv_get(o, "pos");
        int32_t x = (int32_t)tr_jv_i64(tr_jv_get(pos, "x"), 0);
        int32_t y = (int32_t)tr_jv_i64(tr_jv_get(pos, "y"), 0);

        double scale = tr_jv_num(tr_jv_get(o, "scale"), 1.0);
        if (scale <= 0.05) scale = 1.0;

        const char *cur_mode = tr_jv_str(tr_jv_get(o, "currentModeId"), "");
        int32_t hz = find_mode_refresh_hz(o, cur_mode);

        tr_display_t disp;
        memset(&disp, 0, sizeof(disp));
        snprintf(disp.id, sizeof(disp.id), "%s", name);
        snprintf(disp.name, sizeof(disp.name), "%s", name);
        disp.x = x;
        disp.y = y;
        disp.width = w;
        disp.height = h;
        disp.refresh_hz = hz;
        disp.scale = (float)scale;
        disp.headless = is_virtual_output_name(name);

        int64_t prio = tr_jv_i64(tr_jv_get(o, "priority"), 0);
        if (prio > 0 && (primary_idx < 0 || prio < best_priority)) {
            primary_idx = count;
            best_priority = prio;
        }

        out[count++] = disp;
    }

    if (count > 0) {
        if (primary_idx < 0) primary_idx = 0;
        out[primary_idx].primary = true;
    }

    tr_json_free(root);
    return count;
}

/* ---------- Wayland wl_output fallback ---------- */

typedef struct {
    struct wl_output *proxy;
    tr_display_t disp;
    bool has_mode;
} wl_out_item_t;

typedef struct {
    wl_out_item_t items[TR_WL_OUT_MAX];
    int count;
} wl_out_enum_t;

static void on_out_geometry(void *data, struct wl_output *out,
                            int32_t x, int32_t y, int32_t pw, int32_t ph,
                            int32_t subpixel, const char *make, const char *model,
                            int32_t transform) {
    (void)out; (void)pw; (void)ph; (void)subpixel;
    wl_out_item_t *it = (wl_out_item_t *)data;
    it->disp.x = x;
    it->disp.y = y;
    if (!it->disp.name[0]) {
        if (make && make[0] && model && model[0]) {
            snprintf(it->disp.name, sizeof(it->disp.name), "%s %s", make, model);
        } else if (model && model[0]) {
            snprintf(it->disp.name, sizeof(it->disp.name), "%s", model);
        }
    }
    if ((transform & 1) != 0 && it->has_mode) {
        int32_t tmp = it->disp.width;
        it->disp.width = it->disp.height;
        it->disp.height = tmp;
    }
}

static void on_out_mode(void *data, struct wl_output *out, uint32_t flags,
                        int32_t width, int32_t height, int32_t refresh_mhz) {
    (void)out;
    wl_out_item_t *it = (wl_out_item_t *)data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        it->disp.width = width;
        it->disp.height = height;
        it->disp.refresh_hz = (refresh_mhz > 0) ? (int32_t)lround((double)refresh_mhz / 1000.0) : 60;
        it->has_mode = true;
    }
}

static void on_out_done(void *data, struct wl_output *out) {
    (void)data; (void)out;
}

static void on_out_scale(void *data, struct wl_output *out, int32_t factor) {
    (void)out;
    wl_out_item_t *it = (wl_out_item_t *)data;
    if (factor > 0) {
        it->disp.scale = (float)factor;
    }
}

static void on_out_name(void *data, struct wl_output *out, const char *name) {
    (void)out;
    wl_out_item_t *it = (wl_out_item_t *)data;
    if (name && name[0]) {
        snprintf(it->disp.id, sizeof(it->disp.id), "%s", name);
        if (!it->disp.name[0]) {
            snprintf(it->disp.name, sizeof(it->disp.name), "%s", name);
        }
        it->disp.headless = is_virtual_output_name(name);
    }
}

static void on_out_description(void *data, struct wl_output *out, const char *desc) {
    (void)out;
    wl_out_item_t *it = (wl_out_item_t *)data;
    if (desc && desc[0]) {
        snprintf(it->disp.name, sizeof(it->disp.name), "%s", desc);
    }
}

static const struct wl_output_listener k_wl_out_listener = {
    .geometry    = on_out_geometry,
    .mode        = on_out_mode,
    .done        = on_out_done,
    .scale       = on_out_scale,
    .name        = on_out_name,
    .description = on_out_description,
};

static void on_reg_global(void *data, struct wl_registry *reg, uint32_t name,
                          const char *iface, uint32_t version) {
    wl_out_enum_t *en = (wl_out_enum_t *)data;
    if (strcmp(iface, wl_output_interface.name) == 0 && en->count < TR_WL_OUT_MAX) {
        uint32_t bind_ver = version >= 4 ? 4 : version;
        wl_out_item_t *it = &en->items[en->count++];
        memset(it, 0, sizeof(*it));
        it->disp.scale = 1.0f;
        it->disp.refresh_hz = 60;
        it->proxy = wl_registry_bind(reg, name, &wl_output_interface, bind_ver);
        if (it->proxy) {
            wl_output_add_listener(it->proxy, &k_wl_out_listener, it);
        }
    }
}

static void on_reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg; (void)name;
}

static const struct wl_registry_listener k_reg_listener = {
    .global        = on_reg_global,
    .global_remove = on_reg_remove,
};

static int list_displays_wl_output(tr_display_t *out, int max_out) {
    struct wl_display *dpy = wl_display_connect(NULL);
    if (!dpy) {
        return -1;
    }

    wl_out_enum_t en;
    memset(&en, 0, sizeof(en));

    struct wl_registry *reg = wl_display_get_registry(dpy);
    if (!reg) {
        wl_display_disconnect(dpy);
        return -1;
    }
    wl_registry_add_listener(reg, &k_reg_listener, &en);
    wl_display_roundtrip(dpy);
    wl_display_roundtrip(dpy);

    int count = 0;
    for (int i = 0; i < en.count && count < max_out; ++i) {
        wl_out_item_t *it = &en.items[i];
        if (it->has_mode && it->disp.width > 0 && it->disp.height > 0) {
            if (!it->disp.id[0]) {
                snprintf(it->disp.id, sizeof(it->disp.id), "WL-%d", i + 1);
            }
            if (!it->disp.name[0]) {
                size_t id_len = strlen(it->disp.id);
                if (id_len >= sizeof(it->disp.name)) id_len = sizeof(it->disp.name) - 1;
                memcpy(it->disp.name, it->disp.id, id_len);
                it->disp.name[id_len] = '\0';
            }
            out[count++] = it->disp;
        }
        if (it->proxy) {
            wl_output_destroy(it->proxy);
        }
    }

    wl_registry_destroy(reg);
    wl_display_disconnect(dpy);

    if (count > 0) {
        out[0].primary = true;
    }
    return count;
}

int tr_displays_kde_list(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) {
        return -1;
    }

    const char *argv[] = {"kscreen-doctor", "-j", NULL};
    char *json = NULL;
    size_t json_len = 0;
    int exit_code = -1;
    if (tr_proc_capture(argv, TR_KSCREEN_TIMEOUT_MS, TR_KSCREEN_MAX_BYTES,
                        false, &json, &json_len, &exit_code) == 0 &&
        exit_code == 0 && json && json_len > 0) {
        int n = tr_displays_kde_parse_json(json, json_len, out, max_out);
        free(json);
        if (n > 0) {
            return n;
        }
    } else {
        free(json);
    }

    return list_displays_wl_output(out, max_out);
}

bool tr_displays_kde_map_geometry(const tr_display_t *displays, int count,
                                  const char *display_id,
                                  double *out_desk_x, double *out_desk_y,
                                  double *out_desk_w, double *out_desk_h,
                                  double *out_mon_x, double *out_mon_y,
                                  double *out_mon_w, double *out_mon_h) {
    if (!displays || count <= 0) {
        return false;
    }

    int target_idx = -1;
    int primary_idx = -1;
    double min_x = 0.0, min_y = 0.0, max_x = 0.0, max_y = 0.0;
    bool have_bounds = false;

    for (int i = 0; i < count; ++i) {
        const tr_display_t *d = &displays[i];
        if (d->width <= 0 || d->height <= 0) continue;

        double scale = (d->scale > 0.05f) ? (double)d->scale : 1.0;
        double lx = (double)d->x;
        double ly = (double)d->y;
        double lw = (double)d->width / scale;
        double lh = (double)d->height / scale;

        if (!have_bounds) {
            min_x = lx;
            min_y = ly;
            max_x = lx + lw;
            max_y = ly + lh;
            have_bounds = true;
        } else {
            if (lx < min_x) min_x = lx;
            if (ly < min_y) min_y = ly;
            if (lx + lw > max_x) max_x = lx + lw;
            if (ly + lh > max_y) max_y = ly + lh;
        }

        if (d->primary && primary_idx < 0) {
            primary_idx = i;
        }
        if (display_id && display_id[0] && strcmp(d->id, display_id) == 0) {
            target_idx = i;
        }
    }

    if (!have_bounds || max_x <= min_x || max_y <= min_y) {
        return false;
    }

    if (target_idx < 0) {
        target_idx = (primary_idx >= 0) ? primary_idx : 0;
    }

    const tr_display_t *t = &displays[target_idx];
    double tscale = (t->scale > 0.05f) ? (double)t->scale : 1.0;
    if (out_desk_x) *out_desk_x = min_x;
    if (out_desk_y) *out_desk_y = min_y;
    if (out_desk_w) *out_desk_w = max_x - min_x;
    if (out_desk_h) *out_desk_h = max_y - min_y;
    if (out_mon_x)  *out_mon_x  = (double)t->x;
    if (out_mon_y)  *out_mon_y  = (double)t->y;
    if (out_mon_w)  *out_mon_w  = (double)t->width / tscale;
    if (out_mon_h)  *out_mon_h  = (double)t->height / tscale;
    return true;
}
