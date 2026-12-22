#pragma once

#include <stdbool.h>

/**
 * Should a release be offered to a panel running `current`? Releases are tagged vMAJOR.MINOR.PATCH.
 * A tagged panel is only offered a higher tag. A development build ("v1.2.0-3-gabc", "-dirty", or
 * a bare commit) is offered a release at or above the tag it grew from.
 */
bool ota_version_is_newer(const char *release, const char *current);
