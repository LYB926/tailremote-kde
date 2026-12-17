#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_portal_session.h"
#include "tr_portal_store.h"
#include "capture/tr_displays_kde.h"
#include "tr_proc.h"

#include <dbus/dbus.h>

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define TR_PORTAL_DEST       "org.freedesktop.portal.Desktop"
#define TR_PORTAL_PATH       "/org/freedesktop/portal/desktop"
#define TR_PORTAL_RD         "org.freedesktop.portal.RemoteDesktop"
#define TR_PORTAL_SC         "org.freedesktop.portal.ScreenCast"
#define TR_PORTAL_REQ        "org.freedesktop.portal.Request"
#define TR_PORTAL_SESS       "org.freedesktop.portal.Session"
#define TR_PORTAL_REGISTRY   "org.freedesktop.host.portal.Registry"
#define TR_DBUS_PROPS        "org.freedesktop.DBus.Properties"

#define TR_SCREENSAVER_DEST  "org.freedesktop.ScreenSaver"
#define TR_SCREENSAVER_PATH  "/ScreenSaver"
#define TR_SCREENSAVER_IFACE "org.freedesktop.ScreenSaver"

struct tr_portal_session {
    atomic_int refcount;
    atomic_bool closed;
    pthread_mutex_t dbus_mu;

    DBusConnection *bus;
    char session_handle[256];
    char restore_token[1024];
    tr_portal_stream_info_t info;
    int pw_fd;
    bool eis_connected;
};

static pthread_once_t g_dbus_threads_once = PTHREAD_ONCE_INIT;
static atomic_uint g_tok_seq = 1;

static pthread_mutex_t g_active_mu = PTHREAD_MUTEX_INITIALIZER;
static tr_portal_session_t *g_active_session = NULL;

static pthread_mutex_t g_virtual_mu = PTHREAD_MUTEX_INITIALIZER;
static tr_portal_session_t *g_virtual_session = NULL;
static char g_virtual_name[64] = {0};

static void init_dbus_threads(void) {
    dbus_threads_init_default();
}

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000LL);
}

/* ---------- D-Bus message builders ---------- */

static void dict_add_str(DBusMessageIter *dict, const char *key, const char *val) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void dict_add_u32(DBusMessageIter *dict, const char *key, dbus_uint32_t val) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "u", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void dict_add_bool(DBusMessageIter *dict, const char *key, dbus_bool_t val) {
    DBusMessageIter entry, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &entry);
    dbus_message_iter_append_basic(&entry, DBUS_TYPE_STRING, &key);
    dbus_message_iter_open_container(&entry, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &val);
    dbus_message_iter_close_container(&entry, &var);
    dbus_message_iter_close_container(dict, &entry);
}

static void make_token(const char *prefix, char *out, size_t cap) {
    unsigned seq = atomic_fetch_add(&g_tok_seq, 1);
    snprintf(out, cap, "tr_%s_%u_%u", prefix, (unsigned)getpid(), seq);
}

static void make_request_path(DBusConnection *bus, const char *tok, char *out, size_t cap) {
    const char *unique = dbus_bus_get_unique_name(bus);
    char sender[128] = {0};
    if (unique && unique[0] == ':') {
        snprintf(sender, sizeof(sender), "%s", unique + 1);
        for (char *p = sender; *p; ++p) {
            if (*p == '.') *p = '_';
        }
    }
    snprintf(out, cap, "/org/freedesktop/portal/desktop/request/%s/%s", sender, tok);
}

static uint32_t get_portal_u32_prop(DBusConnection *bus, const char *iface, const char *prop) {
    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH, TR_DBUS_PROPS, "Get");
    if (!m) return 0;
    if (!dbus_message_append_args(m,
                                  DBUS_TYPE_STRING, &iface,
                                  DBUS_TYPE_STRING, &prop,
                                  DBUS_TYPE_INVALID)) {
        dbus_message_unref(m);
        return 0;
    }
    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, m, 3000, &err);
    dbus_message_unref(m);
    if (!reply) {
        dbus_error_free(&err);
        return 0;
    }

    uint32_t val = 0;
    DBusMessageIter it, var;
    if (dbus_message_iter_init(reply, &it) &&
        dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_recurse(&it, &var);
        if (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_UINT32) {
            dbus_uint32_t u = 0;
            dbus_message_iter_get_basic(&var, &u);
            val = (uint32_t)u;
        }
    }
    dbus_message_unref(reply);
    return val;
}

static void register_portal_app_id(DBusConnection *bus) {
    char app_id[128];
    tr_portal_resolve_app_id(app_id, sizeof(app_id));
    if (!app_id[0]) return;

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_REGISTRY, "Register");
    if (!m) return;
    const char *id_ptr = app_id;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &id_ptr);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&it, &dict);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, m, 3000, &err);
    dbus_message_unref(m);
    if (reply) {
        dbus_message_unref(reply);
    } else {
        /* Non-fatal: older portals (< 1.19) or systemd unit-derived app_id already bound */
        dbus_error_free(&err);
    }
}

static void close_portal_request(DBusConnection *bus, const char *req_path) {
    if (!bus || !req_path || !req_path[0]) return;
    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, req_path, TR_PORTAL_REQ, "Close");
    if (!m) return;
    DBusMessage *r = dbus_connection_send_with_reply_and_block(bus, m, 2000, NULL);
    if (r) dbus_message_unref(r);
    dbus_message_unref(m);
}

