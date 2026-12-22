"""The one place that knows how to talk to Home Assistant.

Holds the URL rules, the access token, the WebSocket handshake and the REST calls, so
feature modules only say what they want. ``HA_ERRORS`` is what a caller should expect
when Home Assistant is unreachable or answers badly.
"""

import json
from contextlib import contextmanager
from urllib.parse import urlsplit, urlunsplit
from urllib.request import Request, urlopen

from websockets.exceptions import WebSocketException
from websockets.sync.client import connect

# HTTPError, URLError and TimeoutError are all OSError subclasses.
HA_ERRORS = (OSError, WebSocketException, ValueError, KeyError, TypeError)


def _url(base: str, path: str, schemes: dict[str, str]) -> str:
    url = urlsplit(base)
    if url.scheme not in ("http", "https") or not url.hostname or url.username is not None:
        raise ValueError("HA_URL must be an HTTP(S) URL without credentials")
    if url.query or url.fragment:
        raise ValueError("HA_URL cannot contain a query or fragment")
    return urlunsplit((schemes[url.scheme], url.netloc, url.path.rstrip("/") + path, "", ""))


def websocket_url(base: str) -> str:
    return _url(base, "/api/websocket", {"http": "ws", "https": "wss"})


def authenticate(socket, token: str, timeout: float = 8) -> None:
    if json.loads(socket.recv(timeout=timeout)).get("type") != "auth_required":
        raise ValueError("unexpected WebSocket handshake")
    socket.send(json.dumps({"type": "auth", "access_token": token}))
    if json.loads(socket.recv(timeout=timeout)).get("type") != "auth_ok":
        raise ValueError("Home Assistant authentication rejected")


class HomeAssistant:
    def __init__(self, base_url: str, token: str):
        self.websocket_url = websocket_url(base_url)  # validates the URL
        self.base_url = base_url
        self.token = token

    def connect(self, **options):
        """An unauthenticated WebSocket; follow with authenticate()."""
        return connect(self.websocket_url, proxy=None, **options)

    @contextmanager
    def commands(self, timeout: float = 20, max_size: int = 8 * 1024 * 1024):
        """A short authenticated session yielding ``call(command) -> result``."""
        with self.connect(open_timeout=10, close_timeout=3, max_size=max_size) as socket:
            authenticate(socket, self.token, timeout)
            counter = 0

            def call(command: dict):
                nonlocal counter
                counter += 1
                socket.send(json.dumps({"id": counter, **command}))
                while True:
                    message = json.loads(socket.recv(timeout=timeout))
                    if message.get("id") == counter and message.get("type") == "result":
                        if not message.get("success"):
                            raise ValueError("Home Assistant command failed")
                        return message.get("result")

            yield call

    def fetch(self, path: str, *, body: dict | None = None, accept: str = "application/json",
              timeout: float = 10, limit: int = 4 * 1024 * 1024) -> tuple[bytes, str]:
        """One REST request (POST when there is a body): response bytes and content type."""
        request = Request(_url(self.base_url, path.split("?")[0], {"http": "http", "https": "https"})
                          + ("?" + path.split("?", 1)[1] if "?" in path else ""),
                          headers={"Authorization": f"Bearer {self.token}", "Accept": accept,
                                   "Content-Type": "application/json"},
                          data=None if body is None else json.dumps(body).encode())
        with urlopen(request, timeout=timeout) as response:
            data = response.read(limit + 1)
            content_type = response.headers.get_content_type()
        if len(data) > limit:
            raise ValueError("Home Assistant response is too large")
        return data, content_type

    def rest(self, path: str, body: dict | None = None):
        data, _ = self.fetch(path, body=body)
        return json.loads(data) if data else None
