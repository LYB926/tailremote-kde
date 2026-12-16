#include "tr_desktop_backend.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    /* Explicit overrides */
    assert(tr_desktop_backend_resolve("portal", "Hyprland", "sig123", true) == TR_BACKEND_PORTAL);
    assert(tr_desktop_backend_resolve("kde", "Hyprland", "sig123", true) == TR_BACKEND_PORTAL);
    assert(tr_desktop_backend_resolve("portal", "KDE", NULL, false) == TR_BACKEND_HYPRLAND);
    assert(tr_desktop_backend_resolve("hyprland", "KDE", NULL, true) == TR_BACKEND_HYPRLAND);
    assert(tr_desktop_backend_resolve("wlroots", "KDE", NULL, true) == TR_BACKEND_HYPRLAND);

    /* Auto-detection */
    assert(tr_desktop_backend_resolve(NULL, "KDE", NULL, true) == TR_BACKEND_PORTAL);
    assert(tr_desktop_backend_resolve("auto", "GNOME", NULL, true) == TR_BACKEND_PORTAL);
    assert(tr_desktop_backend_resolve(NULL, "Hyprland", NULL, true) == TR_BACKEND_HYPRLAND);
    assert(tr_desktop_backend_resolve(NULL, "KDE", "abc_123", true) == TR_BACKEND_HYPRLAND);
    assert(tr_desktop_backend_resolve(NULL, "KDE", NULL, false) == TR_BACKEND_HYPRLAND);

    assert(strcmp(tr_desktop_backend_name(TR_BACKEND_PORTAL), "portal") == 0);
    assert(strcmp(tr_desktop_backend_name(TR_BACKEND_HYPRLAND), "hyprland") == 0);

    printf("test_desktop_backend: OK\n");
    return 0;
}
