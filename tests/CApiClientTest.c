/* SPDX-License-Identifier: MIT
 * Pure C11 client of the public header: proves the ABI header is valid C and
 * exercises error paths that need no installation. */
#include <distributor/distributor.h>

#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            return 1;                                                  \
        }                                                              \
    } while (0)

int main(void) {
    CHECK(distributor_abi_version() == DISTRIBUTOR_ABI_VERSION);
    CHECK(strlen(distributor_version_string()) > 0);
    CHECK(strcmp(distributor_status_name(DISTRIBUTOR_E_SIGNATURE_INVALID), "signature_invalid") == 0);
    CHECK(strcmp(distributor_status_name(999), "unknown") == 0);
    CHECK((distributor_capabilities() & DISTRIBUTOR_CAP_ROLLBACK) != 0);

    distributor_context* ctx = (distributor_context*)1;
    CHECK(distributor_context_create(NULL, NULL) == DISTRIBUTOR_E_INVALID_ARGUMENT);

    distributor_context_options options;
    distributor_context_options_init(&options);
    CHECK(options.struct_size == sizeof options);
    options.install_root = "/nonexistent/distributor/root";
    CHECK(distributor_context_create(&options, &ctx) == DISTRIBUTOR_E_NOT_INSTALLED);
    CHECK(ctx == NULL);
    char message[256];
    size_t n = distributor_last_error(message, sizeof message);
    CHECK(n > 0 && strstr(message, "not installed") != NULL);
    /* Truncation is safe and reports the full length. */
    char tiny[4];
    CHECK(distributor_last_error(tiny, sizeof tiny) == n && tiny[3] == '\0');

    /* Uninitialised struct_size is rejected, not misread. */
    distributor_context_options zero;
    memset(&zero, 0, sizeof zero);
    CHECK(distributor_context_create(&zero, &ctx) == DISTRIBUTOR_E_INVALID_ARGUMENT);

    /* Extended progress APIs compile in strict C11 and validate NULL inputs. */
    distributor_progress_info pinfo;
    distributor_progress_info_init(&pinfo);
    CHECK(pinfo.struct_size == sizeof pinfo);
    CHECK(pinfo.remaining_seconds < 0.0);
    CHECK(distributor_download_ex(NULL, NULL, NULL) == DISTRIBUTOR_E_INVALID_ARGUMENT);
    CHECK(distributor_download_async_ex(NULL, NULL, NULL, NULL, NULL) == DISTRIBUTOR_E_INVALID_ARGUMENT);
    CHECK(distributor_operation_pop_progress(NULL, &pinfo) == 0);

    /* NULL handles are tolerated by destroy/free/cancel. */
    distributor_context_destroy(NULL);
    distributor_operation_cancel(NULL);
    distributor_operation_destroy(NULL);
    distributor_free(NULL);
    distributor_install_info_free(NULL);
    distributor_update_info_free(NULL);
    CHECK(distributor_check(NULL, NULL) == DISTRIBUTOR_E_INVALID_ARGUMENT);
    puts("c api client: ok");
    return 0;
}
