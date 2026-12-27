# AGENTS.md

## Project purpose

Build an all-in-one monitoring and control panel for the Waveshare
ESP32-S3-Touch-LCD-7B. The panel will provide multiple touch-friendly pages for
smart-home controls, server and device monitoring, alerts, and future modules.

## Working rules

- Do not create commits, amend commits, push branches, or open pull requests
  unless the user explicitly asks. The user handles commits and pushes.
- Preserve unrelated user changes and inspect `git status` before editing.
- Prefer small, testable milestones that can be demonstrated on the board.
- Prioritize functional flows and state behavior before the cohesive visual
  styling pass; treat the current UI appearance as provisional.
- Keep credentials and site-specific endpoints out of the repository.
- Use ESP-IDF rather than Arduino as the primary framework.
- Use LVGL 9 for the interface.
- Keep Waveshare-specific pins and device initialization inside the board-support
  component; application code must not depend directly on vendor demo code.
- Keep removable-card layout and file-based feature data behind `storage_service`;
  do not format the card automatically or put file I/O on the LVGL task.
- Treat LVGL as single-threaded. Only the UI task may mutate LVGL objects; other
  tasks communicate with it through queues or the application state store.
- Do not perform blocking network, storage, or sensor operations on the UI task.
- Keep the device useful when the network or server is unavailable. Show stale,
  reconnecting, and offline states explicitly.
- Prefer typed state and bounded payloads. Avoid unbounded JSON documents,
  histories, queues, and image caches on the ESP32.
- Add concise documentation when introducing a component, configuration key,
  topic contract, or non-obvious hardware constraint.

## Hardware target

