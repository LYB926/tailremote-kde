#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Linux evdev mouse button codes (<linux/input-event-codes.h>) */
enum {
    TR_EVDEV_BTN_LEFT   = 0x110,
    TR_EVDEV_BTN_RIGHT  = 0x111,
    TR_EVDEV_BTN_MIDDLE = 0x112,
    TR_EVDEV_BTN_SIDE   = 0x113,
    TR_EVDEV_BTN_EXTRA  = 0x114,
};

/* Translate W3C DOM KeyboardEvent.code (e.g., "KeyA", "Enter") to Linux evdev keycode. */
uint32_t tr_dom_code_to_evdev(const char *code);

/* Translate DOM MouseEvent.button (0..4) to Linux evdev BTN_* code. */
uint32_t tr_dom_button_to_evdev(uint32_t button_index);

/* Translate printable US-layout ASCII (plus \n, \r, \t) to DOM code + Shift flag. */
bool tr_ascii_to_dom_code(char ch, const char **code_out, bool *shift_out);

#ifdef __cplusplus
}
#endif