static DBusMessage *portal_request_call(DBusConnection *bus, DBusMessage *call,
                                        const char *expected_path, int timeout_sec,
                                        dbus_uint32_t *resp_code_out) {
    if (resp_code_out) *resp_code_out = 99;
    DBusError err;
    dbus_error_init(&err);

    char rule[512];
    snprintf(rule, sizeof(rule),
             "type='signal',sender='%s',interface='%s',member='Response',path='%s'",
             TR_PORTAL_DEST, TR_PORTAL_REQ, expected_path);
    dbus_bus_add_match(bus, rule, &err);
    dbus_connection_flush(bus);
    if (dbus_error_is_set(&err)) {
        fprintf(stderr, "[portal] dbus_bus_add_match failed: %s\n", err.message);
        dbus_error_free(&err);
        return NULL;
    }

    DBusMessage *reply = dbus_connection_send_with_reply_and_block(bus, call, 10000, &err);
    if (!reply) {
        fprintf(stderr, "[portal] D-Bus call failed: %s\n", err.message ? err.message : "unknown");
        dbus_error_free(&err);
        dbus_bus_remove_match(bus, rule, NULL);
        return NULL;
    }

    char actual_path[256] = {0};
    const char *ap = NULL;
    if (dbus_message_get_args(reply, &err, DBUS_TYPE_OBJECT_PATH, &ap, DBUS_TYPE_INVALID) && ap) {
        snprintf(actual_path, sizeof(actual_path), "%s", ap);
    } else {
        dbus_error_free(&err);
    }
    dbus_message_unref(reply);

    const char *watch_path = actual_path[0] ? actual_path : expected_path;
    if (actual_path[0] && strcmp(actual_path, expected_path) != 0) {
        /* Fallback match if compositor ignored handle_token */
        char alt_rule[512];
        snprintf(alt_rule, sizeof(alt_rule),
                 "type='signal',sender='%s',interface='%s',member='Response',path='%s'",
                 TR_PORTAL_DEST, TR_PORTAL_REQ, actual_path);
        dbus_bus_add_match(bus, alt_rule, NULL);
        dbus_connection_flush(bus);
    }

    DBusMessage *resp = NULL;
    int64_t deadline = mono_us() + (int64_t)(timeout_sec > 0 ? timeout_sec : 60) * 1000000LL;
    while (mono_us() < deadline && !resp) {
        if (!dbus_connection_read_write(bus, 100)) {
            break;
        }
        DBusMessage *msg = NULL;
        while ((msg = dbus_connection_pop_message(bus)) != NULL) {
            if (dbus_message_is_signal(msg, TR_PORTAL_REQ, "Response") &&
                dbus_message_get_path(msg) &&
                strcmp(dbus_message_get_path(msg), watch_path) == 0) {
                DBusMessageIter it;
                if (dbus_message_iter_init(msg, &it) &&
                    dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_UINT32) {
                    dbus_uint32_t code = 99;
                    dbus_message_iter_get_basic(&it, &code);
                    if (resp_code_out) *resp_code_out = code;
                    resp = msg;
                    break;
                }
            }
            dbus_message_unref(msg);
        }
    }

    if (!resp) {
        close_portal_request(bus, watch_path);
    }
    dbus_bus_remove_match(bus, rule, NULL);
    return resp;
}

static void parse_start_results(DBusMessage *resp, tr_portal_session_t *s) {
    DBusMessageIter rit, aiter;
    if (!dbus_message_iter_init(resp, &rit)) return;
    if (!dbus_message_iter_next(&rit)) return; /* a{sv} */
    if (dbus_message_iter_get_arg_type(&rit) != DBUS_TYPE_ARRAY) return;

    dbus_message_iter_recurse(&rit, &aiter);
    while (dbus_message_iter_get_arg_type(&aiter) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter entry, var;
        const char *k = NULL;
        dbus_message_iter_recurse(&aiter, &entry);
        dbus_message_iter_get_basic(&entry, &k);
        dbus_message_iter_next(&entry);
        dbus_message_iter_recurse(&entry, &var);

        if (k && strcmp(k, "restore_token") == 0 &&
            dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRING) {
            const char *tok = NULL;
            dbus_message_iter_get_basic(&var, &tok);
            if (tok && tok[0]) {
                snprintf(s->restore_token, sizeof(s->restore_token), "%s", tok);
            }
        } else if (k && strcmp(k, "devices") == 0 &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_UINT32) {
            dbus_uint32_t devs = 0;
            dbus_message_iter_get_basic(&var, &devs);
            s->info.devices = (uint32_t)devs;
        } else if (k && strcmp(k, "streams") == 0 &&
                   dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_ARRAY) {
            DBusMessageIter sarr;
            dbus_message_iter_recurse(&var, &sarr);
            while (dbus_message_iter_get_arg_type(&sarr) == DBUS_TYPE_STRUCT &&
                   s->info.stream_count < TR_PORTAL_MAX_STREAMS) {
                tr_portal_stream_entry_t *ent = &s->info.streams[s->info.stream_count];
                memset(ent, 0, sizeof(*ent));

                DBusMessageIter st, props;
                dbus_message_iter_recurse(&sarr, &st);
                dbus_uint32_t nid = 0;
                dbus_message_iter_get_basic(&st, &nid);
                ent->node_id = (uint32_t)nid;
                dbus_message_iter_next(&st);
                if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_ARRAY) {
                    dbus_message_iter_recurse(&st, &props);
                    while (dbus_message_iter_get_arg_type(&props) == DBUS_TYPE_DICT_ENTRY) {
                        DBusMessageIter pe, pv;
                        const char *pk = NULL;
                        dbus_message_iter_recurse(&props, &pe);
                        dbus_message_iter_get_basic(&pe, &pk);
                        dbus_message_iter_next(&pe);
                        dbus_message_iter_recurse(&pe, &pv);
                        if (pk && strcmp(pk, "size") == 0 &&
                            dbus_message_iter_get_arg_type(&pv) == DBUS_TYPE_STRUCT) {
                            DBusMessageIter tup;
                            dbus_message_iter_recurse(&pv, &tup);
                            dbus_int32_t lw = 0, lh = 0;
                            dbus_message_iter_get_basic(&tup, &lw);
                            dbus_message_iter_next(&tup);
                            dbus_message_iter_get_basic(&tup, &lh);
                            ent->logical_w = (int32_t)lw;
                            ent->logical_h = (int32_t)lh;
                        } else if (pk && strcmp(pk, "position") == 0 &&
                                   dbus_message_iter_get_arg_type(&pv) == DBUS_TYPE_STRUCT) {
                            DBusMessageIter tup;
                            dbus_message_iter_recurse(&pv, &tup);
                            dbus_int32_t px = 0, py = 0;
                            dbus_message_iter_get_basic(&tup, &px);
                            dbus_message_iter_next(&tup);
                            dbus_message_iter_get_basic(&tup, &py);
                            ent->pos_x = (int32_t)px;
                            ent->pos_y = (int32_t)py;
                            ent->has_position = true;
                        } else if (pk && strcmp(pk, "mapping_id") == 0 &&
                                   dbus_message_iter_get_arg_type(&pv) == DBUS_TYPE_STRING) {
                            const char *mid = NULL;
                            dbus_message_iter_get_basic(&pv, &mid);
                            if (mid && mid[0]) {
                                snprintf(ent->mapping_id, sizeof(ent->mapping_id), "%s", mid);
                            }
                        }
                        dbus_message_iter_next(&props);
                    }
                }
                if (ent->node_id != 0) {
                    s->info.stream_count++;
                }
                dbus_message_iter_next(&sarr);
            }
        }
        dbus_message_iter_next(&aiter);
    }

    if (s->info.stream_count > 0) {
        const tr_portal_stream_entry_t *s0 = &s->info.streams[0];
        s->info.node_id      = s0->node_id;
        s->info.logical_w    = s0->logical_w;
        s->info.logical_h    = s0->logical_h;
        s->info.pos_x        = s0->pos_x;
        s->info.pos_y        = s0->pos_y;
        s->info.has_position = s0->has_position;
        snprintf(s->info.mapping_id, sizeof(s->info.mapping_id), "%s", s0->mapping_id);
    }
}

