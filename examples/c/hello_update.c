/* SPDX-License-Identifier: MIT
 *
 * hello_update: a plain C application that updates itself through the
 * Distributor C ABI. Used as the native end-to-end test application.
 *
 *   hello_update                 start, record a line in the user data file,
 *                                mark the running version healthy
 *   hello_update --update        check, download, verify, apply and restart
 *   hello_update --info          print installation info
 *
 * Built in several versions by examples/CMakeLists.txt (HELLO_VERSION). The
 * HELLO_BROKEN variant exits with an error before marking itself healthy, to
 * exercise automatic rollback.
 */
#include <distributor/distributor.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef HELLO_VERSION
#define HELLO_VERSION "0.0.0"
#endif

static void on_log(void* user, int32_t level, const char* message) {
    (void)user;
    fprintf(stderr, "[distributor:%d] %s\n", (int)level, message);
}

static void on_progress(void* user, uint64_t done, uint64_t total) {
    int* last = (int*)user;
    int pct = total ? (int)(done * 100 / total) : 0;
    if (pct / 25 != *last / 25) {
        printf("download %d%%\n", pct);
        fflush(stdout);
        *last = pct;
    }
}

static int fail(const char* what, distributor_status st) {
    char message[1024];
    distributor_last_error(message, sizeof message);
    fprintf(stderr, "hello_update %s: %s failed: %s (%s)\n", HELLO_VERSION, what, distributor_status_name(st), message);
    return 1;
}

static void record(const char* event) {
    const char* dir = getenv("HELLO_DATA_DIR");
    if (dir == NULL || dir[0] == '\0') return;
    char path[4096];
    snprintf(path, sizeof path, "%s/history.txt", dir);
    FILE* f = fopen(path, "a");
    if (f != NULL) {
        fprintf(f, "%s %s\n", HELLO_VERSION, event);
        fclose(f);
    }
}

int main(int argc, char** argv) {
    int do_update = 0, do_info = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--update") == 0) do_update = 1;
        if (strcmp(argv[i], "--info") == 0) do_info = 1;
    }
    printf("hello_update %s (ABI %u, library %s)\n", HELLO_VERSION, distributor_abi_version(),
           distributor_version_string());

    distributor_context_options options;
    distributor_context_options_init(&options);
    options.log_callback = on_log;
    options.log_level = DISTRIBUTOR_LOG_INFO;
    distributor_context* ctx = NULL;
    distributor_status st = distributor_context_create(&options, &ctx);
    if (st != DISTRIBUTOR_OK) return fail("context_create", st);

#ifdef HELLO_BROKEN
    record("broken-start");
    fprintf(stderr, "hello_update %s: simulated startup failure\n", HELLO_VERSION);
    distributor_context_destroy(ctx);
    return 3;
#endif

    record("start");
    int32_t changed = 0;
    st = distributor_mark_healthy(ctx, &changed);
    if (st != DISTRIBUTOR_OK) return fail("mark_healthy", st);
    if (changed) printf("marked %s healthy\n", HELLO_VERSION);

    if (do_info) {
        distributor_install_info info;
        distributor_install_info_init(&info);
        st = distributor_get_install_info(ctx, &info);
        if (st != DISTRIBUTOR_OK) return fail("get_install_info", st);
        printf("app=%s version=%s channel=%s root=%s trial=%d lkg=%s\n", info.app_id, info.version, info.channel,
               info.install_root, info.in_trial, info.last_known_good);
        distributor_install_info_free(&info);
    }

    if (do_update) {
        distributor_update_info update;
        distributor_update_info_init(&update);
        st = distributor_check(ctx, &update);
        if (st != DISTRIBUTOR_OK) return fail("check", st);
        if (!update.available) {
            printf("up to date\n");
        } else {
            printf("update available: %s (%llu bytes)%s\n", update.version, (unsigned long long)update.download_size,
                   update.mandatory ? " [mandatory]" : "");
            int last = -1;
            st = distributor_download(ctx, on_progress, &last);
            if (st != DISTRIBUTOR_OK) return fail("download", st);
            record("downloaded");
            distributor_apply_options apply;
            distributor_apply_options_init(&apply);
            apply.restart = 1;
            st = distributor_apply(ctx, &apply);
            if (st != DISTRIBUTOR_OK) return fail("apply", st);
            printf("applying %s and restarting\n", update.version);
            record("apply-requested");
        }
        distributor_update_info_free(&update);
    }
    distributor_context_destroy(ctx);
    return 0;
}
