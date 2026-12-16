#include "tr_desktop_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

int main(void) {
    /* Explicit overrides */
    CHECK(tr_desktop_backend_resolve("portal", "Hyprland", "sig123", true) == TR_BACKEND_PORTAL);
    CHECK(tr_desktop_backend_resolve("kde", "Hyprland", "sig123", true) == TR_BACKEND_PORTAL);
    CHECK(tr_desktop_backend_resolve("portal", "KDE", NULL, false) == TR_BACKEND_HYPRLAND);
    CHECK(tr_desktop_backend_resolve("hyprland", "KDE", NULL, true) == TR_BACKEND_HYPRLAND);
    CHECK(tr_desktop_backend_resolve("wlroots", "KDE", NULL, true) == TR_BACKEND_HYPRLAND);

    /* Auto-detection */
    CHECK(tr_desktop_backend_resolve(NULL, "KDE", NULL, true) == TR_BACKEND_PORTAL);
    CHECK(tr_desktop_backend_resolve("auto", "GNOME", NULL, true) == TR_BACKEND_PORTAL);
    CHECK(tr_desktop_backend_resolve(NULL, "Hyprland", NULL, true) == TR_BACKEND_HYPRLAND);
    CHECK(tr_desktop_backend_resolve(NULL, "KDE", "abc_123", true) == TR_BACKEND_HYPRLAND);
    CHECK(tr_desktop_backend_resolve(NULL, "KDE", NULL, false) == TR_BACKEND_HYPRLAND);

    CHECK(strcmp(tr_desktop_backend_name(TR_BACKEND_PORTAL), "portal") == 0);
    CHECK(strcmp(tr_desktop_backend_name(TR_BACKEND_HYPRLAND), "hyprland") == 0);

    printf("test_desktop_backend: OK\n");
    return 0;
}
