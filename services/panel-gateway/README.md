# Panel gateway

The firmware stays at the repository root. This Python service subscribes to
configured Home Assistant sensors and lights over one authenticated WebSocket
and publishes their state to the existing Mosquitto broker.

Use Python 3.12 for development. The project declares Python 3.12 or newer.
From this directory, set the following environment variables in your shell or in
a private dotenv file outside the repository:

| Variable | Value |
| --- | --- |
| `HA_URL` | Base URL of your Home Assistant instance |
| `HA_TOKEN` | Home Assistant long-lived access token |
| `HA_TEMPERATURE_ENTITY` | TP357 temperature entity ID |
| `HA_HUMIDITY_ENTITY` | TP357 humidity entity ID |
| `HA_CAMERA_FRONT_DOOR_ENTITY` | Optional Home Assistant camera entity ID for the Tapo C425 (for example `camera.front_door`) |
| `HA_CAMERA_FRONT_DOOR_PRIVACY_ENTITY` | Optional Home Assistant switch entity for camera privacy mode |
| `HA_CAMERA_FRONT_DOOR_BATTERY_ENTITY` | Optional battery percentage sensor entity |
| `HA_CAMERA_FRONT_DOOR_RSSI_ENTITY` | Optional Wi-Fi signal sensor entity in dBm |
| `HA_CAMERA_FRONT_DOOR_IP` | Optional camera IPv4 address; keep site-specific values in a private dotenv file |
| `HA_ENERGY_ELECTRICITY_ENTITY`, `HA_ENERGY_GAS_ENTITY` | Optional cumulative kWh meter sensors (E.ON Next integration); daily use comes from their long-term statistics |
| `HA_ENERGY_{ELECTRICITY,GAS}_RATE_ENTITY`, `..._STANDING_ENTITY`, `HA_ENERGY_TARIFF_ENTITY` | Optional unit-rate (GBP/kWh), standing-charge (GBP/day) and tariff-name sensors |
| `HA_WEATHER_ENTITY` | Optional `weather.*` entity; its current state plus hourly and daily forecasts become `panel/v1/state/weather` |
| `HA_TODO_ENTITIES` | Optional comma-separated `todo.*` entities (up to three lists) |
| `FLASHFORGE_HOST`, `FLASHFORGE_SERIAL`, `FLASHFORGE_CHECK_CODE` | Optional, all three together: a FlashForge Adventurer 5M / 5M Pro's address, serial number and 8-character check code (the Device ID beside its LAN-only switch). See *Printer* below |
| `HA_ROUTER_CPU_ENTITY` | Optional ASUSWRT CPU usage sensor |
| `HA_ROUTER_MEMORY_ENTITY` | Optional ASUSWRT memory usage sensor |
| `HA_ROUTER_DOWNLOAD_SPEED_ENTITY` | Optional ASUSWRT download speed sensor |
| `HA_ROUTER_UPLOAD_SPEED_ENTITY` | Optional ASUSWRT upload speed sensor |
| `HA_ROUTER_UPTIME_ENTITY` | Optional ASUSWRT uptime sensor in seconds |
| `HA_ROUTER_CPU_TEMPERATURE_ENTITY` | Optional ASUSWRT CPU temperature sensor |
| `HA_ROUTER_CONNECTED_DEVICES_ENTITY` | Optional ASUSWRT connected-device count |
| `HA_ROUTER_LAST_BOOT_ENTITY` | Optional ASUSWRT last-boot sensor |
| `MQTT_HOST` | Mosquitto hostname or IP |
| `MQTT_PORT` | TCP port, defaults to 1883 (8883 with `MQTT_CA_FILE`) |
| `MQTT_CA_FILE` | Optional path to the broker's private authority; enables TLS |
| `MQTT_GATEWAY_USERNAME` | Gateway user from the Portainer stack |
| `MQTT_GATEWAY_PASSWORD` | Gateway password from the Portainer stack |
| `GRAFANA_QUERY_URL` | Grafana Cloud Prometheus base URL ending in `/api/prom` |
| `GRAFANA_INSTANCE_ID` | Grafana Cloud Prometheus username/instance ID |
| `GRAFANA_GATEWAY_TOKEN` | Grafana Cloud access policy token with Prometheus query access |
| `GRAFANA_HOME_SERVER_INSTANCE` | `instance` label value for the home Ubuntu node exporter |
| `GRAFANA_AI_PC_INSTANCE` | `instance` label value for the remote Ubuntu node exporter |
| `GRAFANA_AI_GPU_HOSTNAME` | Hostname label value for the AI PC NVIDIA DCGM exporter |
| `GRAFANA_POLL_SECONDS` | Optional poll interval, clamped to 15–300 seconds (default 30) |