- Board: Waveshare ESP32-S3-Touch-LCD-7B, touch variant
- Module: ESP32-S3-WROOM-1-N16R8
- Display: 7-inch 1024 x 600 RGB LCD, RGB565
- Touch: GT911 capacitive touch over I2C
- Memory: 16 MB flash and 8 MB PSRAM
- Development serial port currently detected as `/dev/ttyACM0`
- USB serial identity: `1a86:55d3` (the board's serial number is not recorded here)
- Use the USB-C connector labelled `USB TO UART` for normal flashing and logs.
- Native USB and CAN share GPIO19/GPIO20 and are selected through the I/O
  expander; do not assume they can be used simultaneously.
- Onboard I2C addresses include `0x24` (CH422G) and `0x5d` (GT911); check for
  conflicts before adding external I2C devices.

Do not assume `/dev/ttyACM0` is stable across machines or reconnects. Detect the
port by USB identity where practical and allow a port override.

## Planned software boundaries

Keep components narrow and independently testable:

- `board_waveshare_7b`: LCD, touch, I/O expander, backlight, battery, SD, and
  physical bus initialization.
- `platform_services`: Wi-Fi, time, NVS settings, MQTT connection, OTA, logging,
  watchdog, and power management.
- `app_state`: typed current state and event/message boundaries between services
  and the UI.
- `ui_core`: LVGL lifecycle, navigation, theme, shared widgets, dialogs, and
  notifications.
- `pages`: page implementations that render state and emit user intents.
- `integration_*`: MQTT-backed and future local integrations. Integrations may
  update application state but must not manipulate LVGL directly.

The MQTT transport must accept `mqtt://`, `mqtts://`, `ws://`, and `wss://`
broker URIs through one application-facing client. Prefer `mqtts://` or
`wss://` outside isolated development environments. Normally run one broker
connection at a time.

## Configuration and persistence

Use ESP-IDF NVS in internal flash for small persistent settings; a microSD card
is not required. Expected persisted values include:

- Wi-Fi provisioning data
- broker URI and non-secret connection preferences
- credentials or references to protected credentials
- brightness and display timeout
- theme, locale, and selected home page
- device name and onboarding-complete state

Wrap NVS behind a settings repository with a versioned schema, validation,
defaults, migration hooks, and a factory-reset operation. Debounce brightness
and other slider writes so flash is not rewritten for every touch event. Never
store rapidly changing telemetry in NVS.

Use a custom partition table with NVS and two OTA application slots. Consider
NVS encryption, signed OTA, secure boot, and flash encryption before treating
the device as production-ready.

## Build and verification

Use ESP-IDF 5.5.4 from `$HOME/.espressif/v5.5.4/esp-idf`. Activate it in
each new shell before running `idf.py`:

```bash
source "$HOME/.espressif/v5.5.4/esp-idf/export.sh"
```

1. Build with `idf.py build`.
2. Flash and monitor with `idf.py -p /dev/ttyACM0 flash monitor`.
3. Build with warnings treated seriously and inspect flash, internal RAM, and
   PSRAM usage after material changes.
4. Test both simulator/host-testable logic and the real display when relevant.

Typical commands will be documented once the environment is installed. Do not
invent commands or report hardware verification without checking their exit
status and observing the board or serial output.

## Current status

As of 2026-12-21:

- Initial ESP-IDF firmware scaffold, board component, NVS settings store, and
  offline home/settings UI are implemented, built, and flashed.
- The board enumerates successfully at `/dev/ttyACM0` through USB-to-UART.
- The current user belongs to `dialout`, so serial permissions are suitable.
- ESP-IDF 5.5.4 is installed and the tool environment is operational.
- `esptool` identified an ESP32-S3 revision 0.2 with 8 MB embedded PSRAM.
- The first UI includes home/settings navigation and NVS-backed brightness.
- Firmware has an MQTT broker editor and a read-only bedroom climate view.
  Provisioning through the UI or the USB-to-UART helper saves broker
  settings in internal NVS. The panel subscribes to gateway availability and
  climate state and uses SNTP for timestamp checks. Before synchronization,
  only live MQTT deliveries count as fresh, for up to 60 seconds.
- The `deploy/portainer` stack is deployed on the Ubuntu server: Home Assistant
  Container uses host networking, and Mosquitto exposes authenticated MQTT/TCP
  and MQTT/WebSocket listeners with separate least-privilege accounts for Home
  Assistant, the future gateway, and the panel.
- BlueZ is installed and running on the Ubuntu host. Home Assistant can access
  its Bluetooth adapters through the mounted system D-Bus and can discover
  nearby Bluetooth devices. The ThermoPro TP357, Tapo L530 lights, and Hive
  heating are connected in Home Assistant.
- Tapo L530 controls now update shortly after the physical light changes through
  Home Assistant WebSocket state subscriptions. The Tapo C425 is installed in
  Home Assistant using the community Tapo: Cameras Control integration. Its
  direct camera entity and control/status entities are available. A one-shot
  still image was retrieved successfully after waking the battery camera; keep
  camera access on-demand because it sleeps to conserve battery.
- Code layout: `panel_mqtt` is split into connection (`panel_mqtt.c`), shared state
  (`mqtt_common.c`), topic routing (`mqtt_router.c`) and one `mqtt_<feature>.c` per feature
  with its own route table; a new feature adds a file and a table entry. Host tests are in
  `components/panel_mqtt/host_test`. All gateway access to Home Assistant goes through
  `ha_client.py`. CI (`.github/workflows/ci.yml`) runs both test sets and a firmware build; green on GitHub 2026-12-22.
  The repository is public (history squashed to one commit on 2026-12-22).
- Security: Enterprise Wi-Fi requires a server domain and validates the certificate
  (a provisioned CA, else the public bundle); unverified on a real enterprise network.
  Older saved enterprise profiles are not used until re-entered. The broker can offer TLS
  with a private authority (`deploy/tls`, `PANEL_BROKER_CA`, `MQTT_CA_FILE`); verified
  against a local Mosquitto with a Python client, not yet deployed or tried from the panel.
  The panel's info popup says when the broker link is not encrypted.
- Host tool: `uv run tools/panel.py` builds, signs, flashes, provisions, reports status and
  reads logs over USB (`--json --no-input` for agents; secrets only from the environment or
  `--env-file`; see `--help`). Prefer it to ad-hoc serial scripts. The panel side is
  `components/provision_service` (`panel {json}` lines, `PANEL {json}` replies). CA
  certificates and the update address are provisioned into NVS, never built in.
- OTA (`components/ota_service`): signed images only (RSA-3072, no Secure Boot, no eFuses),
  rollback unless the new image gets back onto Wi-Fi and the broker within five minutes.
  Verified on the board 2026-12-21 against a local HTTPS server: wrong-key and unsigned
  images rejected, a signed update installed and confirmed, a crashing one rolled back.
  Free internal RAM falls to about 8 KB during a download. The release workflow and a
  download from GitHub verified 2026-12-26 with v0.1.0 (publish needs approval in the
  `release` environment, secret `OTA_SIGNING_KEY`, tags `v*` only). The user updated the panel to
  v0.1.2 from its own Settings update card on 2026-12-26 with no issue. The board runs builds
  signed with that key and its update address points at the repository's latest release.
- The dashboard has Bedroom and Living room light tiles. Tap requests power;
  hold opens brightness and color settings. The development gateway exports
  reported state and confirms commands against a scoped Home Assistant
  WebSocket subscription. Light actions use the same WebSocket.
  Both retained light states were verified with the panel's broker account.
  Physical touch and light actuation still need verification.
- Bedroom heating shows Hive's current temperature, target, mode, and
  activity. Target adjustments use the existing WebSocket and MQTT command
  path with readback confirmation. Live state was verified through the panel's
  broker account. Physical touch and setpoint actuation remain to be checked.
- The Python gateway under `services/panel-gateway` uses uv and Python 3.12 for
  development. Its first slice publishes read-only ThermoPro state via MQTT.
  Live Home Assistant reads, retained Mosquitto state, and graceful offline
  availability are verified. It uses a fixed MQTT client ID; run only one
  development gateway instance per broker. A `Dockerfile` builds and runs it (verified
  2026-12-26 against the live broker and Home Assistant; the panel saw it online). The tag workflow
  `gateway-image.yml` publishes it to ghcr.io. It runs in the Portainer stack (`panel-gateway`,
  host networking: from a bridge network the host firewall drops traffic to Home Assistant)
  since 2026-12-26; the panel saw it online and Home Assistant topics were published.
- Cameras belong on a dedicated page, not the main dashboard. The four-slot
  page has a Front Door C425 detail view and three unassigned slots. Capture is
  manual and on demand: the gateway requests one Home Assistant camera proxy
  still, normalizes it to a 640×360 JPEG capped at 512 KiB, and sends non-retained
  binary MQTT data. The panel streams it to SD, validates JPEG markers, and
  decodes it only when displayed. Live video and automatic camera polling are
  intentionally absent because the C425 sleeps to conserve battery.
- Removable storage support mounts FAT32 at `/sdcard` in native 1-bit SD mode
  using GPIO11 CMD, GPIO12 CLK, GPIO13 D0, and CH422G EXIO4 held high. The
  firmware creates separate `config`, `cameras/snapshots`, `albums`, and
  `cache/monitoring` folders and does not format cards automatically. A streamed
  snapshot writer caps each JPEG at 512 KiB and retains at most 16 timestamped
  JPEGs per camera. FAT long filenames use a heap-backed buffer so descriptive
  directories and timestamped names work without increasing task stack use.
  Firmware was flashed and verified on 2026-12-17: the inserted SDHC card
  mounted successfully as 3724 MB and the storage service created its folders.
  See `docs/storage-layout.md`.
- Camera snapshot capture is implemented in firmware and the gateway. The
  development environment maps the C425 through
  `HA_CAMERA_FRONT_DOOR_ENTITY`. A one-shot Home Assistant
  fetch and binary MQTT transfer was verified (24,462-byte valid JPEG). The
  board was built and flashed; serial confirmed SD mount, LVGL decoder startup,
  and UI readiness. Still verify a capture initiated on the panel through the
  actual broker path, SD save, and on-screen image render.
- The C425 detail view receives its configured IP plus Home Assistant privacy,
  battery, and RSSI state through retained MQTT. Privacy uses a switch command
  with Home Assistant state confirmation. Snapshot controls are disabled when
  privacy is on or its state is unavailable. The navigation tab uses a
  custom-drawn handheld camcorder icon. Gateway state was verified (IP, battery,
  RSSI and privacy all reported). Firmware was flashed and booted on 2026-12-17;
  physical capture and privacy toggle interactions still need verification.
- The Devices page groups Compute (Home Server, AI PC), Network (Pi-hole/RPi, ASUS
  router, Cisco ASA) and Storage & Power (Synology NAS, UPS) in three columns; tapping
  a tile opens its detail page. All seven devices share one MQTT contract,
  `panel/v1/state/devices/<id>` (see `services/panel-gateway/devices.py` and its
  README section): status, optional level and headline, up to 3 gauges and 8 facts,
  worded by the gateway. The firmware parses it once (`panel_mqtt`, `panel_device_t`,
  read with `panel_mqtt_get_device`) and `page_devices.c` renders tiles and details
  from it, so a new device is one gateway summary plus one table entry. Status colors:
  green ok, amber warn/stale, red bad/offline, grey waiting; gauges turn amber/red at
  gateway-set thresholds. Detail pages show a ring gauge plus a four-hour history line chart
  per gauge (retained `<id>/history` topics: 48 points, 5-minute steps, from Grafana
  `query_range`; the router is sampled by the gateway) and the facts list. The gateway clears the old per-device retained topics on
  connect. Grafana Cloud queries cover host/GPU, Synology SNMP, NUT, Cisco ASA and the
  Pi-hole Alloy agent; the router comes from Home Assistant. Firmware and gateway were
  rebuilt for this contract and flashed on 2026-12-18; run the new gateway (the old one
  publishes retained data to the retired topics) and review the tiles on the display.
  ASUS router metrics and Raspberry Pi host metrics still need confirming.
- Energy page: electricity and gas cards (today, yesterday, 14-day bar chart that toggles between
  kWh and estimated cost, rates). Data is Home Assistant's E.ON Next integration (cumulative
  meter sensors, rates, standing charges; no live power) turned into daily use by the gateway
  (`energy.py`, `panel/v1/state/energy`); history starts when the sensors were added. Cost
  uses today's rate for every day, so it is an estimate. The built-in fonts lack the pound sign,
  so cost is shown as "GBP".
