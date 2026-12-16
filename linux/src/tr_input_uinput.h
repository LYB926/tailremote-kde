#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_uinput tr_uinput_t;

/* Probe whether /dev/uinput is currently openable read-write. */
bool tr_uinput_available(void);

/* Create virtual keyboard + virtual absolute pointer via /dev/uinput. Returns NULL if unavailable. */
tr_uinput_t *tr_uinput_create(const char *display_id);
void tr_uinput_set_output(tr_uinput_t *u, const char *display_id);
void tr_uinput_destroy(tr_uinput_t *u);

void tr_uinput_mouse_move(tr_uinput_t *u, double norm_x, double norm_y);
void tr_uinput_mouse_button(tr_uinput_t *u, uint32_t button_index, bool down);
void tr_uinput_mouse_wheel(tr_uinput_t *u, double dx, double dy);
void tr_uinput_key(tr_uinput_t *u, uint32_t evdev_keycode, bool down);
void tr_uinput_release_all(tr_uinput_t *u);

#ifdef __cplusplus
}
#endif
