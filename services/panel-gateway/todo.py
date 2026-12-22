"""Home Assistant to-do lists for the panel.

State: one retained message per list (slot 0-2) on ``panel/v1/state/todo/<slot>``:

    {"slot": 0, "name": "Shopping list", "open": 3, "items": [{"t": "Milk", "d": false}, ...]}

Items are open first, then completed, at most 14 of 32 characters each, so a message stays
under 1 KB. The panel never sees Home Assistant item ids: a command names the item by its
text, and the gateway resolves it against the list it last published.

Commands (``panel/v1/command/todo``, answered on ``panel/v1/response/todo``):

    {"id": "0a1b2c3d", "slot": 0, "text": "Milk", "done": true}   # complete or reopen
    {"id": "0a1b2c3d", "slot": 0, "add": "Eggs"}                  # add an item
"""

import json
import logging
import re
import time
from queue import Empty, Full, Queue
from threading import Event
from urllib.parse import quote

from ha_client import HA_ERRORS, HomeAssistant

LOG = logging.getLogger("panel-gateway.todo")
STATE_PREFIX = "panel/v1/state/todo/"
COMMAND_TOPIC = "panel/v1/command/todo"
RESULT_TOPIC = "panel/v1/response/todo"
MAX_LISTS = 3
MAX_ITEMS = 14
MAX_TEXT = 32
MAX_PAYLOAD = 900
POLL_SECONDS = 20


def clean(text: str) -> str:
    return " ".join("".join(c for c in text if c.isprintable()).split())[:MAX_TEXT]


def list_payload(slot: int, name: str, items: list[dict]) -> tuple[dict, list[dict]]:
    """Return the bounded panel message and the items it lists (same order, with ids)."""
    ordered = sorted(items, key=lambda item: item.get("status") == "completed")  # stable: open first
    shown = [{"uid": item.get("uid"), "t": clean(item.get("summary", "")),
              "d": item.get("status") == "completed"} for item in ordered if clean(item.get("summary", ""))]
    shown = shown[:MAX_ITEMS]
    payload = {"slot": slot, "name": clean(name)[:24], "open": sum(not item["d"] for item in shown),
               "items": [{"t": item["t"], "d": item["d"]} for item in shown]}
    while len(shown) > 1 and len(json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode()) > MAX_PAYLOAD:
        shown.pop()
        payload["items"].pop()
        payload["open"] = sum(not item["d"] for item in shown)
    return payload, shown


def parse_command(raw: bytes, lists: int) -> dict | None:
    try:
        request = json.loads(raw)
    except (ValueError, UnicodeError):
        return None
    if not isinstance(request, dict) or not isinstance(request.get("id"), str):
        return None
    if not re.fullmatch(r"[a-f0-9]{8}", request["id"]):
        return None
    slot = request.get("slot")
    if type(slot) is not int or not 0 <= slot < lists:
        return None
    if isinstance(request.get("add"), str):
        text = clean(request["add"])
        return {"id": request["id"], "slot": slot, "add": text} if text else None
    if isinstance(request.get("text"), str) and type(request.get("done")) is bool:
        return {"id": request["id"], "slot": slot, "text": clean(request["text"]),
                "done": request["done"]}
    return None


class TodoLists:
    def __init__(self, ha: HomeAssistant, entities: list[str]):
        self.ha = ha
        self.entities = entities[:MAX_LISTS]
        self.commands: Queue = Queue(maxsize=4)
        self.published: dict[int, list[dict]] = {}

    def _items(self, entity: str) -> list[dict]:
        result = self.ha.rest("/api/services/todo/get_items?return_response", {"entity_id": entity})
        return result["service_response"][entity]["items"]

    def _name(self, entity: str) -> str:
        state = self.ha.rest("/api/states/" + quote(entity))
        return state.get("attributes", {}).get("friendly_name") or entity.split(".", 1)[1].replace("_", " ").title()

    # --- panel side ---
    def connected(self, client, userdata, flags, reason, properties):
        if not reason.is_failure and self.entities:
            client.subscribe(COMMAND_TOPIC, qos=0)

    def receive(self, client, userdata, message):
        if message.topic != COMMAND_TOPIC or message.retain or len(message.payload) > 256:
            return
        command = parse_command(message.payload, len(self.entities))
        if command is None:
            return
        try:
            self.commands.put_nowait(command)
        except Full:
            self.respond(client, command["id"], "busy")

    @staticmethod
    def respond(client, request_id: str, status: str) -> None:
        client.publish(RESULT_TOPIC, json.dumps({"id": request_id, "status": status}), qos=0)

    def apply(self, command: dict) -> str:
        entity = self.entities[command["slot"]]
        if "add" in command:
            self.ha.rest("/api/services/todo/add_item", {"entity_id": entity, "item": command["add"]})
            return "done"
        wanted = "completed" if command["done"] else "needs_action"
        match = next((item for item in self.published.get(command["slot"], [])
                      if item["t"] == command["text"] and item["d"] != command["done"]), None)
        if match is None or not match.get("uid"):
            return "failed"  # the list changed under the panel; the next poll corrects it
        self.ha.rest("/api/services/todo/update_item",
                   {"entity_id": entity, "item": match["uid"], "status": wanted})
        return "done"

    def poll(self, client, publish) -> None:
        for slot, entity in enumerate(self.entities):
            try:
                payload, shown = list_payload(slot, self._name(entity), self._items(entity))
            except HA_ERRORS as exc:
                LOG.warning("To-do list %d unavailable (%s)", slot, type(exc).__name__)
                continue
            self.published[slot] = shown
            publish(client, f"{STATE_PREFIX}{slot}",
                    json.dumps(payload, ensure_ascii=False, separators=(",", ":")))

    def run(self, client, publish, stopped: Event) -> None:
        next_poll = 0.0
        while not stopped.is_set():
            timeout = max(0.0, next_poll - time.monotonic())
            try:
                command = self.commands.get(timeout=min(timeout, 1.0))
            except Empty:
                command = None
            if command is not None:
                try:
                    status = self.apply(command)
                except HA_ERRORS as exc:
                    LOG.warning("To-do command failed (%s)", type(exc).__name__)
                    status = "failed"
                self.respond(client, command["id"], status)
                next_poll = 0.0  # show the result straight away
            if client.is_connected() and time.monotonic() >= next_poll:
                self.poll(client, publish)
                next_poll = time.monotonic() + POLL_SECONDS