Find the entity IDs in Home Assistant under Developer Tools → States. Create the
token in the Home Assistant user profile and keep it private. The token
inherits its user's entity and action permissions. The gateway scopes its
subscription and light commands to the configured entities.
Use the existing plaintext MQTT listener only on a trusted network.
Grafana credentials belong in the private dotenv file and are used only for
read-only Prometheus queries. The gateway queries the two configured node
exporter instances and the configured AI PC NVIDIA DCGM exporter.

```bash
uv sync --locked
uv run --locked --env-file /path/to/private.env python gateway.py
```

Omit `--env-file /path/to/private.env` if the variables are already exported.

## Docker

The `Dockerfile` builds a small image (Python 3.12, locked dependencies, runs as a
non-root user) with no site-specific settings; configuration is the variables above.

Releases publish it to `ghcr.io/firefox2100/smart-screen-gateway` (tags `X.Y.Z`, `X.Y`,
`latest`), so you can skip building:

```bash
docker run -d --name panel-gateway --restart unless-stopped --network host \
    --env-file /path/to/private.env ghcr.io/firefox2100/smart-screen-gateway:latest
```

To build it yourself: `docker build -t panel-gateway services/panel-gateway`.

`--env-file` takes `NAME=value` lines without quotes. Use `--network host` when the
broker or Home Assistant are only reachable on the host's networks. With
`MQTT_CA_FILE`, mount the authority read-only and point the variable at the mounted
path (`-v /path/broker_ca.pem:/certs/broker_ca.pem:ro`). Run only one gateway per broker.
Run one instance per broker with the current client ID and topic layout.

For a hardware smoke test, leave the gateway running on the development
machine. On the panel, open **Settings → MQTT server → Configure**. Enter a
broker URI reachable from the panel's Wi-Fi (typically
`mqtt://BROKER_LAN_ADDRESS:1883`) and its panel account credentials. Return to
the home screen to see the bedroom temperature, humidity, and gateway status.
The panel saves broker settings in internal NVS and loads them at boot.
The clock synchronizes via SNTP for timestamp-based freshness checks.
Until the clock synchronizes, only live MQTT deliveries can establish
freshness. The panel uses their local arrival time and expires them after
60 seconds. Cached retained readings remain stale until a live update or
clock synchronization.

To provision the panel over its **USB TO UART** port, close any serial monitor and
run from the repository root:

```bash
PANEL_BROKER_URI=mqtt://BROKER_LAN_ADDRESS:1883 uv run tools/panel.py provision
```

It takes `MQTT_PANEL_USERNAME` and `MQTT_PANEL_PASSWORD` from the environment or
asks for them, and never prints them.

## MQTT contract

Set optional `HA_BEDROOM_LIGHT_ENTITY` and `HA_LIVING_ROOM_LIGHT_ENTITY` to
the Home Assistant light entity IDs to enable the two panel light tiles.
Only these configured entities can receive light commands.

Set `HA_CAMERA_FRONT_DOOR_ENTITY` to the C425 entity ID to enable the camera
page capture button. The gateway calls Home Assistant's camera proxy only
when the panel requests a snapshot, then normalizes the still to a 640×360
JPEG capped at 512 KiB. It sends the image as non-retained MQTT binary data; the
panel streams it directly to `/sdcard/cameras/snapshots/front-door/` and
decodes it only when the image is shown. Keep the C425 awake during capture;
its battery sleep behavior can make a request time out.

