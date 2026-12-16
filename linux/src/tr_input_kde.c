#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "tr_input_kde.h"
#include "tr_input_evdev.h"
#include "tr_input_uinput.h"
#include "portal/tr_portal_session.h"

#ifdef TAILREMOTE_HAS_LIBEI
#include <libei.h>
#endif

#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

enum {
    TR_EIS_MAX_DEVICES = 16,
};

struct tr_input_kde {
    pthread_mutex_t lock;

    bool allow_uinput;
    bool allow_eis;

    tr_uinput_t *uinput;
    tr_dbus_idle_inhibit_t *idle_inh;

    /* Attached Portal session (for Tier-2 libei / Notify* fallback) */
    tr_portal_session_t *portal;
    tr_portal_stream_info_t stream_info;
    bool eis_attempted;
    bool eis_failed;

#ifdef TAILREMOTE_HAS_LIBEI
    struct ei *ei;
    struct ei_device *ei_devs[TR_EIS_MAX_DEVICES];
    size_t ei_dev_count;
    uint32_t ei_seq;
#endif

    uint32_t held_buttons;
    uint64_t pressed_keys[4];
};

static bool bit_get(const uint64_t bits[4], uint32_t kc) {
    return kc < 256u && ((bits[kc >> 6] & (1ULL << (kc & 63u))) != 0);
}

static void bit_set(uint64_t bits[4], uint32_t kc, bool down) {
    if (kc >= 256u) return;
    uint64_t mask = 1ULL << (kc & 63u);
    if (down) bits[kc >> 6] |= mask;
    else bits[kc >> 6] &= ~mask;
}

#ifdef TAILREMOTE_HAS_LIBEI
static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void eis_close_locked(tr_input_kde_t *in) {
    for (size_t i = 0; i < in->ei_dev_count; ++i) {
        if (in->ei_devs[i]) {
            ei_device_unref(in->ei_devs[i]);
            in->ei_devs[i] = NULL;
        }
    }
    in->ei_dev_count = 0;
    if (in->ei) {
        in->ei = ei_unref(in->ei);
    }
}

static bool eis_dispatch_locked(tr_input_kde_t *in) {
    if (!in->ei) return false;
    ei_dispatch(in->ei);
    struct ei_event *ev = NULL;
    while ((ev = ei_get_event(in->ei)) != NULL) {
        struct ei_device *dev = ei_event_get_device(ev);
        switch (ei_event_get_type(ev)) {
            case EI_EVENT_SEAT_ADDED:
                ei_seat_bind_capabilities(ei_event_get_seat(ev),
                    EI_DEVICE_CAP_POINTER,
                    EI_DEVICE_CAP_POINTER_ABSOLUTE,
                    EI_DEVICE_CAP_BUTTON,
                    EI_DEVICE_CAP_SCROLL,
                    EI_DEVICE_CAP_KEYBOARD,
                    NULL);
                break;
            case EI_EVENT_DEVICE_RESUMED: {
                bool found = false;
                for (size_t i = 0; i < in->ei_dev_count; ++i) {
                    if (in->ei_devs[i] == dev) {
                        found = true;
                        break;
                    }
                }
                if (!found && in->ei_dev_count < TR_EIS_MAX_DEVICES) {
                    in->ei_devs[in->ei_dev_count++] = ei_device_ref(dev);
                    ei_device_start_emulating(dev, ++in->ei_seq);
                }
                break;
            }
            case EI_EVENT_DEVICE_PAUSED:
            case EI_EVENT_DEVICE_REMOVED:
                for (size_t i = 0; i < in->ei_dev_count; ++i) {
                    if (in->ei_devs[i] == dev) {
                        ei_device_unref(in->ei_devs[i]);
                        in->ei_devs[i] = in->ei_devs[in->ei_dev_count - 1];
                        in->ei_devs[--in->ei_dev_count] = NULL;
                        break;
                    }
                }
                break;
            case EI_EVENT_DISCONNECT:
                in->eis_failed = true;
                break;
            default:
                break;
        }
        ei_event_unref(ev);
    }
    return !in->eis_failed;
}

static struct ei_device *eis_find_device_locked(tr_input_kde_t *in, enum ei_device_capability cap) {
    for (size_t i = 0; i < in->ei_dev_count; ++i) {
        if (in->ei_devs[i] && ei_device_has_capability(in->ei_devs[i], cap)) {
            return in->ei_devs[i];
        }
    }
    return NULL;
}

