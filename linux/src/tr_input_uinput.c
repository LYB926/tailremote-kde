#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_input_uinput.h"
#include "tr_input_evdev.h"
#include "capture/tr_displays_kde.h"

#include <linux/input.h>
#include <linux/uinput.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

enum {
    TR_UINPUT_ABS_MAX = 65535,
    TR_UINPUT_GEOM_TTL_MS = 2000,
};

struct tr_uinput {
    pthread_mutex_t lock;
    atomic_int refcount;
    int kbd_fd;
    int abs_fd;

    char target_display[64];
    int64_t geom_refreshed_ms;
    bool geom_valid;
    double desk_x, desk_y, desk_w, desk_h;
    double mon_x, mon_y, mon_w, mon_h;

    uint32_t held_buttons;
    uint64_t pressed_keys[4];
    double wheel_accum_v;
    double wheel_accum_h;
};

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static bool bit_get(const uint64_t bits[4], uint32_t kc) {
    return kc < 256u && ((bits[kc >> 6] & (1ULL << (kc & 63u))) != 0);
}

static void bit_set(uint64_t bits[4], uint32_t kc, bool down) {
    if (kc >= 256u) return;
    uint64_t mask = 1ULL << (kc & 63u);
    if (down) bits[kc >> 6] |= mask;
    else bits[kc >> 6] &= ~mask;
}

static void emit_ev(int fd, uint16_t type, uint16_t code, int32_t value) {
    if (fd < 0) return;
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    ssize_t ign = write(fd, &ev, sizeof(ev));
    (void)ign;
}

static void emit_syn(int fd) {
    emit_ev(fd, EV_SYN, SYN_REPORT, 0);
}

static int create_uinput_keyboard(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;

    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
        close(fd);
        return -1;
    }

    for (int kc = 1; kc < 248; ++kc) {
        (void)ioctl(fd, UI_SET_KEYBIT, kc);
    }

    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor  = 0x1d6b;
    setup.id.product = 0x7472;
    setup.id.version = 1;
    snprintf(setup.name, sizeof(setup.name), "TailRemote Virtual Keyboard");

    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 ||
        ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_uinput_abs_pointer(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;

    /* Separate absolute pointer (QEMU tablet style, no REL_X/REL_Y so libinput stays clean) */
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0 ||
        ioctl(fd, UI_SET_EVBIT, EV_REL) < 0 ||
        ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
        close(fd);
        return -1;
    }

    (void)ioctl(fd, UI_SET_KEYBIT, BTN_LEFT);
    (void)ioctl(fd, UI_SET_KEYBIT, BTN_RIGHT);
    (void)ioctl(fd, UI_SET_KEYBIT, BTN_MIDDLE);
    (void)ioctl(fd, UI_SET_KEYBIT, BTN_SIDE);
    (void)ioctl(fd, UI_SET_KEYBIT, BTN_EXTRA);

    (void)ioctl(fd, UI_SET_RELBIT, REL_WHEEL);
    (void)ioctl(fd, UI_SET_RELBIT, REL_HWHEEL);
#ifdef REL_WHEEL_HI_RES
    (void)ioctl(fd, UI_SET_RELBIT, REL_WHEEL_HI_RES);
#endif
#ifdef REL_HWHEEL_HI_RES
    (void)ioctl(fd, UI_SET_RELBIT, REL_HWHEEL_HI_RES);
#endif

    (void)ioctl(fd, UI_SET_ABSBIT, ABS_X);
    (void)ioctl(fd, UI_SET_ABSBIT, ABS_Y);

    struct uinput_abs_setup ax;
    memset(&ax, 0, sizeof(ax));
    ax.code = ABS_X;
    ax.absinfo.minimum = 0;
    ax.absinfo.maximum = TR_UINPUT_ABS_MAX;
    if (ioctl(fd, UI_ABS_SETUP, &ax) < 0) {
        close(fd);
        return -1;
    }

    struct uinput_abs_setup ay;
    memset(&ay, 0, sizeof(ay));
    ay.code = ABS_Y;
    ay.absinfo.minimum = 0;
    ay.absinfo.maximum = TR_UINPUT_ABS_MAX;
    if (ioctl(fd, UI_ABS_SETUP, &ay) < 0) {
        close(fd);
        return -1;
    }

    struct uinput_setup setup;
    memset(&setup, 0, sizeof(setup));
    setup.id.bustype = BUS_USB;
    setup.id.vendor  = 0x1d6b;
    setup.id.product = 0x7473;
    setup.id.version = 1;
    snprintf(setup.name, sizeof(setup.name), "TailRemote Virtual Pointer");

    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 ||
        ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void refresh_geometry_locked(tr_uinput_t *u, bool force) {
    int64_t now = mono_ms();
    if (!force && u->geom_valid && (now - u->geom_refreshed_ms) < TR_UINPUT_GEOM_TTL_MS) {
        return;
    }
    u->geom_refreshed_ms = now;
    tr_display_t list[16];
    int n = tr_displays_kde_list(list, 16);
    if (n > 0) {
        u->geom_valid = tr_displays_kde_map_geometry(
            list, n, u->target_display,
            &u->desk_x, &u->desk_y, &u->desk_w, &u->desk_h,
            &u->mon_x, &u->mon_y, &u->mon_w, &u->mon_h);
    }
}

