#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct tr_input_kde tr_input_kde_t;

tr_input_kde_t *tr_input_kde_create(const char *display_id);
void tr_input_kde_set_output(tr_input_kde_t *in, const char *display_id);
void tr_input_kde_destroy(tr_input_kde_t *in);

void tr_input_kde_mouse_move(tr_input_kde_t *in, double norm_x, double norm_y);
void tr_input_kde_mouse_button(tr_input_kde_t *in, uint32_t button_index, bool down);
void tr_input_kde_mouse_wheel(tr_input_kde_t *in, double dx, double dy);
void tr_input_kde_key(tr_input_kde_t *in, const char *dom_code, bool down, uint8_t mods);
void tr_input_kde_release_all(tr_input_kde_t *in);
void tr_input_kde_set_idle_inhibit(tr_input_kde_t *in, bool active);

#ifdef __cplusplus
}
#endif
