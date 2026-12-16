#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_tray_sni.h"
#include "tr_omarchy.h"
#include "tr_proc.h"

#include <dbus/dbus.h>

#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SNI_WATCHER_DEST  "org.kde.StatusNotifierWatcher"
#define SNI_WATCHER_PATH  "/StatusNotifierWatcher"
#define SNI_WATCHER_IFACE "org.kde.StatusNotifierWatcher"

#define SNI_OBJ_PATH      "/StatusNotifierItem"
#define SNI_IFACE         "org.kde.StatusNotifierItem"
#define MENU_OBJ_PATH     "/MenuBar"
#define MENU_IFACE        "com.canonical.dbusmenu"
#define DBUS_PROPS_IFACE  "org.freedesktop.DBus.Properties"
#define DBUS_INTRO_IFACE  "org.freedesktop.DBus.Introspectable"

enum {
    MENU_ID_ROOT    = 0,
    MENU_ID_OPEN    = 1,
    MENU_ID_COPY    = 2,
    MENU_ID_SEP1    = 3,
    MENU_ID_AUTH    = 4,
    MENU_ID_QUIT    = 5,
};

struct tr_tray_sni {
    pthread_mutex_t mu;
    pthread_t thread;
    bool thread_started;
    atomic_bool stop_req;
    atomic_bool tooltip_dirty;

    DBusConnection *bus;
    char bus_name[128];
    char self_exe[PATH_MAX];
    uint16_t host_port;

    char url[256];
    int connections;
    uint32_t menu_rev;

    tr_tray_quit_cb on_quit;
    void *userdata;
};

/* ---------- Procedural 22x22 ARGB32 (big-endian) TailRemote tray icon ---------- */

static void build_tray_pixmap(uint8_t out[22 * 22 * 4], bool connected) {
    /* Rounded square blue badge (#1D6CE0) with white monitor glyph; emerald dot if connected */
    for (int y = 0; y < 22; ++y) {
        for (int x = 0; x < 22; ++x) {
            uint8_t a = 0, r = 0, g = 0, b = 0;

            bool inside = (x >= 1 && x <= 20 && y >= 1 && y <= 20);
            if (inside) {
                /* Clip 2px corners for smooth rounded icon */
                int dx = (x < 4) ? (4 - x) : (x > 17 ? (x - 17) : 0);
                int dy = (y < 4) ? (4 - y) : (y > 17 ? (y - 17) : 0);
                if (dx * dx + dy * dy <= 10) {
                    a = 255; r = 0x1D; g = 0x6C; b = 0xE0;
                }
            }

            /* Crisp white monitor bezel inside (x: 4..17, y: 5..14) + stand */
            bool bezel = ((y == 5 || y == 14) && x >= 4 && x <= 17) ||
                         ((x == 4 || x == 17) && y >= 5 && y <= 14);
            bool stand = (y == 15 && x >= 10 && x <= 11) ||
                         (y == 16 && x >= 8 && x <= 13);
            if (bezel || stand) {
                a = 255; r = 255; g = 255; b = 255;
            }

            /* Green active-connection dot at bottom-right */
            if (connected) {
                int gx = x - 17;
                int gy = y - 17;
                if (gx * gx + gy * gy <= 9) {
                    a = 255; r = 0x22; g = 0xC5; b = 0x5E;
                }
            }

            size_t idx = ((size_t)y * 22U + (size_t)x) * 4U;
            out[idx + 0] = a;
            out[idx + 1] = r;
            out[idx + 2] = g;
            out[idx + 3] = b;
        }
    }
}

static void append_pixmap_array(DBusMessageIter *it, bool connected) {
    uint8_t pix[22 * 22 * 4];
    build_tray_pixmap(pix, connected);

    DBusMessageIter arr, st, bytes;
    dbus_message_iter_open_container(it, DBUS_TYPE_ARRAY, "(iiay)", &arr);
    dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st);
    dbus_int32_t w = 22, h = 22;
    dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &w);
    dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &h);
    dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "y", &bytes);
    const uint8_t *ptr = pix;
    dbus_message_iter_append_fixed_array(&bytes, DBUS_TYPE_BYTE, &ptr, (int)sizeof(pix));
    dbus_message_iter_close_container(&st, &bytes);
    dbus_message_iter_close_container(&arr, &st);
    dbus_message_iter_close_container(it, &arr);
}

