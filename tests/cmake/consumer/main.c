#include <distributor/distributor.h>
#include <stdio.h>

int main(void) {
    if (distributor_abi_version() != DISTRIBUTOR_ABI_VERSION) return 1;
    if ((distributor_capabilities() & DISTRIBUTOR_CAP_DELTA) == 0) return 2;
    printf("installed c consumer ok: %s\n", distributor_version_string());
    return 0;
}
