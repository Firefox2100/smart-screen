import ipaddress
import logging
import os
import re
import signal
from threading import Event, Thread

import paho.mqtt.client as mqtt

from alerts import AlertEngine
from cameras import CameraSnapshots, HomeAssistantCamera
from energy import run as run_energy
from devices import LEGACY_TOPICS
from ha_client import HomeAssistant
from grafana_metrics import run as run_grafana_metrics
from home_assistant import AVAILABILITY_TOPIC, HomeAssistantStream
from printer import PrinterCamera, run as run_printer
from lights import LightCommands
from todo import TodoLists
from weather import run as run_weather

LOG = logging.getLogger("panel-gateway")


def entity(value, domain):
    """Return value if it is an entity ID in the domain (or empty), else refuse to start."""
    if value and not re.fullmatch(domain + r"\.[a-z0-9_]+", value):
        raise ValueError(f"expected a {domain} entity ID")
    return value


def entities(mapping, domain):
    """The configured entries of {key: environment variable}, each validated."""
    return {key: entity(os.environ[variable], domain)
            for key, variable in mapping.items() if os.environ.get(variable)}


def publish(client, topic, payload):
    try:
        message = client.publish(topic, payload, qos=1, retain=True)
        if message.rc == mqtt.MQTT_ERR_SUCCESS:
            message.wait_for_publish(timeout=3)
            if message.is_published():
                return True
    except (ValueError, RuntimeError, OSError):
        pass
    LOG.warning("MQTT publish not confirmed for %s", topic)
    return False