static bool append_sni_prop_value(tr_tray_sni_t *t, DBusMessageIter *it, const char *prop) {
    DBusMessageIter var;
    if (strcmp(prop, "Category") == 0) {
        const char *v = "ApplicationStatus";
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "Id") == 0) {
        const char *v = "tailremote";
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "Title") == 0) {
        const char *v = "TailRemote";
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "Status") == 0) {
        const char *v = "Active";
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "WindowId") == 0) {
        dbus_int32_t v = 0;
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "i", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_INT32, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "IconName") == 0 || strcmp(prop, "IconThemePath") == 0) {
        const char *v = ""; /* empty so KDE renders our crisp embedded IconPixmap */
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "IconPixmap") == 0) {
        pthread_mutex_lock(&t->mu);
        bool conn = (t->connections > 0);
        pthread_mutex_unlock(&t->mu);
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "a(iiay)", &var);
        append_pixmap_array(&var, conn);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "OverlayIconName") == 0 ||
               strcmp(prop, "AttentionIconName") == 0 ||
               strcmp(prop, "AttentionMovieName") == 0) {
        const char *v = "";
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "s", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "OverlayIconPixmap") == 0 ||
               strcmp(prop, "AttentionIconPixmap") == 0) {
        DBusMessageIter arr;
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "a(iiay)", &var);
        dbus_message_iter_open_container(&var, DBUS_TYPE_ARRAY, "(iiay)", &arr);
        dbus_message_iter_close_container(&var, &arr);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "ItemIsMenu") == 0) {
        dbus_bool_t v = FALSE;
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "b", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "Menu") == 0) {
        const char *v = MENU_OBJ_PATH;
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "o", &var);
        dbus_message_iter_append_basic(&var, DBUS_TYPE_OBJECT_PATH, &v);
        dbus_message_iter_close_container(it, &var);
        return true;
    } else if (strcmp(prop, "ToolTip") == 0) {
        char subtitle[384];
        pthread_mutex_lock(&t->mu);
        if (t->connections > 0) {
            snprintf(subtitle, sizeof(subtitle), "%s (%d connected)",
                     t->url[0] ? t->url : "Running", t->connections);
        } else {
            snprintf(subtitle, sizeof(subtitle), "%s (Ready)",
                     t->url[0] ? t->url : "Running");
        }
        pthread_mutex_unlock(&t->mu);

        DBusMessageIter st, arr;
        const char *icon = "";
        const char *title = "TailRemote";
        const char *sub = subtitle;
        dbus_message_iter_open_container(it, DBUS_TYPE_VARIANT, "(sa(iiay)ss)", &var);
        dbus_message_iter_open_container(&var, DBUS_TYPE_STRUCT, NULL, &st);
        dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &icon);
        dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "(iiay)", &arr);
        dbus_message_iter_close_container(&st, &arr);
        dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &title);
        dbus_message_iter_append_basic(&st, DBUS_TYPE_STRING, &sub);
        dbus_message_iter_close_container(&var, &st);
        dbus_message_iter_close_container(it, &var);
        return true;
    }
    return false;
}

static void spawn_self_subcmd(tr_tray_sni_t *t, const char *subcmd, const char *arg1, const char *arg2) {
    const char *exe = t->self_exe[0] ? t->self_exe : "tailremote";
    const char *argv[6];
    int n = 0;
    argv[n++] = exe;
    argv[n++] = subcmd;
    if (arg1) argv[n++] = arg1;
    if (arg2) argv[n++] = arg2;
    argv[n] = NULL;
    (void)tr_proc_spawn_detached(argv, NULL);
}