static int open_pw_remote_locked(tr_portal_session_t *s) {
    if (!s || !s->bus || !s->session_handle[0] || atomic_load(&s->closed)) {
        return -1;
    }
    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_SC, "OpenPipeWireRemote");
    if (!m) return -1;
    const char *sh = s->session_handle;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&it, &dict);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(s->bus, m, 10000, &err);
    dbus_message_unref(m);
    if (!reply) {
        fprintf(stderr, "[portal] OpenPipeWireRemote failed: %s\n",
                err.message ? err.message : "unknown");
        dbus_error_free(&err);
        return -1;
    }
    int fd = -1;
    if (!dbus_message_get_args(reply, &err, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID) || fd < 0) {
        fprintf(stderr, "[portal] OpenPipeWireRemote invalid fd: %s\n",
                err.message ? err.message : "unknown");
        dbus_error_free(&err);
        dbus_message_unref(reply);
        return -1;
    }
    dbus_message_unref(reply);
    return fd;
}

static bool portal_open_once(tr_portal_session_t *s, uint32_t source_types,
                             bool want_remote_desktop, bool show_cursor,
                             bool multiple, bool force_reprompt, int consent_timeout_sec,
                             dbus_uint32_t *out_start_code, bool *used_restore_token) {
    if (out_start_code) *out_start_code = 99;
    if (used_restore_token) *used_restore_token = false;
    if (source_types == 0) source_types = TR_PORTAL_SOURCE_MONITOR;

    uint32_t rd_ver = want_remote_desktop ? get_portal_u32_prop(s->bus, TR_PORTAL_RD, "version") : 0;
    uint32_t sc_ver = get_portal_u32_prop(s->bus, TR_PORTAL_SC, "version");
    if (sc_ver == 0) {
        fprintf(stderr, "[portal] org.freedesktop.portal.ScreenCast unavailable\n");
        return false;
    }
    if (source_types == TR_PORTAL_SOURCE_VIRTUAL) {
        uint32_t avail_sources = get_portal_u32_prop(s->bus, TR_PORTAL_SC, "AvailableSourceTypes");
        if (avail_sources != 0 && (avail_sources & TR_PORTAL_SOURCE_VIRTUAL) == 0) {
            fprintf(stderr, "[portal] compositor does not advertise VIRTUAL screen cast source (avail=0x%x)\n",
                    avail_sources);
            return false;
        }
    }

    bool use_rd = (want_remote_desktop && rd_ver > 0);
    const char *owner_iface = use_rd ? TR_PORTAL_RD : TR_PORTAL_SC;
    s->info.remote_desktop = use_rd;
    s->info.source_types   = source_types;

    /* Virtual RemoteDesktop sessions use KDE pre-authorization, not ScreenCast tokens. */
    bool persist = !(use_rd && source_types == TR_PORTAL_SOURCE_VIRTUAL);
    tr_portal_store_t stored;
    const char *restore_tok = NULL;
    if (persist && !force_reprompt && tr_portal_store_load(&stored)) {
        restore_tok = source_types == TR_PORTAL_SOURCE_VIRTUAL
                          ? stored.virtual_restore_token : stored.restore_token;
    }

    char htok[64], stok[64], req_path[256];
    dbus_uint32_t code = 99;

    /* 1. CreateSession */
    make_token("cs", htok, sizeof(htok));
    make_token("sess", stok, sizeof(stok));
    make_request_path(s->bus, htok, req_path, sizeof(req_path));

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  owner_iface, "CreateSession");
    if (!m) return false;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dict_add_str(&dict, "handle_token", htok);
    dict_add_str(&dict, "session_handle_token", stok);
    dbus_message_iter_close_container(&it, &dict);

    DBusMessage *resp = portal_request_call(s->bus, m, req_path, 15, &code);
    dbus_message_unref(m);
    if (!resp || code != 0) {
        fprintf(stderr, "[portal] %s.CreateSession failed (code=%u)\n", owner_iface, code);
        if (resp) dbus_message_unref(resp);
        return false;
    }

    DBusMessageIter rit, aiter;
    if (dbus_message_iter_init(resp, &rit) && dbus_message_iter_next(&rit) &&
        dbus_message_iter_get_arg_type(&rit) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&rit, &aiter);
        while (dbus_message_iter_get_arg_type(&aiter) == DBUS_TYPE_DICT_ENTRY) {
            DBusMessageIter entry, var;
            const char *k = NULL;
            dbus_message_iter_recurse(&aiter, &entry);
            dbus_message_iter_get_basic(&entry, &k);
            dbus_message_iter_next(&entry);
            dbus_message_iter_recurse(&entry, &var);
            if (k && strcmp(k, "session_handle") == 0 &&
                (dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_STRING ||
                 dbus_message_iter_get_arg_type(&var) == DBUS_TYPE_OBJECT_PATH)) {
                const char *v = NULL;
                dbus_message_iter_get_basic(&var, &v);
                if (v && v[0]) {
                    snprintf(s->session_handle, sizeof(s->session_handle), "%s", v);
                }
            }
            dbus_message_iter_next(&aiter);
        }
    }
    dbus_message_unref(resp);
    if (!s->session_handle[0]) {
        fprintf(stderr, "[portal] CreateSession returned no session_handle\n");
        return false;
    }

    /* Subscribe to Session.Closed */
    char closed_rule[512];
    snprintf(closed_rule, sizeof(closed_rule),
             "type='signal',sender='%s',interface='%s',member='Closed',path='%s'",
             TR_PORTAL_DEST, TR_PORTAL_SESS, s->session_handle);
    dbus_bus_add_match(s->bus, closed_rule, NULL);
    dbus_connection_flush(s->bus);

    const char *sh = s->session_handle;

    /* 2. RemoteDesktop.SelectDevices (if combined session) */
    if (use_rd) {
        make_token("sd", htok, sizeof(htok));
        make_request_path(s->bus, htok, req_path, sizeof(req_path));
        m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH, TR_PORTAL_RD, "SelectDevices");
        if (!m) return false;
        dbus_message_iter_init_append(m, &it);
        dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        dict_add_str(&dict, "handle_token", htok);
        dict_add_u32(&dict, "types", 3u); /* keyboard (1) | pointer (2) */
        if (persist && rd_ver >= 2) {
            dict_add_u32(&dict, "persist_mode", 2u);
            if (restore_tok && restore_tok[0]) {
                dict_add_str(&dict, "restore_token", restore_tok);
                if (used_restore_token) *used_restore_token = true;
            }
        }
        dbus_message_iter_close_container(&it, &dict);

        resp = portal_request_call(s->bus, m, req_path, 15, &code);
        dbus_message_unref(m);
        if (!resp || code != 0) {
            fprintf(stderr, "[portal] RemoteDesktop.SelectDevices failed (code=%u)\n", code);
            if (resp) dbus_message_unref(resp);
            return false;
        }
        dbus_message_unref(resp);
    }

    /* 3. ScreenCast.SelectSources */
    uint32_t avail_cursors = get_portal_u32_prop(s->bus, TR_PORTAL_SC, "AvailableCursorModes");
    uint32_t want_cursor = show_cursor ? 2u : 1u; /* 2=embedded, 1=hidden */
    bool send_cursor = (avail_cursors & want_cursor) != 0;
    s->info.cursor_embedded = send_cursor ? (want_cursor == 2u) : show_cursor;

    make_token("ss", htok, sizeof(htok));
    make_request_path(s->bus, htok, req_path, sizeof(req_path));
    m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH, TR_PORTAL_SC, "SelectSources");
    if (!m) return false;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dict_add_str(&dict, "handle_token", htok);
    dict_add_u32(&dict, "types", source_types);
    dict_add_bool(&dict, "multiple", multiple ? TRUE : FALSE);
    if (send_cursor) {
        dict_add_u32(&dict, "cursor_mode", want_cursor);
    }
    if (!use_rd && sc_ver >= 4) {
        dict_add_u32(&dict, "persist_mode", 2u);
        if (restore_tok && restore_tok[0]) {
            dict_add_str(&dict, "restore_token", restore_tok);
            if (used_restore_token) *used_restore_token = true;
        }
    }
    dbus_message_iter_close_container(&it, &dict);

    resp = portal_request_call(s->bus, m, req_path, 15, &code);
    dbus_message_unref(m);
    if (!resp || code != 0) {
        fprintf(stderr, "[portal] ScreenCast.SelectSources failed (code=%u)\n", code);
        if (resp) dbus_message_unref(resp);
        return false;
    }
    dbus_message_unref(resp);

    /* 4. Start */
    make_token("st", htok, sizeof(htok));
    make_request_path(s->bus, htok, req_path, sizeof(req_path));
    m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH, owner_iface, "Start");
    if (!m) return false;
    const char *parent_win = "";
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &parent_win);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dict_add_str(&dict, "handle_token", htok);
    dbus_message_iter_close_container(&it, &dict);

    resp = portal_request_call(s->bus, m, req_path, consent_timeout_sec, &code);
    dbus_message_unref(m);
    if (out_start_code) *out_start_code = code;
    if (!resp || code != 0) {
        fprintf(stderr, "[portal] %s.Start failed (code=%u)\n", owner_iface, code);
        if (resp) dbus_message_unref(resp);
        return false;
    }

    parse_start_results(resp, s);
    dbus_message_unref(resp);
    if (!persist) s->restore_token[0] = '\0';

    if (s->info.node_id == 0) {
        fprintf(stderr, "[portal] Start returned no PipeWire node_id\n");
        return false;
    }

    /* Persist rotated restore_token immediately (preserving the sibling token) */
    if (s->restore_token[0]) {
        tr_portal_store_t st;
        (void)tr_portal_store_load(&st);
        tr_portal_resolve_app_id(st.app_id, sizeof(st.app_id));
        if (source_types == TR_PORTAL_SOURCE_VIRTUAL) {
            snprintf(st.virtual_restore_token, sizeof(st.virtual_restore_token),
                     "%s", s->restore_token);
        } else {
            snprintf(st.restore_token, sizeof(st.restore_token), "%s", s->restore_token);
            if (s->info.logical_w > 0 && s->info.logical_h > 0) {
                st.has_geometry = true;
                st.pos_x = s->info.pos_x;
                st.pos_y = s->info.pos_y;
                st.logical_w = s->info.logical_w;
                st.logical_h = s->info.logical_h;
            }
        }
        (void)tr_portal_store_save(&st);
    }

    /* 5. OpenPipeWireRemote */
    int fd = open_pw_remote_locked(s);
    if (fd < 0) {
        return false;
    }
    s->pw_fd = fd;

    fprintf(stderr,
            "[portal] session ready: rd=%d src=0x%x streams=%d node=%u logical=%dx%d pos=(%d,%d) cursor=%s token=%s\n",
            s->info.remote_desktop ? 1 : 0, source_types, s->info.stream_count, s->info.node_id,
            s->info.logical_w, s->info.logical_h, s->info.pos_x, s->info.pos_y,
            s->info.cursor_embedded ? "embedded" : "hidden",
            s->restore_token[0] ? "saved" : "none");
    return true;
}