def main():
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(message)s")
    try:
        ha_url, token = os.environ["HA_URL"], os.environ["HA_TOKEN"]
        username = os.environ["MQTT_GATEWAY_USERNAME"]
        password = os.environ["MQTT_GATEWAY_PASSWORD"]
        if not all((token, username, password)):
            raise ValueError("HA and MQTT credentials must be nonempty")
        sensors = {
            "temperature": (entity(os.environ["HA_TEMPERATURE_ENTITY"], "sensor"), ("°C", "°F")),
            "humidity": (entity(os.environ["HA_HUMIDITY_ENTITY"], "sensor"), ("%",)),
        }
        ha = HomeAssistant(ha_url, token)
        host = os.environ["MQTT_HOST"]
        lights = entities({"bedroom": "HA_BEDROOM_LIGHT_ENTITY",
                           "living_room": "HA_LIVING_ROOM_LIGHT_ENTITY"}, "light")
        heater = entity(os.environ.get("HA_HEATING_ENTITY"), "climate")
        camera = entity(os.environ.get("HA_CAMERA_FRONT_DOOR_ENTITY", ""), "camera")
        camera_privacy = entity(os.environ.get("HA_CAMERA_FRONT_DOOR_PRIVACY_ENTITY", ""), "switch")
        camera_battery = entity(os.environ.get("HA_CAMERA_FRONT_DOOR_BATTERY_ENTITY", ""), "sensor")
        camera_rssi = entity(os.environ.get("HA_CAMERA_FRONT_DOOR_RSSI_ENTITY", ""), "sensor")
        camera_ip = os.environ.get("HA_CAMERA_FRONT_DOOR_IP", "")
        if camera_ip:
            ipaddress.IPv4Address(camera_ip)
        router_entities = entities({
            "cpu": "HA_ROUTER_CPU_ENTITY",
            "memory": "HA_ROUTER_MEMORY_ENTITY",
            "download": "HA_ROUTER_DOWNLOAD_SPEED_ENTITY",
            "upload": "HA_ROUTER_UPLOAD_SPEED_ENTITY",
            "uptime": "HA_ROUTER_UPTIME_ENTITY",
            "temperature": "HA_ROUTER_CPU_TEMPERATURE_ENTITY",
            "devices": "HA_ROUTER_CONNECTED_DEVICES_ENTITY",
            "last_boot": "HA_ROUTER_LAST_BOOT_ENTITY",
        }, "sensor")
        energy_entities = entities({
            "electricity": "HA_ENERGY_ELECTRICITY_ENTITY",
            "electricity_rate": "HA_ENERGY_ELECTRICITY_RATE_ENTITY",
            "electricity_standing": "HA_ENERGY_ELECTRICITY_STANDING_ENTITY",
            "gas": "HA_ENERGY_GAS_ENTITY",
            "gas_rate": "HA_ENERGY_GAS_RATE_ENTITY",
            "gas_standing": "HA_ENERGY_GAS_STANDING_ENTITY",
            "tariff": "HA_ENERGY_TARIFF_ENTITY",
        }, "sensor")
        weather_entity = entity(os.environ.get("HA_WEATHER_ENTITY", ""), "weather")
        todo_entities = [entity(item.strip(), "todo")
                         for item in os.environ.get("HA_TODO_ENTITIES", "").split(",") if item.strip()]
        printer = tuple(os.environ.get(name, "") for name in
                        ("FLASHFORGE_HOST", "FLASHFORGE_SERIAL", "FLASHFORGE_CHECK_CODE"))
        if any(printer) and not (all(printer) and re.fullmatch(r"[A-Za-z0-9.-]{1,253}", printer[0])
                                 and re.fullmatch(r"[A-Za-z0-9]{6,20}", printer[1])
                                 and re.fullmatch(r"[A-Za-z0-9]{6,16}", printer[2])):
            raise ValueError("FLASHFORGE_HOST, FLASHFORGE_SERIAL and FLASHFORGE_CHECK_CODE go together")
        ca_file = os.environ.get("MQTT_CA_FILE", "")  # set to use TLS with a private authority
        if ca_file and not os.path.isfile(ca_file):
            raise ValueError("MQTT_CA_FILE does not exist")
        port = int(os.environ.get("MQTT_PORT", "8883" if ca_file else "1883"))
        if not host or not 1 <= port <= 65535:
            raise ValueError("MQTT host or port is invalid")
    except (KeyError, ValueError) as exc:
        LOG.error("Configuration error (%s)", exc if isinstance(exc, KeyError) else type(exc).__name__)
        return 2

    stopped = Event()
    for sig in (signal.SIGINT, signal.SIGTERM):
        signal.signal(sig, lambda *_: stopped.set())
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id="panel-gateway")
    client.username_pw_set(username, password)
    if ca_file:
        client.tls_set(ca_certs=ca_file)
    client.will_set(AVAILABILITY_TOPIC, "offline", qos=1, retain=True)
    client.max_queued_messages_set(4)
    commands = LightCommands(lights, heater, camera_privacy)
    camera_details = {
        "privacy": camera_privacy,
        "battery": camera_battery,
        "rssi": camera_rssi,
        "ip": camera_ip,
    }
    camera_sources = {}
    if camera:
        camera_sources["front-door"] = HomeAssistantCamera(ha, camera)
    if all(printer):
        camera_sources["printer"] = PrinterCamera(*printer)
    cameras = CameraSnapshots(camera_sources, client, stopped)
    todo = TodoLists(ha, todo_entities)
    alerts = AlertEngine()
    watched = alerts.watching(publish)  # state published through this is also seen by the alert rules
    broker_ready = Event()

    def connected(client, userdata, flags, reason, properties):
        if not reason.is_failure:
            client.publish(AVAILABILITY_TOPIC, "offline", qos=1, retain=True)
            for legacy in LEGACY_TOPICS:  # an empty retained message clears the old per-device topics
                client.publish(legacy, b"", qos=1, retain=True)
            if lights or heater or camera_privacy:
                commands.connected(client, userdata, flags, reason, properties)
            cameras.connected(client, userdata, flags, reason, properties)
            todo.connected(client, userdata, flags, reason, properties)
            alerts.connected(client, userdata, flags, reason, properties)
            broker_ready.set()

    def receive(client, userdata, message):
        commands.receive(client, userdata, message)
        cameras.receive(client, userdata, message)
        todo.receive(client, userdata, message)
        alerts.receive(client, userdata, message)

    client.on_connect = connected
    client.on_message = receive
    client.connect_async(host, port, keepalive=20)
    client.loop_start()
    camera_worker = Thread(target=cameras.run, name="camera-snapshots", daemon=True)
    grafana_worker = Thread(target=run_grafana_metrics, args=(client, watched, stopped),
                            name="grafana-metrics", daemon=True)
    workers = [camera_worker, grafana_worker,
               Thread(target=alerts.run, args=(client, publish, stopped), name="alerts", daemon=True)]
    if energy_entities:
        workers.append(Thread(target=run_energy, args=(ha, energy_entities, client, watched, stopped),
                              name="energy", daemon=True))
    if weather_entity:
        workers.append(Thread(target=run_weather, args=(ha, weather_entity, client, watched, stopped),
                              name="weather", daemon=True))
    if all(printer):
        workers.append(Thread(target=run_printer, args=(client, watched, stopped, *printer),
                              name="printer", daemon=True))
    if todo_entities:
        workers.append(Thread(target=todo.run, args=(client, watched, stopped), name="todo", daemon=True))
    for worker in workers:
        worker.start()
    try:
        HomeAssistantStream(ha, sensors, commands, client, watched, stopped,
                            broker_ready, camera_details, router_entities).run()
    finally:
        stopped.set()
        camera_worker.join(timeout=27)
        for worker in workers[1:]:
            worker.join(timeout=10)
        if client.is_connected():
            publish(client, AVAILABILITY_TOPIC, "offline")
        client.disconnect()
        client.loop_stop()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