static void handle_tray_action(tr_tray_sni_t *t, int32_t item_id) {
    if (item_id == MENU_ID_OPEN) {
        char port_str[16];
        snprintf(port_str, sizeof(port_str), "%u", (unsigned)(t->host_port ? t->host_port : 7442));
        spawn_self_subcmd(t, "panel", "--port", port_str);
    } else if (item_id == MENU_ID_COPY) {
        char url_copy[256];
        pthread_mutex_lock(&t->mu);
        snprintf(url_copy, sizeof(url_copy), "%s", t->url);
        pthread_mutex_unlock(&t->mu);
        if (url_copy[0]) {
            (void)tr_omarchy_copy_text(url_copy);
            (void)tr_omarchy_notify("TailRemote", "Share URL copied to clipboard");
        }
    } else if (item_id == MENU_ID_AUTH) {
        spawn_self_subcmd(t, "authorize", "--force", NULL);
    } else if (item_id == MENU_ID_QUIT) {
        if (t->on_quit) {
            t->on_quit(t->userdata);
        }
    }
}

/* ---------- DBusMenu helpers ---------- */

static void dict_add_str(DBusMessageIter *dict, const char *k, const char *v) {
    DBusMessageIter e, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
    dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &k);
    dbus_message_iter_open_container(&e, DBUS_TYPE_VARIANT, "s", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
    dbus_message_iter_close_container(&e, &var);
    dbus_message_iter_close_container(dict, &e);
}

static void dict_add_bool(DBusMessageIter *dict, const char *k, dbus_bool_t v) {
    DBusMessageIter e, var;
    dbus_message_iter_open_container(dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
    dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &k);
    dbus_message_iter_open_container(&e, DBUS_TYPE_VARIANT, "b", &var);
    dbus_message_iter_append_basic(&var, DBUS_TYPE_BOOLEAN, &v);
    dbus_message_iter_close_container(&e, &var);
    dbus_message_iter_close_container(dict, &e);
}

static void append_menu_item_props(DBusMessageIter *dict, int32_t id) {
    if (id == MENU_ID_ROOT) {
        dict_add_str(dict, "children-display", "submenu");
    } else if (id == MENU_ID_SEP1) {
        dict_add_str(dict, "type", "separator");
        dict_add_bool(dict, "visible", TRUE);
    } else {
        const char *label = "";
        if (id == MENU_ID_OPEN) label = "Open TailRemote Hub";
        else if (id == MENU_ID_COPY) label = "Copy Share URL";
        else if (id == MENU_ID_AUTH) label = "Re-authorize Portal";
        else if (id == MENU_ID_QUIT) label = "Quit TailRemote";
        dict_add_str(dict, "label", label);
        dict_add_bool(dict, "enabled", TRUE);
        dict_add_bool(dict, "visible", TRUE);
    }
}

static void append_menu_node(DBusMessageIter *parent, int32_t id, int32_t depth) {
    DBusMessageIter st, props, children;
    dbus_message_iter_open_container(parent, DBUS_TYPE_STRUCT, NULL, &st);
    dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &id);
    dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props);
    append_menu_item_props(&props, id);
    dbus_message_iter_close_container(&st, &props);

    dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "v", &children);
    if (id == MENU_ID_ROOT && depth != 0) {
        static const int32_t k_items[] = {
            MENU_ID_OPEN, MENU_ID_COPY, MENU_ID_SEP1, MENU_ID_AUTH, MENU_ID_QUIT
        };
        for (size_t i = 0; i < sizeof(k_items) / sizeof(k_items[0]); ++i) {
            DBusMessageIter var;
            dbus_message_iter_open_container(&children, DBUS_TYPE_VARIANT, "(ia{sv}av)", &var);
            append_menu_node(&var, k_items[i], depth > 0 ? depth - 1 : -1);
            dbus_message_iter_close_container(&children, &var);
        }
    }
    dbus_message_iter_close_container(&st, &children);
    dbus_message_iter_close_container(parent, &st);
}

/* ---------- Object handlers ---------- */