static void close_session_handle_locked(tr_portal_session_t *s) {
    if (!s->bus || !s->session_handle[0]) return;
    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, s->session_handle,
                                                  TR_PORTAL_SESS, "Close");
    if (m) {
        DBusMessage *r = dbus_connection_send_with_reply_and_block(s->bus, m, 2000, NULL);
        if (r) dbus_message_unref(r);
        dbus_message_unref(m);
    }
    s->session_handle[0] = '\0';
}

tr_portal_session_t *tr_portal_session_open_ex(uint32_t source_types,
                                               bool want_remote_desktop,
                                               bool show_cursor,
                                               bool multiple,
                                               bool force_reprompt,
                                               int consent_timeout_sec) {
    pthread_once(&g_dbus_threads_once, init_dbus_threads);
    if (source_types == 0) source_types = TR_PORTAL_SOURCE_MONITOR;

    tr_portal_session_t *s = (tr_portal_session_t *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    atomic_init(&s->refcount, 1);
    atomic_init(&s->closed, false);
    pthread_mutex_init(&s->dbus_mu, NULL);
    s->pw_fd = -1;

    DBusError err;
    dbus_error_init(&err);
    s->bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!s->bus) {
        fprintf(stderr, "[portal] dbus_bus_get_private failed: %s\n",
                err.message ? err.message : "unknown");
        dbus_error_free(&err);
        pthread_mutex_destroy(&s->dbus_mu);
        free(s);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(s->bus, FALSE);
    register_portal_app_id(s->bus);

    dbus_uint32_t start_code = 99;
    bool used_restore_token = false;
    bool ok = portal_open_once(s, source_types, want_remote_desktop, show_cursor,
                               multiple, force_reprompt, consent_timeout_sec, &start_code, &used_restore_token);

    /* If a saved restore_token was rejected (code 2 = other error, not user cancel code 1),
     * clear stale token and retry once interactively. */
    if (!ok && used_restore_token && start_code != 1) {
        fprintf(stderr, "[portal] saved %s failed (code=%u), retrying interactive consent\n",
                (source_types == TR_PORTAL_SOURCE_VIRTUAL) ? "virtual_restore_token" : "restore_token",
                start_code);
        close_session_handle_locked(s);
        memset(&s->info, 0, sizeof(s->info));
        s->restore_token[0] = '\0';
        if (source_types == TR_PORTAL_SOURCE_VIRTUAL) {
            (void)tr_portal_store_clear_virtual_token();
        } else {
            (void)tr_portal_store_clear_token();
        }
        ok = portal_open_once(s, source_types, want_remote_desktop, show_cursor,
                              multiple, true, consent_timeout_sec, &start_code, NULL);
    }

    if (!ok) {
        tr_portal_session_unref(s);
        return NULL;
    }

    return s;
}

tr_portal_session_t *tr_portal_session_open(bool want_remote_desktop,
                                            bool show_cursor,
                                            bool force_reprompt,
                                            int consent_timeout_sec) {
    return tr_portal_session_open_ex(TR_PORTAL_SOURCE_MONITOR, want_remote_desktop,
                                     show_cursor, false, force_reprompt,
                                     consent_timeout_sec);
}

tr_portal_session_t *tr_portal_session_ref(tr_portal_session_t *s) {
    if (!s) return NULL;
    atomic_fetch_add(&s->refcount, 1);
    return s;
}

void tr_portal_session_unref(tr_portal_session_t *s) {
    if (!s) return;
    if (atomic_fetch_sub(&s->refcount, 1) != 1) {
        return;
    }
    atomic_store(&s->closed, true);
    pthread_mutex_lock(&s->dbus_mu);
    close_session_handle_locked(s);
    if (s->pw_fd >= 0) {
        close(s->pw_fd);
        s->pw_fd = -1;
    }
    if (s->bus) {
        dbus_connection_close(s->bus);
        dbus_connection_unref(s->bus);
        s->bus = NULL;
    }
    pthread_mutex_unlock(&s->dbus_mu);
    pthread_mutex_destroy(&s->dbus_mu);
    free(s);
}

void tr_portal_session_set_active(tr_portal_session_t *s) {
    pthread_mutex_lock(&g_active_mu);
    tr_portal_session_t *prev = g_active_session;
    g_active_session = s ? tr_portal_session_ref(s) : NULL;
    pthread_mutex_unlock(&g_active_mu);
    if (prev) {
        tr_portal_session_unref(prev);
    }
}

void tr_portal_session_clear_active_if(tr_portal_session_t *s) {
    if (!s) return;
    pthread_mutex_lock(&g_active_mu);
    tr_portal_session_t *prev = NULL;
    if (g_active_session == s) {
        prev = g_active_session;
        g_active_session = NULL;
    }
    pthread_mutex_unlock(&g_active_mu);
    if (prev) {
        tr_portal_session_unref(prev);
    }
}

tr_portal_session_t *tr_portal_session_acquire_active(void) {
    pthread_mutex_lock(&g_active_mu);
    tr_portal_session_t *s = g_active_session ? tr_portal_session_ref(g_active_session) : NULL;
    pthread_mutex_unlock(&g_active_mu);
    return s;
}

bool tr_portal_session_info(const tr_portal_session_t *s, tr_portal_stream_info_t *out) {
    if (!s || !out) return false;
    *out = s->info;
    return s->info.node_id != 0;
}

bool tr_portal_session_select_stream(const tr_portal_session_t *s,
                                     const char *display_id,
                                     tr_portal_stream_entry_t *out,
                                     bool *out_exact) {
    if (out_exact) *out_exact = false;
    if (!s || !out || s->info.stream_count <= 0) return false;

    tr_display_t displays[16];
    int disp_count = tr_displays_kde_list(displays, 16);
    if (disp_count < 0) disp_count = 0;

    int idx = tr_portal_match_stream(s->info.streams, s->info.stream_count,
                                     displays, disp_count, display_id, out_exact);
    if (idx < 0 || idx >= s->info.stream_count) {
        return false;
    }
    *out = s->info.streams[idx];
    return out->node_id != 0;
}

int tr_portal_session_open_pw_fd(tr_portal_session_t *s) {
    if (!s || atomic_load(&s->closed)) return -1;
    pthread_mutex_lock(&s->dbus_mu);
    int fd = open_pw_remote_locked(s);
    pthread_mutex_unlock(&s->dbus_mu);
    return fd;
}

int tr_portal_session_take_pw_fd(tr_portal_session_t *s) {
    if (!s) return -1;
    pthread_mutex_lock(&s->dbus_mu);
    int fd = s->pw_fd;
    if (fd >= 0) {
        s->pw_fd = -1;
    } else {
        fd = open_pw_remote_locked(s);
    }
    pthread_mutex_unlock(&s->dbus_mu);
    return fd;
}

bool tr_portal_session_alive(tr_portal_session_t *s) {
    if (!s || atomic_load(&s->closed)) return false;

    pthread_mutex_lock(&s->dbus_mu);
    if (!s->bus || !dbus_connection_get_is_connected(s->bus)) {
        atomic_store(&s->closed, true);
        pthread_mutex_unlock(&s->dbus_mu);
        return false;
    }
    /* Non-blocking drain to catch Session.Closed signal */
    dbus_connection_read_write(s->bus, 0);
    DBusMessage *msg = NULL;
    while ((msg = dbus_connection_pop_message(s->bus)) != NULL) {
        if (dbus_message_is_signal(msg, TR_PORTAL_SESS, "Closed") &&
            dbus_message_get_path(msg) &&
            strcmp(dbus_message_get_path(msg), s->session_handle) == 0) {
            atomic_store(&s->closed, true);
        }
        dbus_message_unref(msg);
    }
    bool alive = !atomic_load(&s->closed);
    pthread_mutex_unlock(&s->dbus_mu);
    return alive;
}

int tr_portal_session_connect_eis(tr_portal_session_t *s) {
    if (!s || !s->info.remote_desktop || atomic_load(&s->closed)) {
        return -1;
    }
    pthread_mutex_lock(&s->dbus_mu);
    if (!s->bus || !s->session_handle[0] || s->eis_connected) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_RD, "ConnectToEIS");
    if (!m) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }
    const char *sh = s->session_handle;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&it, &dict);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage *reply = dbus_connection_send_with_reply_and_block(s->bus, m, 5000, &err);
    dbus_message_unref(m);
    if (!reply) {
        fprintf(stderr, "[portal] ConnectToEIS unavailable: %s\n",
                err.message ? err.message : "unknown");
        dbus_error_free(&err);
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }

    int fd = -1;
    if (!dbus_message_get_args(reply, &err, DBUS_TYPE_UNIX_FD, &fd, DBUS_TYPE_INVALID) || fd < 0) {
        dbus_error_free(&err);
        dbus_message_unref(reply);
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }
    dbus_message_unref(reply);
    s->eis_connected = true;
    pthread_mutex_unlock(&s->dbus_mu);
    return fd;
}