- 3D printer: a FlashForge Adventurer 5M Pro (LAN-only mode, firmware 5.1.8) is the eighth device
  (`printer.py`, device id `printer`), read-only through its local HTTP API, shown as a tile in the
  Devices page's first column ("Compute & Print"). The device contract gained `level: idle` (switched
  off on purpose: grey, never an alert) and gauge `kind: progress` (neutral colour). Verified
  2026-12-26: authentication, `/detail` against the real printer while ready, the gateway module
  publishing it, and gateway and panel host tests. Not yet seen: a real print job, the off state on the
  printer, and the tile by eye. Device tables moved to PSRAM (internal RAM free rose to about 23 KB).
  The serial number is not on the printer; discovery over UDP reports it (gateway README). Deployed
  in gateway v0.1.2 and connected. The gateway host must be allowed to reach the printer on TCP 8898
  (API) and 8080 (camera) through any firewall between them; a stack variable reaches the container
  only if the Portainer compose file references it.
- Cameras are a registry: the gateway's `cameras.py` holds camera sources (`front-door` through Home
  Assistant, `printer` over the printer's MJPEG stream; adding an ONVIF camera is one source class,
  one panel id and one slot row, see the gateway README). The panel's `captures[]` state is per
  camera, one capture at a time, availability comes from `panel/v1/state/camera/<id>`, and the printer
  detail page has a camera button that opens that camera's view. Each capture sends a 320x180 thumbnail
  (`<id>-thumb`) then the full still, because PSRAM (671 KB free) fits one decoded full still or about
  four thumbnails in the 512 KB cache: tiles use thumbnails, the detail view the full still.
  Verified 2026-12-26 on the panel: a printer capture rendered in its detail view and Cameras tile.
  The front door's tile picture and thumbnail need the gateway image from v0.1.2 (the older gateway
  sends no thumbnail); not yet re-checked after that deploy.
