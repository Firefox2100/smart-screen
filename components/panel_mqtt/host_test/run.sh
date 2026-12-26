#!/usr/bin/env sh
# Build and run the panel_mqtt host tests. cJSON comes from ESP-IDF (IDF_PATH) or CJSON_DIR.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cjson=${CJSON_DIR:-${IDF_PATH:?set IDF_PATH or CJSON_DIR}/components/json/cJSON}
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
component="$here/.."
${CC:-cc} -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Werror -g -fsanitize=address,undefined \
    -D_GNU_SOURCE -include "$here/stubs/host_compat.h" \
    -I"$here/stubs" -I"$component" -I"$component/include" -I"$cjson" \
    "$here/test_panel_mqtt.c" "$component/mqtt_common.c" "$component/mqtt_router.c" \
    "$component/mqtt_home.c" "$component/mqtt_camera.c" "$component/mqtt_devices.c" \
    "$component/mqtt_energy.c" "$component/mqtt_weather.c" "$component/mqtt_todo.c" "$component/mqtt_alerts.c" "$cjson/cJSON.c" -lm -o "$out/test"
"$out/test"