int tr_portal_session_notify_pointer_abs(tr_portal_session_t *s, double logical_x, double logical_y) {
    if (!s || !s->info.remote_desktop || atomic_load(&s->closed)) return -1;
    pthread_mutex_lock(&s->dbus_mu);
    if (!s->bus || !s->session_handle[0] || s->eis_connected) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_RD, "NotifyPointerMotionAbsolute");
    if (!m) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }
    dbus_message_set_no_reply(m, TRUE);
    const char *sh = s->session_handle;
    dbus_uint32_t stream = s->info.node_id;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&it, &dict);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &stream);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_DOUBLE, &logical_x);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_DOUBLE, &logical_y);

    dbus_bool_t ok = dbus_connection_send(s->bus, m, NULL);
    dbus_connection_flush(s->bus);
    dbus_message_unref(m);
    pthread_mutex_unlock(&s->dbus_mu);
    return ok ? 0 : -1;
}

int tr_portal_session_notify_pointer_button(tr_portal_session_t *s, int32_t evdev_btn, bool pressed) {
    if (!s || !s->info.remote_desktop || atomic_load(&s->closed)) return -1;
    pthread_mutex_lock(&s->dbus_mu);
    if (!s->bus || !s->session_handle[0] || s->eis_connected) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_RD, "NotifyPointerButton");
    if (!m) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }
    dbus_message_set_no_reply(m, TRUE);
    const char *sh = s->session_handle;
    dbus_int32_t btn = evdev_btn;
    dbus_uint32_t st = pressed ? 1u : 0u;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&it, &dict);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &btn);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &st);

    dbus_bool_t ok = dbus_connection_send(s->bus, m, NULL);
    dbus_connection_flush(s->bus);
    dbus_message_unref(m);
    pthread_mutex_unlock(&s->dbus_mu);
    return ok ? 0 : -1;
}