- Alerts: the gateway's `alerts.py` turns the state it already publishes into at most 8 active
  alerts (`panel/v1/state/alerts`; contract and rules in the gateway README) and handles
  dismissals (`panel/v1/command/alerts`). The panel shows a bell with a count badge in every
  footer (`ui_alerts`), a 12-second banner for each new critical alert, and a list popup with
  Dismiss and Dismiss all; the lists live in PSRAM (internal RAM is about 18 KB free). Verified
  2026-12-26 with a test publisher: the panel parsed the list on the serial log; gateway rules and
  panel parsing have host tests. The bell, banner and popup are unverified by eye until the user
  confirms. Released and deployed in gateway v0.1.2.
- Weather: the gateway's `weather.py` turns a Home Assistant `weather.*` entity (Google Weather here) and its
  hourly and daily forecasts into `panel/v1/state/weather` (`HA_WEATHER_ENTITY`; contract in the gateway
  README). The panel parses it in `mqtt_weather.c`; `ui_weather.c` draws the condition icons from LVGL
  primitives and provides the Home weather card (full width under Climate and Heating), the footer badge
  (every page) and the forecast popup, all opened by tapping. The Home page's climate card is a two-ring gauge
  (temperature outside, humidity inside), the heating card a target ring around a current-temperature ring
  and tapping that card replaces the old Adjust button. The panel drops MQTT messages of 1 KB or more, so the
  hourly forecast travels as parallel arrays. Confirmed working on the panel 2026-12-26 (card, popup, badge).
