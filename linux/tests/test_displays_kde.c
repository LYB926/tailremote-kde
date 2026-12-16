#include "capture/tr_displays_kde.h"

#include <math.h>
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

static bool near(double a, double b) {
    return fabs(a - b) < 0.5;
}

int main(void) {
    /* Fixture modeled on real KDE Plasma 6.8.4 `kscreen-doctor -j` output:
     * 4K primary monitor at 140% scaling + disabled laptop panel + rotated secondary. */
    static const char k_json[] =
        "{"
        "  \"outputs\": ["
        "    {"
        "      \"name\": \"DP-1\","
        "      \"connected\": true,"
        "      \"enabled\": true,"
        "      \"priority\": 1,"
        "      \"rotation\": 1,"
        "      \"scale\": 1.4,"
        "      \"currentModeId\": \"1\","
        "      \"pos\": {\"x\": 0, \"y\": 0},"
        "      \"size\": {\"width\": 3840, \"height\": 2160},"
        "      \"modes\": ["
        "        {\"id\": \"1\", \"refreshRate\": 60.0, \"size\": {\"width\": 3840, \"height\": 2160}},"
        "        {\"id\": \"2\", \"refreshRate\": 30.0, \"size\": {\"width\": 3840, \"height\": 2160}}"
        "      ]"
        "    },"
        "    {"
        "      \"name\": \"eDP-1\","
        "      \"connected\": true,"
        "      \"enabled\": false,"
        "      \"priority\": 3,"
        "      \"rotation\": 1,"
        "      \"scale\": 1.25,"
        "      \"currentModeId\": \"30\","
        "      \"pos\": {\"x\": -960, \"y\": 0},"
        "      \"size\": {\"width\": 1920, \"height\": 1200},"
        "      \"modes\": []"
        "    },"
        "    {"
        "      \"name\": \"HDMI-A-1\","
        "      \"connected\": true,"
        "      \"enabled\": true,"
        "      \"priority\": 2,"
        "      \"rotation\": 8,"
        "      \"scale\": 1.0,"
        "      \"currentModeId\": \"7\","
        "      \"pos\": {\"x\": -1080, \"y\": 0},"
        "      \"size\": {\"width\": 1080, \"height\": 1920},"
        "      \"modes\": ["
        "        {\"id\": \"7\", \"refreshRate\": 59.94, \"size\": {\"width\": 1920, \"height\": 1080}}"
        "      ]"
        "    }"
        "  ]"
        "}";

    tr_display_t list[8];
    int n = tr_displays_kde_parse_json(k_json, strlen(k_json), list, 8);
    CHECK(n == 2);

    CHECK(strcmp(list[0].id, "DP-1") == 0);
    CHECK(list[0].width == 3840);
    CHECK(list[0].height == 2160);
    CHECK(list[0].refresh_hz == 60);
    CHECK(near(list[0].scale, 1.4));
    CHECK(list[0].primary == true);
    CHECK(list[0].headless == false);

    /* Rotated 90 deg: physical size swapped to 1080x1920 */
    CHECK(strcmp(list[1].id, "HDMI-A-1") == 0);
    CHECK(list[1].x == -1080);
    CHECK(list[1].width == 1080);
    CHECK(list[1].height == 1920);
    CHECK(list[1].refresh_hz == 60);
    CHECK(list[1].primary == false);

    double dx, dy, dw, dh, mx, my, mw, mh;
    CHECK(tr_displays_kde_map_geometry(list, n, "DP-1", &dx, &dy, &dw, &dh, &mx, &my, &mw, &mh));
    CHECK(near(dx, -1080.0));
    CHECK(near(dy, 0.0));
    CHECK(near(dw, 1080.0 + 3840.0 / 1.4));
    CHECK(near(dh, 1920.0));
    CHECK(near(mx, 0.0));
    CHECK(near(mw, 3840.0 / 1.4));
    CHECK(near(mh, 2160.0 / 1.4));

    CHECK(tr_displays_kde_map_geometry(list, n, "HDMI-A-1", &dx, &dy, &dw, &dh, &mx, &my, &mw, &mh));
    CHECK(near(mx, -1080.0));
    CHECK(near(mw, 1080.0));
    CHECK(near(mh, 1920.0));

    printf("test_displays_kde: OK\n");
    return 0;
}