Set the optional privacy, battery, RSSI, and IP variables to show those camera
details. Privacy commands use Home Assistant's switch service and are confirmed
only after the reported switch state matches. The panel disables capture while
privacy is on or its state is unavailable, and the gateway publishes the
reported state on retained `panel/v1/state/camera/front-door` JSON.

Set `HA_HEATING_ENTITY` to the Hive climate entity ID to enable bedroom
heating. This panel layout expects a Home Assistant installation configured
in Celsius. Targets can be adjusted in 0.5 °C steps within the limits
reported by Home Assistant in Heat or Auto mode. The action sets only the
temperature. The panel displays the reported mode and heating activity.

- `panel/v1/state/heating` carries retained reported values. Current and
  target temperatures and bounds are integer tenths of a degree Celsius.
- `panel/v1/command/heating` carries a non-retained target request.
- `panel/v1/response/heating` carries confirmation after Home Assistant
  accepts the action and reports the matching target.

- `panel/v1/state/lights` carries retained reported power, brightness,
  hue/saturation, and for lights with a colour temperature `mode` (`white` or
  `color`), `kelvin` and the light's range `kmin`/`kmax`, for the configured slots. In `white` mode
  hue and saturation are only what Home Assistant derives from the temperature.
- `panel/v1/command/light` carries non-retained power and optional brightness
  and either `hue`+`saturation` or `kelvin` (1000-12000, a warm-to-cool white) requests. Commands expire in the gateway queue after 10 seconds.
- `panel/v1/response/light` carries the matching non-retained command result.
  Confirmation requires matching reported state and either an accepted Home
  Assistant action or a readback transition from the pre-command state. State
  updates are published before confirmation. Changes from other clients arrive
  on the same subscription.

Subscribe with the existing panel account to:

- `panel/v1/state/climate/room` for retained QoS 1 JSON with `temperature` and
  `humidity`. Each reading has a status of `fresh`, `stale`, or `unavailable`.
  Fresh readings include a numeric `value`, `unit`, and UTC `observed_at`
  timestamp recording when the gateway published its current subscription state.
  This timestamp does not indicate when the Bluetooth sensor last advertised.
  A lost subscription preserves the previous value and timestamp if available.
  A missing or explicitly unavailable entity clears the value.
- `panel/v1/availability/gateway` for retained QoS 1 `online` or `offline`.
  The gateway publishes offline when the Home Assistant connection drops or
  the gateway shuts down. A broker Last Will covers unexpected MQTT disconnects.

The gateway publishes immediately on subscription updates and republishes
cached state every 15 seconds while the subscription is healthy. It rebuilds
the cache from a new initial snapshot after reconnecting and fails in-flight
commands on disconnect. The panel treats retained readings as stale when the
gateway is offline, MQTT is disconnected, or their timestamps are older than
60 seconds.