static const char k_sni_introspect[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node>\n"
    "  <interface name=\"org.kde.StatusNotifierItem\">\n"
    "    <property name=\"Category\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"Id\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"Title\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"Status\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"WindowId\" type=\"i\" access=\"read\"/>\n"
    "    <property name=\"IconName\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"IconThemePath\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"IconPixmap\" type=\"a(iiay)\" access=\"read\"/>\n"
    "    <property name=\"OverlayIconName\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"OverlayIconPixmap\" type=\"a(iiay)\" access=\"read\"/>\n"
    "    <property name=\"AttentionIconName\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"AttentionIconPixmap\" type=\"a(iiay)\" access=\"read\"/>\n"
    "    <property name=\"AttentionMovieName\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"ToolTip\" type=\"(sa(iiay)ss)\" access=\"read\"/>\n"
    "    <property name=\"ItemIsMenu\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"Menu\" type=\"o\" access=\"read\"/>\n"
    "    <method name=\"Activate\"><arg name=\"x\" type=\"i\" direction=\"in\"/><arg name=\"y\" type=\"i\" direction=\"in\"/></method>\n"
    "    <method name=\"SecondaryActivate\"><arg name=\"x\" type=\"i\" direction=\"in\"/><arg name=\"y\" type=\"i\" direction=\"in\"/></method>\n"
    "    <method name=\"ContextMenu\"><arg name=\"x\" type=\"i\" direction=\"in\"/><arg name=\"y\" type=\"i\" direction=\"in\"/></method>\n"
    "    <method name=\"Scroll\"><arg name=\"delta\" type=\"i\" direction=\"in\"/><arg name=\"orientation\" type=\"s\" direction=\"in\"/></method>\n"
    "    <signal name=\"NewIcon\"/>\n"
    "    <signal name=\"NewToolTip\"/>\n"
    "    <signal name=\"NewStatus\"><arg name=\"status\" type=\"s\"/></signal>\n"
    "  </interface>\n"
    "</node>\n";

static const char k_menu_introspect[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\" "
    "\"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node>\n"
    "  <interface name=\"com.canonical.dbusmenu\">\n"
    "    <property name=\"Version\" type=\"u\" access=\"read\"/>\n"
    "    <property name=\"TextDirection\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"Status\" type=\"s\" access=\"read\"/>\n"
    "    <method name=\"GetLayout\">\n"
    "      <arg name=\"parentId\" type=\"i\" direction=\"in\"/>\n"
    "      <arg name=\"recursionDepth\" type=\"i\" direction=\"in\"/>\n"
    "      <arg name=\"propertyNames\" type=\"as\" direction=\"in\"/>\n"
    "      <arg name=\"revision\" type=\"u\" direction=\"out\"/>\n"
    "      <arg name=\"layout\" type=\"(ia{sv}av)\" direction=\"out\"/>\n"
    "    </method>\n"
    "    <method name=\"GetGroupProperties\">\n"
    "      <arg name=\"ids\" type=\"ai\" direction=\"in\"/>\n"
    "      <arg name=\"propertyNames\" type=\"as\" direction=\"in\"/>\n"
    "      <arg name=\"properties\" type=\"a(ia{sv})\" direction=\"out\"/>\n"
    "    </method>\n"
    "    <method name=\"Event\">\n"
    "      <arg name=\"id\" type=\"i\" direction=\"in\"/>\n"
    "      <arg name=\"eventId\" type=\"s\" direction=\"in\"/>\n"
    "      <arg name=\"data\" type=\"v\" direction=\"in\"/>\n"
    "      <arg name=\"timestamp\" type=\"u\" direction=\"in\"/>\n"
    "    </method>\n"
    "    <method name=\"AboutToShow\">\n"
    "      <arg name=\"id\" type=\"i\" direction=\"in\"/>\n"
    "      <arg name=\"needUpdate\" type=\"b\" direction=\"out\"/>\n"
    "    </method>\n"
    "  </interface>\n"
    "</node>\n";

static DBusHandlerResult sni_message_handler(DBusConnection *conn, DBusMessage *msg, void *data) {
    tr_tray_sni_t *t = (tr_tray_sni_t *)data;
    DBusMessage *reply = NULL;

    if (dbus_message_is_method_call(msg, DBUS_INTRO_IFACE, "Introspect")) {
        reply = dbus_message_new_method_return(msg);
        const char *xml = k_sni_introspect;
        dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
    } else if (dbus_message_is_method_call(msg, DBUS_PROPS_IFACE, "Get")) {
        const char *iface = NULL, *prop = NULL;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface,
                                  DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID) &&
            iface && prop && strcmp(iface, SNI_IFACE) == 0) {
            reply = dbus_message_new_method_return(msg);
            DBusMessageIter it;
            dbus_message_iter_init_append(reply, &it);
            if (!append_sni_prop_value(t, &it, prop)) {
                dbus_message_unref(reply);
                reply = dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_PROPERTY, "Unknown property");
            }
        } else {
            reply = dbus_message_new_error(msg, DBUS_ERROR_UNKNOWN_INTERFACE, "Unknown interface");
        }
    } else if (dbus_message_is_method_call(msg, DBUS_PROPS_IFACE, "GetAll")) {
        static const char *const k_props[] = {
            "Category", "Id", "Title", "Status", "WindowId",
            "IconName", "IconThemePath", "IconPixmap", "OverlayIconName", "OverlayIconPixmap",
            "AttentionIconName", "AttentionIconPixmap", "AttentionMovieName",
            "ToolTip", "ItemIsMenu", "Menu",
        };
        reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, dict;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        for (size_t i = 0; i < sizeof(k_props) / sizeof(k_props[0]); ++i) {
            DBusMessageIter e;
            dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
            const char *k = k_props[i];
            dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &k);
            append_sni_prop_value(t, &e, k);
            dbus_message_iter_close_container(&dict, &e);
        }
        dbus_message_iter_close_container(&it, &dict);
    } else if (dbus_message_is_method_call(msg, SNI_IFACE, "Activate")) {
        handle_tray_action(t, MENU_ID_OPEN);
        reply = dbus_message_new_method_return(msg);
    } else if (dbus_message_is_method_call(msg, SNI_IFACE, "SecondaryActivate")) {
        handle_tray_action(t, MENU_ID_COPY);
        reply = dbus_message_new_method_return(msg);
    } else if (dbus_message_is_method_call(msg, SNI_IFACE, "ContextMenu") ||
               dbus_message_is_method_call(msg, SNI_IFACE, "Scroll")) {
        reply = dbus_message_new_method_return(msg);
    } else if (dbus_message_is_method_call(msg, MENU_IFACE, "EventGroup")) {
        DBusMessageIter arg, arr;
        if (dbus_message_iter_init(msg, &arg) &&
            dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&arg, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
                DBusMessageIter st;
                dbus_int32_t id = 0;
                const char *ev_id = NULL;
                dbus_message_iter_recurse(&arr, &st);
                if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&st, &id);
                    if (dbus_message_iter_next(&st) &&
                        dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_STRING) {
                        dbus_message_iter_get_basic(&st, &ev_id);
                    }
                }
                if (ev_id && strcmp(ev_id, "clicked") == 0) {
                    handle_tray_action(t, id);
                }
                dbus_message_iter_next(&arr);
            }
        }
        reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, errs;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "i", &errs);
        dbus_message_iter_close_container(&it, &errs);
    } else {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (reply) {
        dbus_connection_send(conn, reply, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(reply);
    }
    return DBUS_HANDLER_RESULT_HANDLED;
}

static DBusHandlerResult menu_message_handler(DBusConnection *conn, DBusMessage *msg, void *data) {
    tr_tray_sni_t *t = (tr_tray_sni_t *)data;
    DBusMessage *reply = NULL;

    if (dbus_message_is_method_call(msg, DBUS_INTRO_IFACE, "Introspect")) {
        reply = dbus_message_new_method_return(msg);
        const char *xml = k_menu_introspect;
        dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID);
    } else if (dbus_message_is_method_call(msg, DBUS_PROPS_IFACE, "Get")) {
        const char *iface = NULL, *prop = NULL;
        if (dbus_message_get_args(msg, NULL, DBUS_TYPE_STRING, &iface,
                                  DBUS_TYPE_STRING, &prop, DBUS_TYPE_INVALID) &&
            iface && prop && strcmp(iface, MENU_IFACE) == 0) {
            reply = dbus_message_new_method_return(msg);
            DBusMessageIter it, var;
            dbus_message_iter_init_append(reply, &it);
            if (strcmp(prop, "Version") == 0) {
                dbus_uint32_t v = 3u;
                dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "u", &var);
                dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &v);
                dbus_message_iter_close_container(&it, &var);
            } else if (strcmp(prop, "TextDirection") == 0) {
                const char *v = "ltr";
                dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
                dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
                dbus_message_iter_close_container(&it, &var);
            } else {
                const char *v = "normal";
                dbus_message_iter_open_container(&it, DBUS_TYPE_VARIANT, "s", &var);
                dbus_message_iter_append_basic(&var, DBUS_TYPE_STRING, &v);
                dbus_message_iter_close_container(&it, &var);
            }
        }
    } else if (dbus_message_is_method_call(msg, DBUS_PROPS_IFACE, "GetAll")) {
        reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, dict, e, var;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "{sv}", &dict);
        {
            const char *k = "Version";
            dbus_uint32_t v = 3u;
            dbus_message_iter_open_container(&dict, DBUS_TYPE_DICT_ENTRY, NULL, &e);
            dbus_message_iter_append_basic(&e, DBUS_TYPE_STRING, &k);
            dbus_message_iter_open_container(&e, DBUS_TYPE_VARIANT, "u", &var);
            dbus_message_iter_append_basic(&var, DBUS_TYPE_UINT32, &v);
            dbus_message_iter_close_container(&e, &var);
            dbus_message_iter_close_container(&dict, &e);
        }
        dict_add_str(&dict, "TextDirection", "ltr");
        dict_add_str(&dict, "Status", "normal");
        dbus_message_iter_close_container(&it, &dict);
    } else if (dbus_message_is_method_call(msg, MENU_IFACE, "GetLayout")) {
        dbus_int32_t parent_id = 0, depth = -1;
        DBusMessageIter arg;
        if (dbus_message_iter_init(msg, &arg)) {
            if (dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_INT32) {
                dbus_message_iter_get_basic(&arg, &parent_id);
                if (dbus_message_iter_next(&arg) &&
                    dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&arg, &depth);
                }
            }
        }
        reply = dbus_message_new_method_return(msg);
        DBusMessageIter it;
        dbus_message_iter_init_append(reply, &it);
        dbus_uint32_t rev = t->menu_rev;
        dbus_message_iter_append_basic(&it, DBUS_TYPE_UINT32, &rev);
        append_menu_node(&it, parent_id, depth);
    } else if (dbus_message_is_method_call(msg, MENU_IFACE, "GetGroupProperties")) {
        reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, arr;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(ia{sv})", &arr);
        DBusMessageIter arg;
        if (dbus_message_iter_init(msg, &arg) &&
            dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_ARRAY) {
            DBusMessageIter ids;
            dbus_message_iter_recurse(&arg, &ids);
            while (dbus_message_iter_get_arg_type(&ids) == DBUS_TYPE_INT32) {
                dbus_int32_t id = 0;
                dbus_message_iter_get_basic(&ids, &id);
                DBusMessageIter st, props;
                dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &st);
                dbus_message_iter_append_basic(&st, DBUS_TYPE_INT32, &id);
                dbus_message_iter_open_container(&st, DBUS_TYPE_ARRAY, "{sv}", &props);
                append_menu_item_props(&props, id);
                dbus_message_iter_close_container(&st, &props);
                dbus_message_iter_close_container(&arr, &st);
                dbus_message_iter_next(&ids);
            }
        }
        dbus_message_iter_close_container(&it, &arr);
    } else if (dbus_message_is_method_call(msg, MENU_IFACE, "AboutToShow")) {
        reply = dbus_message_new_method_return(msg);
        dbus_bool_t need_upd = FALSE;
        dbus_message_append_args(reply, DBUS_TYPE_BOOLEAN, &need_upd, DBUS_TYPE_INVALID);
    } else if (dbus_message_is_method_call(msg, MENU_IFACE, "Event")) {
        dbus_int32_t id = 0;
        const char *ev_id = NULL;
        DBusMessageIter arg;
        if (dbus_message_iter_init(msg, &arg) &&
            dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_INT32) {
            dbus_message_iter_get_basic(&arg, &id);
            if (dbus_message_iter_next(&arg) &&
                dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_STRING) {
                dbus_message_iter_get_basic(&arg, &ev_id);
            }
        }
        if (ev_id && strcmp(ev_id, "clicked") == 0) {
            handle_tray_action(t, id);
        }
        reply = dbus_message_new_method_return(msg);
    } else if (dbus_message_is_method_call(msg, MENU_IFACE, "EventGroup")) {
        DBusMessageIter arg, arr;
        if (dbus_message_iter_init(msg, &arg) &&
            dbus_message_iter_get_arg_type(&arg) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&arg, &arr);
            while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRUCT) {
                DBusMessageIter st;
                dbus_int32_t id = 0;
                const char *ev_id = NULL;
                dbus_message_iter_recurse(&arr, &st);
                if (dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_INT32) {
                    dbus_message_iter_get_basic(&st, &id);
                    if (dbus_message_iter_next(&st) &&
                        dbus_message_iter_get_arg_type(&st) == DBUS_TYPE_STRING) {
                        dbus_message_iter_get_basic(&st, &ev_id);
                    }
                }
                if (ev_id && strcmp(ev_id, "clicked") == 0) {
                    handle_tray_action(t, id);
                }
                dbus_message_iter_next(&arr);
            }
        }
        reply = dbus_message_new_method_return(msg);
        DBusMessageIter it, errs;
        dbus_message_iter_init_append(reply, &it);
        dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "i", &errs);
        dbus_message_iter_close_container(&it, &errs);
    } else {
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    }

    if (reply) {
        dbus_connection_send(conn, reply, NULL);
        dbus_connection_flush(conn);
        dbus_message_unref(reply);
    }
    return DBUS_HANDLER_RESULT_HANDLED;
}

