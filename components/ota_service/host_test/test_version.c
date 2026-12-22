/* Host test for the "should this release be offered" rule. */
#include <assert.h>
#include <stdio.h>

#include "ota_version.h"

int main(void)
{
    assert(ota_version_is_newer("v1.2.0", "v1.1.9"));
    assert(ota_version_is_newer("v1.10.0", "v1.9.0"));
    assert(!ota_version_is_newer("v1.2.0", "v1.2.0"));
    assert(!ota_version_is_newer("v1.1.0", "v1.2.0"));
    assert(ota_version_is_newer("v1.2.0", "v1.2.0-3-gabc123"));
    assert(ota_version_is_newer("v1.2.0", "v1.2.0-dirty"));
    assert(!ota_version_is_newer("v1.1.0", "v1.2.0-3-gabc123"));
    assert(ota_version_is_newer("v0.1.0", "38b55e7-dirty"));
    assert(!ota_version_is_newer("nightly", "v0.1.0"));
    assert(!ota_version_is_newer("v2.0.0-rc1", "v1.0.0"));
    puts("ota version tests passed");
    return 0;
}