int tr_portal_session_notify_pointer_axis(tr_portal_session_t *s, double dx, double dy) {
    if (!s || !s->info.remote_desktop || atomic_load(&s->closed)) return -1;
    pthread_mutex_lock(&s->dbus_mu);
    if (!s->bus || !s->session_handle[0] || s->eis_connected) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_RD, "NotifyPointerAxis");
    if (!m) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }
    dbus_message_set_no_reply(m, TRUE);
    const char *sh = s->session_handle;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dict_add_bool(&dict, "finish", TRUE);
    dbus_message_iter_close_container(&it, &dict);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_DOUBLE, &dx);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_DOUBLE, &dy);

    dbus_bool_t ok = dbus_connection_send(s->bus, m, NULL);
    dbus_connection_flush(s->bus);
    dbus_message_unref(m);
    pthread_mutex_unlock(&s->dbus_mu);
    return ok ? 0 : -1;
}

int tr_portal_session_notify_key(tr_portal_session_t *s, int32_t evdev_keycode, bool pressed) {
    if (!s || !s->info.remote_desktop || atomic_load(&s->closed)) return -1;
    pthread_mutex_lock(&s->dbus_mu);
    if (!s->bus || !s->session_handle[0] || s->eis_connected) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }

    DBusMessage *m = dbus_message_new_method_call(TR_PORTAL_DEST, TR_PORTAL_PATH,
                                                  TR_PORTAL_RD, "NotifyKeyboardKeycode");
    if (!m) {
        pthread_mutex_unlock(&s->dbus_mu);
        return -1;
    }
    dbus_message_set_no_reply(m, TRUE);
    const char *sh = s->session_handle;
    dbus_int32_t kc = evdev_keycode;
    dbus_uint32_t st = pressed ? 1u : 0u;
    DBusMessageIter it, dict;
    dbus_message_iter_init_append(m, &it);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_OBJECT_PATH, &sh);
    dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
    dbus_message_iter_close_container(&it, &dict);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_INT32, &kc);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &st);

    dbus_bool_t ok = dbus_connection_send(s->bus, m, NULL);
    dbus_connection_flush(s->bus);
    dbus_message_unref(m);
    pthread_mutex_unlock(&s->dbus_mu);
    return ok ? 0 : -1;
}

static bool display_in_list(const tr_display_t *list, int count, const char *id) {
    for (int i = 0; i < count; ++i) {
        if (strcmp(list[i].id, id) == 0) return true;
    }
    return false;
}