- Light dialog (`ui_light.c`, opened by holding a light tile): White mode is a warm-to-cool strip
  (kelvin, range from the light), Colour mode a rainbow strip, a pale-to-vivid strip and eight common-colour
  dots; each strip is painted in the colours it would produce, a preview circle shows the result (dimmed by
  brightness) and names it ("Warm white", "Soft blue"), and the tile swatch uses the same colour logic
  (`ui_light_color`). Needs gateway 0.2.x (state `mode`/`kelvin`, command `kelvin`); with an older gateway
  it falls back to hue and saturation. Confirmed working on the panel 2026-12-27.
- Idle clock (`ui_idle.c`): after `idle_minutes` without a touch (NVS key `idle_min`, default 5, 0 = never,
  Settings card with minus/plus and a Preview button) a black screen on the top layer shows a white
  seven-segment clock drawn from bars, the date, a one-line weather summary (hidden when stale) and the most
  severe alert with a count. It dims the backlight to 30 % of the saved value, drifts a few pixels each minute
  against burn-in, its colon blinks (half a second on, half off), and any touch dismisses it without reaching
  the page beneath. Confirmed working on the panel 2026-12-26.
- Night mode (`night_on`, `night_s`, `night_e` in NVS; Settings card with a switch and From/To hours, off by
  default, 22:00 to 07:00 once on): while the idle screen would show, local hours inside the night window
  turn the backlight off instead of showing the clock (touch to wake; it is consumed, not passed on). Night
  starting or ending while idle switches between off and the clock. With the idle time at 0 neither ever
  shows; the Preview button always shows the clock. Confirmed working on the panel 2026-12-26.
- Time zone: Settings has a drop-down of 38 zones (`settings_store.c` table of POSIX TZ rules, DST included;
  NVS key `tz`, default UTC). The rule is applied to the C library, so the footer, idle clock and `%Z`
  follow it. Gateway timestamps are parsed with `panel_timegm`, which ignores the zone (host test). Pick
  your zone once after updating; the display shows UTC until then.
- To-do page: Home Assistant `todo.*` lists through the gateway (`todo.py`, state
  `panel/v1/state/todo/<slot>`, commands `panel/v1/command/todo`). Tap an item to complete or
  reopen it; "Add item" opens a keyboard. The panel only sends commands and redraws from the
  republished list. Built and flashed 2026-12-18, boot clean (31 KB internal RAM and about
  3.7 MB PSRAM free after pages are built); touch behavior and layout not yet reviewed.
- The planned integration boundary is Home Assistant for smart-home devices,
  a custom panel gateway for normalization and Grafana Cloud queries, Mosquitto
  as the application bus, and the ESP32 as a bounded state/command client.
- Wi-Fi service and onboarding UI support WPA/WPA2 Personal plus Enterprise
  TTLS/MSCHAPv2 and PEAP/MSCHAPv2. Never log Wi-Fi identities or secrets.
- Enterprise server CA/domain validation is required before production use;
  do not silently present an unvalidated EAP connection as secure.
- WPA/WPA2 Personal onboarding and connection to a test hotspot are
  physically confirmed. The settings labels, keyboard layout/actions, password
  visibility, and scan-induced false disconnect state have been corrected and
  flashed. The saved profile also reconnected and acquired an IP after reboot
  without user input.
- Serial startup verification passed: 16 MB flash, 8 MB PSRAM at 120 MHz,
  GT911 touch, NVS settings, the LVGL adapter, and the UI all initialized.
- `ui_core` is split into `ui_theme` (dark palette and LVGL theme), `ui_nav`,
  `ui_status`, `ui_template` (notched header, content area, footer with
  connectivity, center action button, and UTC clock), and `page_home`,
  `page_settings`, `page_wifi`. New pages should be built with
  `ui_template_create`. The home page body is still the provisional dashboard;
  its redesign is next. The template was built and flashed with a clean boot,
  but its appearance has not yet been reviewed on the panel.