static void register_with_watcher(tr_tray_sni_t *t) {
    if (!t->bus) return;
    DBusMessage *m = dbus_message_new_method_call(SNI_WATCHER_DEST, SNI_WATCHER_PATH,
                                                  SNI_WATCHER_IFACE, "RegisterStatusNotifierItem");
    if (!m) return;
    const char *service = t->bus_name;
    dbus_message_append_args(m, DBUS_TYPE_STRING, &service, DBUS_TYPE_INVALID);
    dbus_message_set_no_reply(m, TRUE);
    dbus_connection_send(t->bus, m, NULL);
    dbus_connection_flush(t->bus);
    dbus_message_unref(m);
}

static void emit_sni_signal(tr_tray_sni_t *t, const char *member) {
    if (!t->bus) return;
    DBusMessage *sig = dbus_message_new_signal(SNI_OBJ_PATH, SNI_IFACE, member);
    if (!sig) return;
    dbus_connection_send(t->bus, sig, NULL);
    dbus_connection_flush(t->bus);
    dbus_message_unref(sig);
}

static DBusHandlerResult watcher_filter(DBusConnection *conn, DBusMessage *msg, void *data) {
    (void)conn;
    tr_tray_sni_t *t = (tr_tray_sni_t *)data;
    if (dbus_message_is_signal(msg, "org.freedesktop.DBus", "NameOwnerChanged")) {
        const char *name = NULL, *old_o = NULL, *new_o = NULL;
        if (dbus_message_get_args(msg, NULL,
                                  DBUS_TYPE_STRING, &name,
                                  DBUS_TYPE_STRING, &old_o,
                                  DBUS_TYPE_STRING, &new_o,
                                  DBUS_TYPE_INVALID) &&
            name && strcmp(name, SNI_WATCHER_DEST) == 0 && new_o && new_o[0]) {
            register_with_watcher(t);
        }
    }
    return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
}