static struct ei_region *eis_find_region_locked(tr_input_kde_t *in, struct ei_device *dev) {
    struct ei_region *first_valid = NULL;
    for (size_t i = 0;; ++i) {
        struct ei_region *reg = ei_device_get_region(dev, i);
        if (!reg) break;
        if (ei_region_get_width(reg) == 0 || ei_region_get_height(reg) == 0) continue;
        if (!first_valid) first_valid = reg;
        const char *mid = ei_region_get_mapping_id(reg);
        if (mid && in->stream_info.mapping_id[0] && strcmp(mid, in->stream_info.mapping_id) == 0) {
            return reg;
        }
    }
    return first_valid;
}

static void eis_try_open_locked(tr_input_kde_t *in) {
    if (!in->allow_eis || !in->portal || in->eis_attempted) return;
    in->eis_attempted = true;

    int fd = tr_portal_session_connect_eis(in->portal);
    if (fd < 0) {
        in->eis_failed = true;
        return;
    }

    in->ei = ei_new_sender(NULL);
    if (!in->ei) {
        close(fd);
        in->eis_failed = true;
        return;
    }
    ei_configure_name(in->ei, "TailRemote");
    if (ei_setup_backend_fd(in->ei, fd) != 0) {
        eis_close_locked(in);
        in->eis_failed = true;
        return;
    }

    int64_t deadline = mono_ms() + 2000;
    while (eis_dispatch_locked(in)) {
        if (eis_find_device_locked(in, EI_DEVICE_CAP_POINTER_ABSOLUTE) &&
            eis_find_device_locked(in, EI_DEVICE_CAP_KEYBOARD)) {
            fprintf(stderr, "[input] Portal libei (EIS) input active\n");
            return;
        }
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) break;
        struct pollfd pfd = { .fd = ei_get_fd(in->ei), .events = POLLIN, .revents = 0 };
        int rc = poll(&pfd, 1, (int)rem);
        if (rc < 0 && errno != EINTR) break;
    }

    if (!eis_find_device_locked(in, EI_DEVICE_CAP_POINTER_ABSOLUTE) &&
        !eis_find_device_locked(in, EI_DEVICE_CAP_KEYBOARD)) {
        fprintf(stderr, "[input] Portal libei handshake timed out; falling back to D-Bus Notify*\n");
        eis_close_locked(in);
        in->eis_failed = true;
    }
}
#endif

static void detach_portal_locked(tr_input_kde_t *in) {
#ifdef TAILREMOTE_HAS_LIBEI
    eis_close_locked(in);
#endif
    if (in->portal) {
        tr_portal_session_unref(in->portal);
        in->portal = NULL;
    }
    memset(&in->stream_info, 0, sizeof(in->stream_info));
    in->eis_attempted = false;
    in->eis_failed = false;
}

static bool ensure_portal_locked(tr_input_kde_t *in) {
    tr_portal_session_t *active = tr_portal_session_acquire_active();
    if (!active) {
        if (in->portal) detach_portal_locked(in);
        return false;
    }
    if (active != in->portal) {
        detach_portal_locked(in);
        in->portal = active;
        (void)tr_portal_session_info(in->portal, &in->stream_info);
    } else {
        tr_portal_session_unref(active);
    }

    if (!tr_portal_session_alive(in->portal)) {
        detach_portal_locked(in);
        return false;
    }

#ifdef TAILREMOTE_HAS_LIBEI
    if (in->allow_eis && !in->eis_attempted) {
        eis_try_open_locked(in);
    }
    if (in->ei) {
        (void)eis_dispatch_locked(in);
    }
#endif
    return true;
}

tr_input_kde_t *tr_input_kde_create(const char *display_id) {
    tr_input_kde_t *in = (tr_input_kde_t *)calloc(1, sizeof(*in));
    if (!in) return NULL;
    pthread_mutex_init(&in->lock, NULL);

    in->allow_uinput = true;
    in->allow_eis = true;

    const char *env = getenv("TAILREMOTE_INPUT");
    if (env && env[0]) {
        if (strcasecmp(env, "eis") == 0) {
            in->allow_uinput = false;
            in->allow_eis = true;
        } else if (strcasecmp(env, "portal") == 0 || strcasecmp(env, "notify") == 0) {
            in->allow_uinput = false;
            in->allow_eis = false;
        } else if (strcasecmp(env, "uinput") == 0) {
            in->allow_uinput = true;
            in->allow_eis = false;
        }
    }

    if (in->allow_uinput) {
        in->uinput = tr_uinput_create(display_id);
        if (!in->uinput) {
            fprintf(stderr, "[input] /dev/uinput unavailable; will use Portal libei/Notify* fallback\n");
        }
    }

    in->idle_inh = tr_dbus_idle_inhibit_create();
    return in;
}