Adding a camera (for example an ONVIF one): the gateway keeps a registry of camera sources
(`cameras.py`). A source is a class with one method, `fetch_jpeg()`, which returns a JPEG (any size up
to 4 MiB; the gateway normalizes it to 640x360, at most 512 KiB) or raises `OSError`/`ValueError`.
`HomeAssistantCamera` reads a `camera.*` entity; `printer.PrinterCamera` reads the printer's MJPEG
stream (the address always comes from `FLASHFORGE_HOST`, only the port from the printer's answer).
To add one: write the source (an ONVIF one would ask `GetSnapshotUri` once and fetch that URL),
register it in `gateway.py` under a camera id (`[a-z0-9_-]`, at most 32 characters), publish
`panel/v1/state/camera/<id>` with `online` while it is reachable, then on the panel add the id to
`panel_camera_id_t` and `camera_names` (`panel_mqtt`) and a row in the slot table in `page_cameras.c`
(the Cameras page has two empty slots). Stills are saved per camera under `/sdcard/cameras/snapshots/<id>/`.
Every capture sends two images: a 320x180 grid thumbnail first (camera id `<id>-thumb`, saved under
`/sdcard/cameras/snapshots/<id>-thumb/`), then the full 640x360 still. The panel's 512 KB image cache holds
one full still or about four thumbnails, so the Cameras page shows every camera's thumbnail and the detail
view shows one full still. A camera id is at most 26 characters to leave room for `-thumb`.

Camera snapshot topics:

- `panel/v1/state/camera/front-door` carries retained JSON for privacy state,
  battery percentage, RSSI in dBm, and the configured IPv4 address.
- `panel/v1/command/camera/privacy` requests a privacy switch change;
  `panel/v1/response/camera/privacy` confirms the reported state or reports a
  failure.
- `panel/v1/command/camera/snapshot` requests one still from a named camera (`front-door`, `printer`).
- `panel/v1/state/camera/<id>` is retained. The front door's carries the privacy and device state above;
  every other camera publishes `{"online": bool, "observed_at": ...}`, and the panel only offers a
  capture while it is `online` (the printer camera is online while the printer is on).
- `panel/v1/response/camera` reports queued capture errors and progress.
- `panel/v1/state/camera/snapshot/<camera>/<request-id>/<UTC-time>` carries a
  non-retained binary JPEG. The panel validates size and JPEG markers before
  atomically saving it to the SD card.

The panel does not poll or request a live stream. The current capture control is
manual; event or schedule triggers can be added later at the gateway without
changing the camera storage format.

Energy and to-do topics:

- `panel/v1/state/energy` (retained) carries electricity and gas: per-day kWh for the last 14
  days (oldest first, `null` where unknown), an estimated daily cost in GBP (use x today's rate
  plus the standing charge, so exact only for flat tariffs), rate and standing charge in pence,
  and the tariff name. It is built every five minutes from Home Assistant's long-term daily
  statistics, so the gateway stores nothing and history starts the day the sensors were added.
- `panel/v1/state/weather` (retained, about 750 bytes, every ten minutes) carries `now` (condition `c`, temperature
  `t`, `feels`, humidity `hum`, wind and gust km/h, `uv`), `hours` (24 consecutive hours as parallel arrays: `h` the
  local hour of the first, temperatures `t`, rain chance `p` percent, and `c` one condition character per hour, see
  `HOUR_CODES`) and up to 7 `days` (`d` weekday, `hi`, `lo`, `p`, `c`). Temperatures are Celsius, converted from the
  entity's units; conditions are Home Assistant's, anything else becomes `unknown`; missing values are omitted or
  `null`. The panel drops any message of 1 KB or more, so the gateway trims days before exceeding 1000 bytes. It
  asks the entity's `weather.get_forecasts` service, so any integration with forecasts works, and the panel needs
  no time zone because hours and weekdays are already local.
- `panel/v1/state/todo/<slot>` (retained, slot 0-2) carries one list: name, open count and up to
  14 items of at most 32 characters, open items first. `panel/v1/command/todo` completes, reopens
  (`{"id","slot","text","done"}`) or adds (`{"id","slot","add"}`) an item; the gateway matches
  `text` against the list it last published, calls the Home Assistant `todo` service, then
  republishes the list and answers on `panel/v1/response/todo`. Lists are polled every 20 seconds.
- `panel/v1/state/alerts` (retained) carries the active alerts, at most 8, most severe first:
  `{"alerts":[{"id":"ups-battery","sev":"crit","t":"UPS on battery, 62%","at":1766740000}]}`
  (`sev` is `crit`, `warn` or `info`; `t` is at most 40 characters; `at` is when the condition
  became an alert, Unix seconds). `alerts.py` watches the state the gateway publishes and raises:
  a device offline for 2 minutes (critical), a device with no recent data for 5 minutes or with a
  `bad` level for 5 minutes, the UPS on battery (critical, at once), the front door camera battery
  under 20% (critical under 10%), heating not responding for 5 minutes, and Home Assistant not
  responding for 2 minutes. A rule is a small function in `alerts.py` that returns conditions, so a
  new alert is one rule plus a test. `panel/v1/command/alerts` with `{"id","dismiss":"<alert id>"}`
  or `"all"` hides an alert until its condition clears and returns, and the gateway answers on
  `panel/v1/response/alerts`. Alert state is in memory, so after a gateway restart conditions that
  still hold are raised again and earlier dismissals are forgotten; the first list is published a
  minute after start so that a restart does not blank what the panel shows.

Printer (`printer.py`): a FlashForge Adventurer 5M / 5M Pro is read, never controlled, through its local
HTTP API (`POST :8898/detail` with the serial number and check code). Keep it in LAN-only mode (firmware
3.1.3 to 5.1.4 refuses the API otherwise). The gateway host must be able to reach the printer on TCP
8898 (the API) and 8080 (the camera stream); allow exactly those two ports if a firewall sits between them. The serial number is not shown on the printer: the printer
reports it over UDP discovery (send any datagram to its port 48899; the serial is 128 bytes at offset
`0x92` of the 280-byte reply). It publishes the `printer` device summary below: headline
(`Ready`, `Heating up`, `Printing 42% - 1h 13m left`, `Paused at 10%`, `Finished`, `Error <code>`), a PRINT
progress gauge, NOZZLE and BED as percent of their targets while heating, and facts for file, layer,
time left, temperatures and fan. The printer is usually switched off, so an unreachable printer is
published as `level: idle` ("Switched off"): grey on the panel and never an alert. It is polled every 5 s
while active, 15 s while ready and 30 s while off. A finished print raises an info alert until the printer
is used or switched off; an error is critical.

Device topics (hosts, NAS, UPS, firewall, Pi-hole, router, printer):

- Every monitored device publishes one retained QoS 1 JSON summary to
  `panel/v1/state/devices/<id>`, where `<id>` is `home-server`, `ai-pc`, `nas`,
  `ups`, `asa`, `pihole`, or `router`. The shape is defined in `devices.py` and
  is the same for all of them:
  `status` (`online`/`stale`/`offline`), `observed_at` (UTC), optional `level`
  (`warn`/`bad`, the gateway's judgement, e.g. WAN down or UPS on battery),
  optional `headline` (status line, at most 40 characters), up to three
  `gauges` (`label`, 0-100 `value` or `null`, optional `kind` `level` for
  low-is-bad values such as batteries, optional `warn`/`bad` thresholds), and up
  to eight `facts` (`[label, text]` pairs, most useful first). The gateway words
  the facts, so adding a device or metric needs no firmware parsing code.
- Each device also publishes a retained `panel/v1/state/devices/<id>/history`: up to three
  series (matched to gauges by label) of 48 whole-percent points at 5-minute steps, oldest
  first, `-1` where there is no sample. Grafana-backed devices use `query_range` once per
  five minutes; the router, which has no Grafana source, is sampled by the gateway itself and
  starts empty after a gateway restart.
- Gauges turn amber at 80% and red at 90% by default (batteries: 30% and 15%);
  summaries override this where high use is normal, such as the NAS RAM cache.
- Status becomes stale when the Prometheus sample is older than 180 seconds, and
  offline when the scrape's `up` series is missing or down. The panel also treats
  a device as stale when the gateway stops publishing.
- Sources: host and AI PC node exporter plus NVIDIA DCGM, Synology SNMP (CPU, RAM,
  largest `/volumeN`), the NUT exporter (UPS state, battery, input, load), Cisco ASA
  SNMP (CPU, largest memory pool, interface states, uptime), the Raspberry Pi Alloy
  agent (collector CPU and memory only, not Pi-hole DNS data), and ASUSWRT readings
  from Home Assistant (router CPU/RAM, speeds, uptime, temperature, client count;
  map the sensor entity IDs with the optional variables above).
- The panel keeps only the latest bounded summary per device in RAM. On connect
  the gateway clears the retained per-device topics used before this contract
  (`devices/host/*`, `devices/nas/synology`, and so on).