static const DBusObjectPathVTable k_sni_vtable = {
    .unregister_function = NULL,
    .message_function = sni_message_handler,
};

static const DBusObjectPathVTable k_menu_vtable = {
    .unregister_function = NULL,
    .message_function = menu_message_handler,
};

static void *tray_thread_main(void *arg) {
    tr_tray_sni_t *t = (tr_tray_sni_t *)arg;

    DBusError err;
    dbus_error_init(&err);
    t->bus = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!t->bus) {
        dbus_error_free(&err);
        return NULL;
    }
    dbus_connection_set_exit_on_disconnect(t->bus, FALSE);

    snprintf(t->bus_name, sizeof(t->bus_name), "org.kde.StatusNotifierItem-%u-1", (unsigned)getpid());
    dbus_bus_request_name(t->bus, t->bus_name, DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
    }

    dbus_connection_register_object_path(t->bus, SNI_OBJ_PATH, &k_sni_vtable, t);
    dbus_connection_register_object_path(t->bus, MENU_OBJ_PATH, &k_menu_vtable, t);
    dbus_connection_add_filter(t->bus, watcher_filter, t, NULL);

    dbus_bus_add_match(t->bus,
        "type='signal',interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'",
        NULL);
    dbus_connection_flush(t->bus);

    register_with_watcher(t);

    while (!atomic_load(&t->stop_req)) {
        if (atomic_exchange(&t->tooltip_dirty, false)) {
            emit_sni_signal(t, "NewToolTip");
            emit_sni_signal(t, "NewIcon");
        }
        if (!dbus_connection_read_write_dispatch(t->bus, 200)) {
            break;
        }
    }

    dbus_connection_remove_filter(t->bus, watcher_filter, t);
    dbus_connection_unregister_object_path(t->bus, MENU_OBJ_PATH);
    dbus_connection_unregister_object_path(t->bus, SNI_OBJ_PATH);
    dbus_connection_close(t->bus);
    dbus_connection_unref(t->bus);
    t->bus = NULL;
    return NULL;
}