- Navigation: the template's footer button always opens Settings (an overlay in
  `ui_nav`, slid vertically); on Settings it becomes Back and returns to the page that
  opened it (`ui_nav_back`). Moving between pages uses tonal side tabs
  (`ui_tab_config_t`, icon shows the destination): Home has a left Cameras tab and a right Devices tab (Cameras slide in from the left, Devices from the right),
  Cameras has a right Home tab; Devices has a left Home tab and a right Energy tab; Energy has Devices on the left and To-do on the right; To-do has a left Energy tab. Detail pages have a left tab back. Cards on a tabbed edge keep `UI_TAB_PAD` inside the notch. Cards run to `UI_PAGE_MARGIN` and are notched
  around the tab by a background-colored moat; card content on that side keeps
  `UI_SIDE_TAB_CONTENT_INSET`. Layout verified by build and flash only, not yet by eye.
- Gateway online/offline on the panel is debounced: online needs an `online` heartbeat
  within 45 s (the gateway sends one every 15 s), and an `offline` message only counts
  once it has lasted 20 s, so a Home Assistant WebSocket reconnect blip no longer flashes
  offline. An MQTT disconnect resets it immediately.
- Device info is the footer's bottom-left connectivity area on every page: tapping it
  opens a popup (`ui_device_info`) with Wi-Fi network, IP, signal, MAC, broker URI and
  link, gateway, firmware (git describe), build time, ESP-IDF, uptime, free memory and
  SD state. Settings no longer shows a firmware version; add new device facts there.
- Camera stills are attached to a page's image widget only while that page is the
  active screen (shortly after it paints) and detached on leaving, so slides and
  snapshots never decode a JPEG. The LVGL image cache is 512 KB
  (`CONFIG_LV_CACHE_DEF_SIZE`), enough for one 640x360 RGB565 still; with it off,
  every redraw strip re-read and re-decoded the file. This takes about 0.5 MB of the
  PSRAM budget once an image is shown.
- Page transitions slide cached snapshots (`ui_nav`): Home to Settings is
  vertical, Settings to Wi-Fi horizontal. The display uses double-buffered
  partial rendering with a 24-row internal-RAM draw strip; the default 50 rows
  does not fit in internal RAM and silently disables tear avoidance. Snapshots
  are 1.2 MB each in PSRAM (two cached, about 1.2 MB PSRAM left with Wi-Fi up), so
  new pages should not assume extra cached images. The 24 MHz pixel clock
  limits the panel to about 26 Hz; slides measure roughly 13 fps.
- Memory budget (measured 2026-12-21, Wi-Fi and broker connected): about 18 KB internal RAM free and about 1.2 MB PSRAM. The app logs a `health:` line 45 s after boot
  and every five minutes. Internal RAM is mostly the RGB bounce buffers (80 KB), Wi-Fi and the
  48 KB LVGL draw strip. To fit them, `sdkconfig.defaults` sends ordinary allocations and
  Wi-Fi/TLS buffers to PSRAM and keeps Wi-Fi code out of IRAM, and `app_main` registers the
  display before starting the network. Check the boot log for `alloc partial draw buffer`:
  that error means tear avoidance is off. Treat internal RAM as fully spoken for. Delete the
  local `sdkconfig` after changing defaults. Deferred smoothness experiments: larger bounce
  buffer, 30 MHz pixel clock (needs visual check), LVGL direct mode, content-only slides.
- Display output and touch navigation are physically confirmed.
- The I/O expander keeps its registers across an ESP32 software reset (no reset line is documented; only a
  power cycle clears it), and the SD mount's output-register write undoes an earlier brightness write, so
  `app_main` sets the saved brightness after `storage_service_init`. Verified 2026-12-26: a reset while the
  idle clock had dimmed the panel now comes up bright.
- The CH422G backlight PWM is active-low. The firmware maps the public setting
  so a larger percentage means a brighter screen; the corrected direction is
  physically confirmed.

Update this section whenever a milestone, toolchain requirement, verified
hardware fact, major decision, or active blocker changes. Keep it concise and
remove stale claims rather than accumulating a diary.

## Authoritative references

- Board documentation: <https://docs.waveshare.com/ESP32-S3-Touch-LCD-7B>
- ESP-IDF guide and examples:
  <https://docs.waveshare.com/ESP32-S3-Touch-LCD-7B/ESP-IDF>
- Hardware resources:
  <https://docs.waveshare.com/ESP32-S3-Touch-LCD-7B/Resources-And-Documents>
- ESP-MQTT documentation:
  <https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/protocols/mqtt.html>

