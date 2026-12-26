# Portainer deployment

This stack deploys Home Assistant Container and an authenticated Mosquitto
broker on the Ubuntu server, plus the panel gateway from
`ghcr.io/firefox2100/smart-screen-gateway`.

## Portainer stack variables

Create a new Portainer stack from `compose.yaml` and define all of these in the
stack's **Environment variables** section before deploying:

| Variable | Suggested value |
| --- | --- |
| `TZ` | `Europe/London` |
| `MQTT_HA_USERNAME` | `homeassistant` |
| `MQTT_HA_PASSWORD` | A unique random password |
| `MQTT_GATEWAY_USERNAME` | `panel-gateway` |
| `MQTT_GATEWAY_PASSWORD` | A different random password |
| `MQTT_PANEL_USERNAME` | `smart-screen` |
| `MQTT_PANEL_PASSWORD` | A third random password |
| `MQTT_TLS_CERT_B64`, `MQTT_TLS_KEY_B64` | Optional; enable the TLS listeners (see below) |

### Gateway variables

The `panel-gateway` service uses host networking (as Home Assistant does, so it can reach it
through the host firewall and any Tailscale address) and the broker's published port
`localhost:1883` with the gateway account above, so nothing else is needed for MQTT.

A stack variable only reaches the container if the compose file references it as `${NAME}`. If you keep
an edited copy of the compose file in Portainer's editor, copy any new variable lines from
[`compose.yaml`](compose.yaml) into it when you upgrade, or the feature stays off with no error.

Define these as stack variables too
(descriptions are in [`services/panel-gateway/README.md`](../../services/panel-gateway/README.md)):

- Required, or the stack will not deploy: `HA_URL` (the server's address, for example
  `http://SERVER_ADDRESS:8123`, never `localhost`), `HA_TOKEN`, `HA_TEMPERATURE_ENTITY`,
  `HA_HUMIDITY_ENTITY`, `GRAFANA_QUERY_URL`, `GRAFANA_INSTANCE_ID`, `GRAFANA_GATEWAY_TOKEN`,
  `GRAFANA_HOME_SERVER_INSTANCE`, `GRAFANA_AI_PC_INSTANCE`, `GRAFANA_AI_GPU_HOSTNAME`.
- Optional, each switching a feature on when set: the `HA_*_ENTITY` variables for lights,
  heating, camera, energy, to-do lists and the router, `HA_CAMERA_FRONT_DOOR_IP`,
  `HA_TODO_ENTITIES`, `HA_WEATHER_ENTITY` and `GRAFANA_POLL_SECONDS`.
- Optional, all three together: `FLASHFORGE_HOST`, `FLASHFORGE_SERIAL`, `FLASHFORGE_CHECK_CODE` for the
  printer tile. The gateway's host network reaches the printer on the LAN.
- `GATEWAY_VERSION`: image tag, `latest` by default; set `0.1.1` to pin it.

Run only one gateway per broker (it uses a fixed MQTT client ID), so stop any gateway
started by hand before deploying.

Do not put the passwords in Git. Portainer substitutes them when it deploys the
stack. The one-shot `mosquitto-init` service hashes them into Mosquitto's named
configuration volume and generates a least-privilege ACL. It runs again on a
stack redeploy. Each run builds a fresh password file beside the existing one
and replaces it only after all three accounts are generated, so a persistent
password file does not make initialization fail. Changing a Portainer password
variable rotates that account's broker password on the next init run.

## Published services

| Service | Address |
| --- | --- |
| Home Assistant | `http://SERVER_ADDRESS:8123` |
| MQTT over TCP | `mqtt://SERVER_ADDRESS:1883` |
| MQTT over WebSockets | `ws://SERVER_ADDRESS:9001` |
| MQTT over TLS | `mqtts://SERVER_ADDRESS:8883` (with certificate variables) |
| MQTT over secure WebSockets | `wss://SERVER_ADDRESS:9443` (with certificate variables) |

Home Assistant uses host networking so LAN discovery works and so it is
directly reachable through the server's Tailscale address. The plain listeners on
1883 and 9001 are authenticated but send passwords unencrypted, so keep them on a
trusted LAN or tailnet.

## TLS

1. On the machine that holds the repository, create a private authority and a
   broker certificate naming every address clients use:
   `deploy/tls/make-certs.sh IP:SERVER_LAN_ADDRESS`
2. Copy the two lines of `certs/stack.env` into the stack's environment
   variables and redeploy. The plain listeners stay on, so nothing breaks while
   clients move over.
3. Panel: provision the authority and the new address over USB. It then trusts
   only that authority for the broker.

   ```bash
   PANEL_BROKER_CA=certs/broker_ca.pem \
   PANEL_BROKER_URI=mqtts://SERVER_LAN_ADDRESS:8883 \
   uv run tools/panel.py provision
   ```
4. Gateway: set `MQTT_CA_FILE` to the `broker_ca.pem` path (port 8883 is then
   the default).
5. Once every client uses TLS, remove the 1883 and 9001 port mappings. Home
   Assistant connects on `127.0.0.1:1883`, so publish that one on loopback
   (`127.0.0.1:1883:1883`) rather than removing it.

`certs/` is gitignored. Keep `certs/broker_ca.key` private.

If UFW is enabled, allow Home Assistant from Tailscale and MQTT from the LAN
using rules scoped to the appropriate interface or source network. Do not open
ports 8123, 1883, or 9001 to the public Internet.

## First deployment

1. Deploy the stack and wait for `homeassistant` and `mosquitto` to be running.
   The `smart-screen-mosquitto-init` container should finish successfully and
   remain stopped with exit code 0.
2. On Ubuntu, install and start the host Bluetooth service if it is not already
   present:

   ```bash
   sudo apt update
   sudo apt install bluez
   sudo systemctl enable --now bluetooth.service
   ```

   Home Assistant may see the kernel adapter but repeatedly fail its scanner if
   `/run/dbus` is mounted while the host has no BlueZ service.
3. Open `http://SERVER_TAILSCALE_IP:8123` and complete Home Assistant onboarding.
4. In Home Assistant, add the MQTT integration and connect it to
   `127.0.0.1:1883` with the `MQTT_HA_*` credentials from Portainer.
5. Add the TP-Link Smart Home, Hive and Pi-hole integrations.
6. For the ThermoPro TP357, confirm that BlueZ sees a Bluetooth adapter on the
   Ubuntu host. Home Assistant receives `/run/dbus` and can then discover the
   device through its Bluetooth integration.
7. Record the entities exposed by each integration, particularly the Tapo C425,
   before defining the panel's MQTT schema.

## Persistence and backup

Home Assistant configuration and Mosquitto data use named Docker volumes:

- `smart-screen-platform_homeassistant_config`
- `smart-screen-platform_mosquitto_config`
- `smart-screen-platform_mosquitto_data`

The exact prefix can differ if Portainer overrides the Compose project name.
Include all three volumes in server backups. Removing or recreating the stack
must not include deleting its volumes unless a full reset is intended.

## Broker permissions

- Home Assistant can use `homeassistant/#` and `panel/v1/#`.
- The gateway can read and write all of `panel/v1/#`.
- The screen can read state, availability and command responses, and can write
  only commands and its own device status.

The contract is deliberately narrow and can be tightened further after the
gateway and final topic hierarchy exist.
