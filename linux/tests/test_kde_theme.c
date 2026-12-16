#include "tr_kde_theme.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

int main(void) {
    char tmpl[] = "/tmp/tr-kde-theme-XXXXXX";
    int fd = mkstemp(tmpl);
    CHECK(fd >= 0);

    static const char k_breeze_light[] =
        "[Colors:Selection]\n"
        "BackgroundNormal=61,174,233\n"
        "[Colors:View]\n"
        "BackgroundNormal=255,255,255\n"
        "[Colors:Window]\n"
        "BackgroundNormal=239,240,241\n"
        "ForegroundNormal=35,38,41\n"
        "ForegroundInactive=112,125,138\n"
        "ForegroundNegative=218,68,83\n"
        "ForegroundPositive=39,174,96\n"
        "ForegroundNeutral=246,116,0\n"
        "ForegroundActive=61,174,233\n"
        "[General]\n"
        "ColorScheme=BreezeLight\n"
        "AccentColor=120,80,240\n";

    ssize_t w = write(fd, k_breeze_light, strlen(k_breeze_light));
    CHECK(w == (ssize_t)strlen(k_breeze_light));
    close(fd);

    tr_omarchy_theme_t t;
    CHECK(tr_kde_theme_parse_file(tmpl, &t));
    CHECK(t.detected);
    CHECK(strcmp(t.bg, "#eff0f1") == 0);
    CHECK(strcmp(t.fg, "#232629") == 0);
    CHECK(strcmp(t.surface, "#ffffff") == 0);
    CHECK(strcmp(t.accent, "#7850f0") == 0); /* General.AccentColor overrides Selection */
    CHECK(strcmp(t.color1, "#da4453") == 0);
    CHECK(strcmp(t.color2, "#27ae60") == 0);
    CHECK(strcmp(t.color3, "#f67400") == 0);
    CHECK(strcmp(t.color8, "#707d8a") == 0);
    CHECK(strcmp(t.theme_name, "BreezeLight") == 0);

    unlink(tmpl);
    printf("test_kde_theme: OK\n");
    return 0;
}