static void apply_kscreen_virtual_mode(const char *name, int width, int height,
                                       int fps, float scale) {
    if (!name || !name[0]) return;
    if (fps <= 0) fps = 60;
    if (scale <= 0.1f) scale = 1.0f;

    char scale_arg[128];
    snprintf(scale_arg, sizeof(scale_arg), "output.%s.scale.%.2f", name, (double)scale);

    if (width > 0 && height > 0) {
        char mode_arg[128];
        snprintf(mode_arg, sizeof(mode_arg), "output.%s.mode.%dx%d@%d",
                 name, width, height, fps);
        const char *argv[] = {"kscreen-doctor", mode_arg, scale_arg, NULL};
        int ec = -1;
        if (tr_proc_capture(argv, 2000, 16384, false, NULL, NULL, &ec) == 0 && ec == 0) {
            usleep(100000);
            return;
        }
    }

    const char *argv_scale[] = {"kscreen-doctor", scale_arg, NULL};
    int ec = -1;
    (void)tr_proc_capture(argv_scale, 2000, 16384, false, NULL, NULL, &ec);
}

int tr_portal_virtual_ensure(int width, int height, int fps, float scale, bool headless,
                             char *out_name, size_t out_cap) {
    pthread_mutex_lock(&g_virtual_mu);
    if (g_virtual_session && tr_portal_session_alive(g_virtual_session)) {
        char existing[64];
        snprintf(existing, sizeof(existing), "%s",
                 g_virtual_name[0] ? g_virtual_name : "Virtual-1");
        pthread_mutex_unlock(&g_virtual_mu);

        if (width > 0 && height > 0) {
            apply_kscreen_virtual_mode(existing, width, height, fps, scale);
        }
        if (out_name && out_cap > 0) {
            snprintf(out_name, out_cap, "%s", existing);
        }
        return 0;
    }
    tr_portal_session_t *stale = g_virtual_session;
    g_virtual_session = NULL;
    g_virtual_name[0] = '\0';
    pthread_mutex_unlock(&g_virtual_mu);

    if (stale) {
        tr_portal_session_unref(stale);
    }

    tr_display_t before[16];
    int before_n = tr_displays_kde_list(before, 16);
    if (before_n < 0) before_n = 0;

    /* Pure ScreenCast VIRTUAL session: KWin creates a virtual output while session is alive.
     * Input on virtual outputs is handled by /dev/uinput via tr_displays_kde_map_geometry().
     * With --headless, prefer RemoteDesktop instead to use KDE pre-authorization. */
    tr_portal_session_t *vs = tr_portal_session_open_ex(
        TR_PORTAL_SOURCE_VIRTUAL, headless, true, false, false, 60);
    if (!vs) {
        return -1;
    }

    /* Poll briefly (up to 1s) for KWin to publish the new virtual output in KScreen */
    char vname[64] = {0};
    for (int attempt = 0; attempt < 20 && !vname[0]; ++attempt) {
        tr_display_t after[16];
        int after_n = tr_displays_kde_list(after, 16);
        for (int i = 0; i < after_n; ++i) {
            if (!display_in_list(before, before_n, after[i].id)) {
                snprintf(vname, sizeof(vname), "%s", after[i].id);
                break;
            }
        }
        if (!vname[0]) {
            /* Also match an already-present virtual output if portal reused an existing one */
            for (int i = 0; i < after_n; ++i) {
                if (after[i].headless) {
                    snprintf(vname, sizeof(vname), "%s", after[i].id);
                    break;
                }
            }
        }
        if (!vname[0]) {
            usleep(50000);
        }
    }
    if (!vname[0]) {
        snprintf(vname, sizeof(vname), "Virtual-1");
    }

    if (width > 0 && height > 0) {
        apply_kscreen_virtual_mode(vname, width, height, fps, scale);
    }

    pthread_mutex_lock(&g_virtual_mu);
    tr_portal_session_t *raced = g_virtual_session;
    g_virtual_session = vs;
    snprintf(g_virtual_name, sizeof(g_virtual_name), "%s", vname);
    pthread_mutex_unlock(&g_virtual_mu);

    if (raced) {
        tr_portal_session_unref(raced);
    }

    fprintf(stderr, "[portal] virtual display active: %s (node=%u)\n", vname, vs->info.node_id);
    if (out_name && out_cap > 0) {
        snprintf(out_name, out_cap, "%s", vname);
    }
    return 0;
}

int tr_portal_virtual_remove(const char *name) {
    pthread_mutex_lock(&g_virtual_mu);
    if (!g_virtual_session) {
        pthread_mutex_unlock(&g_virtual_mu);
        return -1;
    }
    if (name && name[0] &&
        strcmp(name, g_virtual_name) != 0 &&
        strcmp(name, "virtual") != 0 &&
        strcmp(name, "TAILREMOTE") != 0) {
        pthread_mutex_unlock(&g_virtual_mu);
        return -1;
    }
    tr_portal_session_t *s = g_virtual_session;
    char removed[64];
    snprintf(removed, sizeof(removed), "%s", g_virtual_name);
    g_virtual_session = NULL;
    g_virtual_name[0] = '\0';
    pthread_mutex_unlock(&g_virtual_mu);

    tr_portal_session_unref(s);
    fprintf(stderr, "[portal] virtual display removed: %s\n", removed);
    return 0;
}

tr_portal_session_t *tr_portal_virtual_acquire(const char *display_id) {
    if (!display_id || !display_id[0]) return NULL;
    pthread_mutex_lock(&g_virtual_mu);
    tr_portal_session_t *s = NULL;
    if (g_virtual_session &&
        (strcmp(display_id, g_virtual_name) == 0 ||
         strcmp(display_id, "virtual") == 0 ||
         strcmp(display_id, "TAILREMOTE") == 0)) {
        if (tr_portal_session_alive(g_virtual_session)) {
            s = tr_portal_session_ref(g_virtual_session);
        }
    }
    pthread_mutex_unlock(&g_virtual_mu);
    return s;
}