tr_tray_sni_t *tr_tray_sni_start(uint16_t host_port,
                                 const char *initial_url,
                                 tr_tray_quit_cb on_quit,
                                 void *userdata) {
    const char *no_tray = getenv("TAILREMOTE_NO_TRAY");
    if (no_tray && strcmp(no_tray, "1") == 0) {
        return NULL;
    }

    dbus_threads_init_default();

    tr_tray_sni_t *t = (tr_tray_sni_t *)calloc(1, sizeof(*t));
    if (!t) return NULL;
    pthread_mutex_init(&t->mu, NULL);
    atomic_init(&t->stop_req, false);
    atomic_init(&t->tooltip_dirty, false);
    t->host_port = host_port ? host_port : 7442;
    t->menu_rev = 1;
    t->on_quit = on_quit;
    t->userdata = userdata;
    if (initial_url && initial_url[0]) {
        snprintf(t->url, sizeof(t->url), "%s", initial_url);
    }

    ssize_t n = readlink("/proc/self/exe", t->self_exe, sizeof(t->self_exe) - 1);
    if (n > 0) {
        t->self_exe[n] = '\0';
    }

    if (pthread_create(&t->thread, NULL, tray_thread_main, t) != 0) {
        pthread_mutex_destroy(&t->mu);
        free(t);
        return NULL;
    }
    t->thread_started = true;
    return t;
}

void tr_tray_sni_update(tr_tray_sni_t *tray, const char *url, int connections) {
    if (!tray) return;
    pthread_mutex_lock(&tray->mu);
    bool changed = (tray->connections != connections);
    if (url && url[0] && strcmp(tray->url, url) != 0) {
        snprintf(tray->url, sizeof(tray->url), "%s", url);
        changed = true;
    }
    tray->connections = connections;
    pthread_mutex_unlock(&tray->mu);
    if (changed) {
        atomic_store(&tray->tooltip_dirty, true);
    }
}

void tr_tray_sni_destroy(tr_tray_sni_t *tray) {
    if (!tray) return;
    atomic_store(&tray->stop_req, true);
    if (tray->thread_started) {
        pthread_join(tray->thread, NULL);
        tray->thread_started = false;
    }
    pthread_mutex_destroy(&tray->mu);
    free(tray);
}