bool tr_uinput_available(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    close(fd);
    return true;
}

static pthread_mutex_t g_uinput_singleton_mu = PTHREAD_MUTEX_INITIALIZER;
static tr_uinput_t *g_uinput_singleton = NULL;

tr_uinput_t *tr_uinput_create(const char *display_id) {
    pthread_mutex_lock(&g_uinput_singleton_mu);
    if (g_uinput_singleton) {
        atomic_fetch_add(&g_uinput_singleton->refcount, 1);
        tr_uinput_t *u = g_uinput_singleton;
        pthread_mutex_unlock(&g_uinput_singleton_mu);
        if (display_id && display_id[0]) {
            tr_uinput_set_output(u, display_id);
        }
        return u;
    }

    int kbd = create_uinput_keyboard();
    if (kbd < 0) {
        pthread_mutex_unlock(&g_uinput_singleton_mu);
        return NULL;
    }
    int abs = create_uinput_abs_pointer();
    if (abs < 0) {
        (void)ioctl(kbd, UI_DEV_DESTROY);
        close(kbd);
        pthread_mutex_unlock(&g_uinput_singleton_mu);
        return NULL;
    }

    tr_uinput_t *u = (tr_uinput_t *)calloc(1, sizeof(*u));
    if (!u) {
        (void)ioctl(abs, UI_DEV_DESTROY);
        close(abs);
        (void)ioctl(kbd, UI_DEV_DESTROY);
        close(kbd);
        pthread_mutex_unlock(&g_uinput_singleton_mu);
        return NULL;
    }
    pthread_mutex_init(&u->lock, NULL);
    atomic_init(&u->refcount, 1);
    u->kbd_fd = kbd;
    u->abs_fd = abs;
    if (display_id && display_id[0]) {
        snprintf(u->target_display, sizeof(u->target_display), "%s", display_id);
    }
    refresh_geometry_locked(u, true);
    g_uinput_singleton = u;
    pthread_mutex_unlock(&g_uinput_singleton_mu);
    fprintf(stderr, "[input] /dev/uinput virtual keyboard + pointer active\n");
    return u;
}

void tr_uinput_set_output(tr_uinput_t *u, const char *display_id) {
    if (!u) return;
    pthread_mutex_lock(&u->lock);
    if (display_id && display_id[0]) {
        snprintf(u->target_display, sizeof(u->target_display), "%s", display_id);
    } else {
        u->target_display[0] = '\0';
    }
    refresh_geometry_locked(u, true);
    pthread_mutex_unlock(&u->lock);
}

void tr_uinput_destroy(tr_uinput_t *u) {
    if (!u) return;
    tr_uinput_release_all(u);

    pthread_mutex_lock(&g_uinput_singleton_mu);
    if (atomic_fetch_sub(&u->refcount, 1) != 1) {
        pthread_mutex_unlock(&g_uinput_singleton_mu);
        return;
    }
    if (g_uinput_singleton == u) {
        g_uinput_singleton = NULL;
    }
    pthread_mutex_unlock(&g_uinput_singleton_mu);

    pthread_mutex_lock(&u->lock);
    if (u->abs_fd >= 0) {
        (void)ioctl(u->abs_fd, UI_DEV_DESTROY);
        close(u->abs_fd);
        u->abs_fd = -1;
    }
    if (u->kbd_fd >= 0) {
        (void)ioctl(u->kbd_fd, UI_DEV_DESTROY);
        close(u->kbd_fd);
        u->kbd_fd = -1;
    }
    pthread_mutex_unlock(&u->lock);
    pthread_mutex_destroy(&u->lock);
    free(u);
}

void tr_uinput_mouse_move(tr_uinput_t *u, double norm_x, double norm_y) {
    if (!u) return;
    if (!isfinite(norm_x)) norm_x = 0.0;
    if (!isfinite(norm_y)) norm_y = 0.0;
    if (norm_x < 0.0) norm_x = 0.0;
    if (norm_x > 1.0) norm_x = 1.0;
    if (norm_y < 0.0) norm_y = 0.0;
    if (norm_y > 1.0) norm_y = 1.0;

    pthread_mutex_lock(&u->lock);
    refresh_geometry_locked(u, false);

    double u_nx = norm_x;
    double u_ny = norm_y;
    if (u->geom_valid && u->desk_w > 0.0 && u->desk_h > 0.0) {
        double gx = u->mon_x + norm_x * u->mon_w;
        double gy = u->mon_y + norm_y * u->mon_h;
        u_nx = (gx - u->desk_x) / u->desk_w;
        u_ny = (gy - u->desk_y) / u->desk_h;
        if (u_nx < 0.0) u_nx = 0.0;
        if (u_nx > 1.0) u_nx = 1.0;
        if (u_ny < 0.0) u_ny = 0.0;
        if (u_ny > 1.0) u_ny = 1.0;
    }

    int32_t ax = (int32_t)lround(u_nx * (double)TR_UINPUT_ABS_MAX);
    int32_t ay = (int32_t)lround(u_ny * (double)TR_UINPUT_ABS_MAX);

    emit_ev(u->abs_fd, EV_ABS, ABS_X, ax);
    emit_ev(u->abs_fd, EV_ABS, ABS_Y, ay);
    emit_syn(u->abs_fd);
    pthread_mutex_unlock(&u->lock);
}

