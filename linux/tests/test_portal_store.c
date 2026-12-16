#include "portal/tr_portal_store.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

int main(void) {
    char tmpl[] = "/tmp/tr-portal-store-test-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL);

    char path[512];
    snprintf(path, sizeof(path), "%s/portal.json", dir);
    CHECK(setenv("TAILREMOTE_PORTAL_PATH", path, 1) == 0);
    unsetenv("TAILREMOTE_PORTAL_APP_ID");

    /* Initially absent */
    tr_portal_store_t st;
    CHECK(!tr_portal_store_load(&st));
    CHECK(st.restore_token[0] == '\0');
    CHECK(strcmp(st.app_id, TR_PORTAL_DEFAULT_APP_ID) == 0);

    /* Save physical + virtual tokens + geometry */
    snprintf(st.restore_token, sizeof(st.restore_token), "tok-abc-123");
    snprintf(st.virtual_restore_token, sizeof(st.virtual_restore_token), "vtok-xyz-789");
    st.has_geometry = true;
    st.pos_x = 0;
    st.pos_y = 0;
    st.logical_w = 2743;
    st.logical_h = 1543;
    CHECK(tr_portal_store_save(&st));

    struct stat sb;
    CHECK(stat(path, &sb) == 0);
    CHECK((sb.st_mode & 0777) == 0600);

    /* Reload */
    tr_portal_store_t loaded;
    CHECK(tr_portal_store_load(&loaded));
    CHECK(strcmp(loaded.restore_token, "tok-abc-123") == 0);
    CHECK(strcmp(loaded.virtual_restore_token, "vtok-xyz-789") == 0);
    CHECK(loaded.has_geometry);
    CHECK(loaded.logical_w == 2743 && loaded.logical_h == 1543);

    /* Switching app_id invalidates both tokens from older app_id */
    CHECK(setenv("TAILREMOTE_PORTAL_APP_ID", "org.tailremote.Other", 1) == 0);
    CHECK(tr_portal_store_load(&loaded));
    CHECK(loaded.restore_token[0] == '\0');
    CHECK(loaded.virtual_restore_token[0] == '\0');

    /* Restore default app_id: clearing physical token preserves virtual token */
    unsetenv("TAILREMOTE_PORTAL_APP_ID");
    CHECK(tr_portal_store_clear_token());
    CHECK(tr_portal_store_load(&loaded));
    CHECK(loaded.restore_token[0] == '\0');
    CHECK(strcmp(loaded.virtual_restore_token, "vtok-xyz-789") == 0);

    /* Clearing virtual token leaves physical token untouched */
    snprintf(loaded.restore_token, sizeof(loaded.restore_token), "tok-new-456");
    CHECK(tr_portal_store_save(&loaded));
    CHECK(tr_portal_store_clear_virtual_token());
    CHECK(tr_portal_store_load(&loaded));
    CHECK(strcmp(loaded.restore_token, "tok-new-456") == 0);
    CHECK(loaded.virtual_restore_token[0] == '\0');

    unlink(path);
    char lock_path[520];
    snprintf(lock_path, sizeof(lock_path), "%s.lock", path);
    unlink(lock_path);
    rmdir(dir);

    printf("test_portal_store: OK\n");
    return 0;
}
