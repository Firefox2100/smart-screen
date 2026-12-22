# Smart Screen

An all-in-one monitoring and control panel for the Waveshare
ESP32-S3-Touch-LCD-7B. The project targets smart-home controls, server and
device monitoring, alerts, and additional modular pages on a touch-first
interface.

The firmware (ESP-IDF 5.5.4, LVGL 9) shows pages for cameras, home controls,
monitored devices, energy use and to-do lists. A Python
[gateway](services/panel-gateway/README.md) turns Home Assistant and Grafana
Cloud into compact MQTT messages; the broker and Home Assistant run from a
[Portainer stack](deploy/portainer/README.md). Contributor and coding-agent
instructions are in [AGENTS.md](AGENTS.md); milestones are in the
[development plan](docs/DEVELOPMENT_PLAN.md).

| Path | Contents |
| --- | --- |
| `components/board_waveshare_7b` | LCD, touch, backlight and SD hardware |
| `components/panel_mqtt` | Broker connection and one parser file per feature |
| `components/ui_core` | Theme, navigation, page template and pages |
| `services/panel-gateway` | Home Assistant and Grafana to MQTT |
| `tools/panel.py` | Build, sign, flash, provision and inspect over USB |
| `deploy` | Server stack and broker certificates |

## Build

```bash
source "$HOME/.espressif/v5.5.4/esp-idf/export.sh"
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Exit the serial monitor with `Ctrl-]`. The serial port may change after a
reconnect; `/dev/ttyACM0` is the currently detected port, not a permanent
configuration value.

## Tests

```bash
(cd services/panel-gateway && uv run python -m unittest)
components/panel_mqtt/host_test/run.sh   # needs IDF_PATH, set by export.sh
components/ota_service/host_test/run.sh
```

CI runs both, and a firmware build, on every push.

## Flash and provision

`tools/panel.py` does everything over the board's "USB TO UART" port. It needs only
[uv](https://docs.astral.sh/uv/); building also needs ESP-IDF 5.5.4 (`IDF_PATH`).

```bash
uv run tools/panel.py keygen     # once: certs/ota_signing_key.pem, keep a backup
uv run tools/panel.py setup      # build, sign, flash, then ask for Wi-Fi and broker details
uv run tools/panel.py status
```

Scripts and agents use `--json --no-input` and pass settings in the environment or
with `--env-file` (variable names are listed by `--help`). Secrets are never taken
from arguments or printed. To flash a published release without building:
`uv run tools/panel.py flash --release latest`.

Certificates are stored on the panel, not built into the firmware:
`PANEL_BROKER_CA` for a TLS broker ([setup](deploy/portainer/README.md#tls)),
`PANEL_EAP_CA` for enterprise Wi-Fi with a private authority, and
`PANEL_UPDATE_CA` for a self-hosted update server.

## Over-the-air updates

The panel reads `manifest.json` from the provisioned update address (by default the
latest GitHub release), shows "Update available" under Settings and installs when
tapped. It accepts only images signed with the key of the image it is running, and
returns to the previous image if a new one does not get back onto Wi-Fi and the
broker within five minutes. No eFuses are burned, so USB flashing always works.
If the signing key is lost, make a new one and flash over USB.

Publishing from GitHub Actions (`.github/workflows/release.yml`):

1. Make the repository public; the panel downloads releases without credentials.
2. Under Settings, Environments, create `release` with yourself as required
   reviewer, limit it to `v*` tags, and add the secret `OTA_SIGNING_KEY`:
   `gh secret set OTA_SIGNING_KEY --env release < certs/ota_signing_key.pem`
3. `git tag v0.1.0 && git push origin v0.1.0`, then approve the run.

The panel must already run an image signed with that key, so flash it once with
`setup` (or `flash --release`) before relying on updates.
