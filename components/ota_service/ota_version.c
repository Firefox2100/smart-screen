#include "ota_version.h"

#include <stdio.h>
#include <string.h>

/* Parse "v1.2.3" or "1.2.3"; *exact is false when something follows the numbers. */
static bool parse(const char *text, unsigned parts[3], bool *exact)
{
    if (*text == 'v') text++;
    int used = 0;
    if (sscanf(text, "%u.%u.%u%n", &parts[0], &parts[1], &parts[2], &used) != 3) return false;
    *exact = text[used] == '\0';
    return true;
}

bool ota_version_is_newer(const char *release, const char *current)
{
    unsigned offered[3], running[3];
    bool offered_exact, running_exact;
    if (!parse(release, offered, &offered_exact) || !offered_exact) return false; /* releases only */
    if (!parse(current, running, &running_exact)) return true;
    for (unsigned i = 0; i < 3; ++i) {
        if (offered[i] != running[i]) return offered[i] > running[i];
    }
    return !running_exact;
}