void tr_uinput_mouse_button(tr_uinput_t *u, uint32_t button_index, bool down) {
    if (!u || button_index > 4u) return;
    uint32_t code = tr_dom_button_to_evdev(button_index);
    if (code == 0) return;

    pthread_mutex_lock(&u->lock);
    uint32_t bit = 1u << button_index;
    if (down) u->held_buttons |= bit;
    else u->held_buttons &= ~bit;
    emit_ev(u->abs_fd, EV_KEY, (uint16_t)code, down ? 1 : 0);
    emit_syn(u->abs_fd);
    pthread_mutex_unlock(&u->lock);
}

void tr_uinput_mouse_wheel(tr_uinput_t *u, double dx, double dy) {
    if (!u) return;
    if (!isfinite(dx)) dx = 0.0;
    if (!isfinite(dy)) dy = 0.0;
    if (dx == 0.0 && dy == 0.0) return;

    pthread_mutex_lock(&u->lock);
    bool emitted = false;

    /* Wayland/browser dy > 0 scrolls down; Linux evdev REL_WHEEL > 0 scrolls up */
    if (dy != 0.0) {
        double hi = -dy * 2.4;
        int32_t hi_int = (int32_t)lround(hi);
        if (hi_int == 0) hi_int = (dy > 0.0) ? -12 : 12;
#ifdef REL_WHEEL_HI_RES
        emit_ev(u->abs_fd, EV_REL, REL_WHEEL_HI_RES, hi_int);
        emitted = true;
#endif
        u->wheel_accum_v += (double)hi_int;
        int32_t notches = (int32_t)(u->wheel_accum_v / 120.0);
        if (notches != 0) {
            u->wheel_accum_v -= (double)notches * 120.0;
            emit_ev(u->abs_fd, EV_REL, REL_WHEEL, notches);
            emitted = true;
        }
    }

    if (dx != 0.0) {
        double hi = dx * 2.4;
        int32_t hi_int = (int32_t)lround(hi);
        if (hi_int == 0) hi_int = (dx > 0.0) ? 12 : -12;
#ifdef REL_HWHEEL_HI_RES
        emit_ev(u->abs_fd, EV_REL, REL_HWHEEL_HI_RES, hi_int);
        emitted = true;
#endif
        u->wheel_accum_h += (double)hi_int;
        int32_t notches = (int32_t)(u->wheel_accum_h / 120.0);
        if (notches != 0) {
            u->wheel_accum_h -= (double)notches * 120.0;
            emit_ev(u->abs_fd, EV_REL, REL_HWHEEL, notches);
            emitted = true;
        }
    }

    if (emitted) {
        emit_syn(u->abs_fd);
    }
    pthread_mutex_unlock(&u->lock);
}

void tr_uinput_key(tr_uinput_t *u, uint32_t evdev_keycode, bool down) {
    if (!u || evdev_keycode == 0 || evdev_keycode >= 248u) return;
    pthread_mutex_lock(&u->lock);
    bit_set(u->pressed_keys, evdev_keycode, down);
    emit_ev(u->kbd_fd, EV_KEY, (uint16_t)evdev_keycode, down ? 1 : 0);
    emit_syn(u->kbd_fd);
    pthread_mutex_unlock(&u->lock);
}

void tr_uinput_release_all(tr_uinput_t *u) {
    if (!u) return;
    pthread_mutex_lock(&u->lock);
    if (u->held_buttons != 0) {
        for (uint32_t idx = 0; idx <= 4u; ++idx) {
            if (u->held_buttons & (1u << idx)) {
                uint32_t code = tr_dom_button_to_evdev(idx);
                if (code != 0) {
                    emit_ev(u->abs_fd, EV_KEY, (uint16_t)code, 0);
                }
            }
        }
        u->held_buttons = 0;
        emit_syn(u->abs_fd);
    }

    bool any_key = false;
    for (uint32_t kc = 1; kc < 248u; ++kc) {
        if (bit_get(u->pressed_keys, kc)) {
            emit_ev(u->kbd_fd, EV_KEY, (uint16_t)kc, 0);
            bit_set(u->pressed_keys, kc, false);
            any_key = true;
        }
    }
    if (any_key) {
        emit_syn(u->kbd_fd);
    }
    u->wheel_accum_v = 0.0;
    u->wheel_accum_h = 0.0;
    pthread_mutex_unlock(&u->lock);
}