void tr_input_kde_set_output(tr_input_kde_t *in, const char *display_id) {
    if (!in) return;
    pthread_mutex_lock(&in->lock);
    if (in->uinput) {
        tr_uinput_set_output(in->uinput, display_id);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_kde_destroy(tr_input_kde_t *in) {
    if (!in) return;
    tr_input_kde_release_all(in);
    pthread_mutex_lock(&in->lock);
    detach_portal_locked(in);
    if (in->uinput) {
        tr_uinput_destroy(in->uinput);
        in->uinput = NULL;
    }
    if (in->idle_inh) {
        tr_dbus_idle_inhibit_destroy(in->idle_inh);
        in->idle_inh = NULL;
    }
    pthread_mutex_unlock(&in->lock);
    pthread_mutex_destroy(&in->lock);
    free(in);
}

void tr_input_kde_mouse_move(tr_input_kde_t *in, double norm_x, double norm_y) {
    if (!in) return;
    if (!isfinite(norm_x)) norm_x = 0.0;
    if (!isfinite(norm_y)) norm_y = 0.0;
    if (norm_x < 0.0) norm_x = 0.0;
    if (norm_x > 1.0) norm_x = 1.0;
    if (norm_y < 0.0) norm_y = 0.0;
    if (norm_y > 1.0) norm_y = 1.0;

    pthread_mutex_lock(&in->lock);
    if (in->uinput) {
        tr_uinput_mouse_move(in->uinput, norm_x, norm_y);
        pthread_mutex_unlock(&in->lock);
        return;
    }

    if (ensure_portal_locked(in)) {
#ifdef TAILREMOTE_HAS_LIBEI
        if (in->ei && !in->eis_failed) {
            struct ei_device *dev = eis_find_device_locked(in, EI_DEVICE_CAP_POINTER_ABSOLUTE);
            struct ei_region *reg = dev ? eis_find_region_locked(in, dev) : NULL;
            if (dev && reg) {
                double tx = (double)ei_region_get_x(reg) + norm_x * (double)ei_region_get_width(reg);
                double ty = (double)ei_region_get_y(reg) + norm_y * (double)ei_region_get_height(reg);
                ei_device_pointer_motion_absolute(dev, tx, ty);
                ei_device_frame(dev, ei_now(in->ei));
                (void)eis_dispatch_locked(in);
                pthread_mutex_unlock(&in->lock);
                return;
            }
        }
#endif
        double lw = in->stream_info.logical_w > 0 ? (double)in->stream_info.logical_w : 1920.0;
        double lh = in->stream_info.logical_h > 0 ? (double)in->stream_info.logical_h : 1080.0;
        (void)tr_portal_session_notify_pointer_abs(in->portal, norm_x * lw, norm_y * lh);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_kde_mouse_button(tr_input_kde_t *in, uint32_t button_index, bool down) {
    if (!in || button_index > 4u) return;
    uint32_t code = tr_dom_button_to_evdev(button_index);
    if (code == 0) return;

    pthread_mutex_lock(&in->lock);
    if (in->uinput) {
        tr_uinput_mouse_button(in->uinput, button_index, down);
        pthread_mutex_unlock(&in->lock);
        return;
    }

    uint32_t bit = 1u << button_index;
    if (down) in->held_buttons |= bit;
    else in->held_buttons &= ~bit;

    if (ensure_portal_locked(in)) {
#ifdef TAILREMOTE_HAS_LIBEI
        if (in->ei && !in->eis_failed) {
            struct ei_device *dev = eis_find_device_locked(in, EI_DEVICE_CAP_BUTTON);
            if (dev) {
                ei_device_button_button(dev, code, down);
                ei_device_frame(dev, ei_now(in->ei));
                (void)eis_dispatch_locked(in);
                pthread_mutex_unlock(&in->lock);
                return;
            }
        }
#endif
        (void)tr_portal_session_notify_pointer_button(in->portal, (int32_t)code, down);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_kde_mouse_wheel(tr_input_kde_t *in, double dx, double dy) {
    if (!in) return;
    if (!isfinite(dx)) dx = 0.0;
    if (!isfinite(dy)) dy = 0.0;
    if (dx == 0.0 && dy == 0.0) return;

    pthread_mutex_lock(&in->lock);
    if (in->uinput) {
        tr_uinput_mouse_wheel(in->uinput, dx, dy);
        pthread_mutex_unlock(&in->lock);
        return;
    }

    if (ensure_portal_locked(in)) {
#ifdef TAILREMOTE_HAS_LIBEI
        if (in->ei && !in->eis_failed) {
            struct ei_device *dev = eis_find_device_locked(in, EI_DEVICE_CAP_SCROLL);
            if (dev) {
                ei_device_scroll_delta(dev, dx, dy);
                ei_device_scroll_stop(dev, true, true);
                ei_device_frame(dev, ei_now(in->ei));
                (void)eis_dispatch_locked(in);
                pthread_mutex_unlock(&in->lock);
                return;
            }
        }
#endif
        (void)tr_portal_session_notify_pointer_axis(in->portal, dx, dy);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_kde_key(tr_input_kde_t *in, const char *dom_code, bool down, uint8_t mods) {
    (void)mods;
    if (!in || !dom_code) return;
    uint32_t keycode = tr_dom_code_to_evdev(dom_code);
    if (keycode == 0) return;

    pthread_mutex_lock(&in->lock);
    if (in->uinput) {
        tr_uinput_key(in->uinput, keycode, down);
        pthread_mutex_unlock(&in->lock);
        return;
    }

    bit_set(in->pressed_keys, keycode, down);
    if (ensure_portal_locked(in)) {
#ifdef TAILREMOTE_HAS_LIBEI
        if (in->ei && !in->eis_failed) {
            struct ei_device *dev = eis_find_device_locked(in, EI_DEVICE_CAP_KEYBOARD);
            if (dev) {
                ei_device_keyboard_key(dev, keycode, down);
                ei_device_frame(dev, ei_now(in->ei));
                (void)eis_dispatch_locked(in);
                pthread_mutex_unlock(&in->lock);
                return;
            }
        }
#endif
        (void)tr_portal_session_notify_key(in->portal, (int32_t)keycode, down);
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_kde_release_all(tr_input_kde_t *in) {
    if (!in) return;
    pthread_mutex_lock(&in->lock);
    if (in->uinput) {
        tr_uinput_release_all(in->uinput);
        pthread_mutex_unlock(&in->lock);
        return;
    }

    if (in->portal && tr_portal_session_alive(in->portal)) {
        if (in->held_buttons != 0) {
            for (uint32_t idx = 0; idx <= 4u; ++idx) {
                if (in->held_buttons & (1u << idx)) {
                    uint32_t code = tr_dom_button_to_evdev(idx);
                    if (code != 0) {
#ifdef TAILREMOTE_HAS_LIBEI
                        struct ei_device *bdev = (in->ei && !in->eis_failed)
                            ? eis_find_device_locked(in, EI_DEVICE_CAP_BUTTON) : NULL;
                        if (bdev) {
                            ei_device_button_button(bdev, code, false);
                            ei_device_frame(bdev, ei_now(in->ei));
                        } else
#endif
                        {
                            (void)tr_portal_session_notify_pointer_button(in->portal, (int32_t)code, false);
                        }
                    }
                }
            }
            in->held_buttons = 0;
        }
        for (uint32_t kc = 1; kc < 256u; ++kc) {
            if (bit_get(in->pressed_keys, kc)) {
                bit_set(in->pressed_keys, kc, false);
#ifdef TAILREMOTE_HAS_LIBEI
                struct ei_device *kdev = (in->ei && !in->eis_failed)
                    ? eis_find_device_locked(in, EI_DEVICE_CAP_KEYBOARD) : NULL;
                if (kdev) {
                    ei_device_keyboard_key(kdev, kc, false);
                    ei_device_frame(kdev, ei_now(in->ei));
                } else
#endif
                {
                    (void)tr_portal_session_notify_key(in->portal, (int32_t)kc, false);
                }
            }
        }
#ifdef TAILREMOTE_HAS_LIBEI
        if (in->ei) (void)eis_dispatch_locked(in);
#endif
    } else {
        in->held_buttons = 0;
        memset(in->pressed_keys, 0, sizeof(in->pressed_keys));
    }
    pthread_mutex_unlock(&in->lock);
}

void tr_input_kde_set_idle_inhibit(tr_input_kde_t *in, bool active) {
    if (!in) return;
    pthread_mutex_lock(&in->lock);
    if (in->idle_inh) {
        tr_dbus_idle_inhibit_set(in->idle_inh, active);
    }
    pthread_mutex_unlock(&in->lock);
}