int tr_portal_authorize_headless(void) {
    char app_id[128];
    tr_portal_resolve_app_id(app_id, sizeof(app_id));
    if (!app_id[0] || strspn(app_id, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") != strlen(app_id)) {
        fprintf(stderr, "Invalid Portal application ID.\n");
        return 1;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDERR_FILENO)) {
        fprintf(stderr, "Run 'tailremote authorize --headless' in an interactive terminal to confirm.\n");
        return 1;
    }
    fprintf(stderr, "Allow '%s' persistent KDE screen capture and remote input without further prompts? [y/N] ", app_id);
    fflush(stderr);
    char answer[16];
    if (!fgets(answer, sizeof(answer), stdin) ||
        (strcasecmp(answer, "y\n") != 0 && strcasecmp(answer, "yes\n") != 0)) {
        fprintf(stderr, "Authorization cancelled.\n");
        return 1;
    }

    const char *argv[] = {
        "busctl", "--user", "--", "call", "org.freedesktop.impl.portal.PermissionStore",
        "/org/freedesktop/impl/portal/PermissionStore", "org.freedesktop.impl.portal.PermissionStore",
        "SetPermission", "sbssas", "kde-authorized", "true", "remote-desktop", app_id, "1", "yes", NULL
    };
    int ec = -1;
    if (tr_proc_capture(argv, 5000, 4096, false, NULL, NULL, &ec) != 0 || ec != 0) {
        fprintf(stderr, "KDE authorization failed. Check that busctl and the user session bus are available.\n");
        return 1;
    }
    printf("KDE remote desktop access granted to '%s'.\n", app_id);
    return 0;
}

int tr_portal_session_authorize(bool force_reprompt) {
    tr_display_t displays[16];
    int disp_count = tr_displays_kde_list(displays, 16);
    const char *env_multi = getenv("TAILREMOTE_PORTAL_MULTIPLE");
    bool multiple = (disp_count > 1) || (env_multi && strcmp(env_multi, "1") == 0);

    printf("Requesting XDG RemoteDesktop + ScreenCast portal permission...\n");
    if (multiple) {
        printf("Multiple displays detected (%d) — select all monitors you want to switch between.\n",
               disp_count);
    } else {
        printf("Please approve the desktop sharing prompt on your screen.\n");
    }
    fflush(stdout);

    tr_portal_session_t *s = tr_portal_session_open_ex(
        TR_PORTAL_SOURCE_MONITOR, true, true, multiple, force_reprompt, 120);
    if (!s) {
        fprintf(stderr, "Portal authorization failed or was cancelled.\n");
        return 1;
    }

    char path[1024] = {0};
    (void)tr_portal_store_path(path, sizeof(path));
    if (s->restore_token[0]) {
        printf("Portal authorized! Restore token saved to %s\n", path[0] ? path : "portal.json");
    } else {
        printf("Portal authorized (note: compositor did not return a restore_token).\n");
    }
    for (int i = 0; i < s->info.stream_count; ++i) {
        const tr_portal_stream_entry_t *e = &s->info.streams[i];
        printf("  Stream[%d]: node=%u (%dx%d at %d,%d)\n",
               i, e->node_id, e->logical_w, e->logical_h, e->pos_x, e->pos_y);
    }

    tr_portal_session_unref(s);
    return 0;
}

/* ---------- D-Bus ScreenSaver Idle Inhibit ---------- */

struct tr_dbus_idle_inhibit {
    pthread_mutex_t mu;
    DBusConnection *bus;
    dbus_uint32_t cookie;
    bool active;
};

tr_dbus_idle_inhibit_t *tr_dbus_idle_inhibit_create(void) {
    pthread_once(&g_dbus_threads_once, init_dbus_threads);
    tr_dbus_idle_inhibit_t *inh = (tr_dbus_idle_inhibit_t *)calloc(1, sizeof(*inh));
    if (!inh) return NULL;
    pthread_mutex_init(&inh->mu, NULL);
    DBusError err;
    dbus_error_init(&err);
    inh->bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!inh->bus) {
        dbus_error_free(&err);
    } else {
        dbus_connection_set_exit_on_disconnect(inh->bus, FALSE);
    }
    return inh;
}

void tr_dbus_idle_inhibit_set(tr_dbus_idle_inhibit_t *inh, bool active) {
    if (!inh) return;
    pthread_mutex_lock(&inh->mu);
    if (!inh->bus || active == inh->active) {
        pthread_mutex_unlock(&inh->mu);
        return;
    }
    if (active) {
        DBusMessage *m = dbus_message_new_method_call(TR_SCREENSAVER_DEST, TR_SCREENSAVER_PATH,
                                                      TR_SCREENSAVER_IFACE, "Inhibit");
        if (m) {
            const char *app = "TailRemote";
            const char *reason = "Active remote desktop session";
            dbus_message_append_args(m, DBUS_TYPE_STRING, &app,
                                     DBUS_TYPE_STRING, &reason, DBUS_TYPE_INVALID);
            DBusError err;
            dbus_error_init(&err);
            DBusMessage *r = dbus_connection_send_with_reply_and_block(inh->bus, m, 3000, &err);
            dbus_message_unref(m);
            if (r) {
                dbus_uint32_t cookie = 0;
                if (dbus_message_get_args(r, &err, DBUS_TYPE_UINT32, &cookie, DBUS_TYPE_INVALID)) {
                    inh->cookie = cookie;
                    inh->active = true;
                } else {
                    dbus_error_free(&err);
                }
                dbus_message_unref(r);
            } else {
                dbus_error_free(&err);
            }
        }
    } else {
        DBusMessage *m = dbus_message_new_method_call(TR_SCREENSAVER_DEST, TR_SCREENSAVER_PATH,
                                                      TR_SCREENSAVER_IFACE, "UnInhibit");
        if (m) {
            dbus_uint32_t cookie = inh->cookie;
            dbus_message_append_args(m, DBUS_TYPE_UINT32, &cookie, DBUS_TYPE_INVALID);
            DBusMessage *r = dbus_connection_send_with_reply_and_block(inh->bus, m, 2000, NULL);
            if (r) dbus_message_unref(r);
            dbus_message_unref(m);
        }
        inh->cookie = 0;
        inh->active = false;
    }
    pthread_mutex_unlock(&inh->mu);
}

void tr_dbus_idle_inhibit_destroy(tr_dbus_idle_inhibit_t *inh) {
    if (!inh) return;
    tr_dbus_idle_inhibit_set(inh, false);
    pthread_mutex_lock(&inh->mu);
    if (inh->bus) {
        dbus_connection_close(inh->bus);
        dbus_connection_unref(inh->bus);
        inh->bus = NULL;
    }
    pthread_mutex_unlock(&inh->mu);
    pthread_mutex_destroy(&inh->mu);
    free(inh);
}
