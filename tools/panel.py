#!/usr/bin/env python3
# /// script
# requires-python = ">=3.10"
# dependencies = ["pyserial>=3.5,<4", "esptool>=4.8,<5"]
# ///
"""Build, sign, flash, provision and inspect the Smart Screen panel over USB.

    uv run tools/panel.py setup                 # build, flash and provision, asking as it goes
    uv run tools/panel.py --env-file .env provision --no-input
    uv run tools/panel.py --json status

For scripts and agents: add --json for one JSON object on stdout, and --no-input to never
prompt. Exit status is 0 on success, 1 on failure, 2 on bad usage. Secrets come only from
the environment, --env-file or a prompt, never from arguments, and are never printed.

    uv run tools/panel.py keygen                # once: the key that signs updates
    uv run tools/panel.py update check          # then: update install
    uv run tools/panel.py forget update-url

Provisioning settings (environment or --env-file); only the groups that are set are sent:
    PANEL_WIFI_SSID, PANEL_WIFI_PASSWORD
    PANEL_WIFI_USERNAME, PANEL_WIFI_IDENTITY, PANEL_WIFI_DOMAIN, PANEL_WIFI_METHOD (peap|ttls)
    PANEL_BROKER_URI, MQTT_PANEL_USERNAME, MQTT_PANEL_PASSWORD
    PANEL_BROKER_CA, PANEL_EAP_CA, PANEL_UPDATE_CA      paths to PEM files
    PANEL_UPDATE_URL                                    https address of manifest.json
    PANEL_PORT, PANEL_SIGNING_KEY, IDF_PATH
"""

import argparse
import getpass
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
APP = "smart_screen.bin"
SIGNED_APP = "smart_screen-signed.bin"
USB_ID = (0x1A86, 0x55D3)  # the board's "USB TO UART" bridge
DEFAULT_KEY = ROOT / "certs" / "ota_signing_key.pem"
DEFAULT_IDF = Path.home() / ".espressif/v5.5.4/esp-idf"


class Failure(Exception):
    pass


def say(text):
    """Progress and prompts go to stderr, so stdout stays machine readable."""
    print(text, file=sys.stderr, flush=True)


def load_env_file(path):
    for line in Path(path).read_text().splitlines():
        line = line.strip()
        if not line or line.startswith("#") or "=" not in line:
            continue
        key, value = line.removeprefix("export ").split("=", 1)
        value = value.strip()
        if len(value) >= 2 and value[0] == value[-1] and value[0] in "\"'":
            value = value[1:-1]
        os.environ.setdefault(key.strip(), value)


def run(command, **options):
    if subprocess.run(command, stdout=sys.stderr, **options).returncode:
        raise Failure(f"command failed: {Path(command[0]).name} {command[1] if len(command) > 1 else ''}")


# ---- build, sign, flash ------------------------------------------------


def build():
    idf = Path(os.environ.get("IDF_PATH", DEFAULT_IDF))
    if not (idf / "export.sh").is_file():
        raise Failure(f"ESP-IDF not found at {idf}; set IDF_PATH")
    environment = {**os.environ, "IDF_PATH": str(idf)}
    # Leave this script's own virtual environment behind: ESP-IDF brings its own.
    environment.pop("VIRTUAL_ENV", None)
    run(["bash", "-c", '. "$IDF_PATH/export.sh" >/dev/null && idf.py build'], cwd=ROOT, env=environment)


def signing_key(explicit=None):
    path = Path(explicit or os.environ.get("PANEL_SIGNING_KEY") or DEFAULT_KEY)
    return path if path.is_file() else None


def keygen(path):
    path = Path(path)
    if path.exists():
        raise Failure(f"{path} already exists; panels only accept updates signed with their current key")
    path.parent.mkdir(parents=True, exist_ok=True)
    old = os.umask(0o077)
    try:
        run([sys.executable, "-m", "espsecure", "generate_signing_key", "--version", "2", "--scheme", "rsa3072",
             str(path)])
    finally:
        os.umask(old)
    return {"key": str(path)}


def sign(source, output, key):
    run([sys.executable, "-m", "espsecure", "sign_data", "--version", "2", "--keyfile", str(key),
         "--output", str(output), str(source)])


def read_flash_args(directory):
    """idf.py's flash_args: an options line, then "offset file" lines."""
    path = directory / "flash_args"
    if not path.is_file():
        raise Failure(f"{path} is missing; build first")
    lines = path.read_text().split("\n")
    images = [line.split() for line in lines[1:] if line.strip()]
    return lines[0].split(), {offset: directory / name for offset, name in images}


def package(output):
    """Flatten a build into one directory that can be flashed elsewhere."""
    options, images = read_flash_args(BUILD)
    output.mkdir(parents=True, exist_ok=True)
    lines = [" ".join(options)]
    for offset, path in images.items():
        shutil.copy(path, output / path.name)
        lines.append(f"{offset} {path.name}")
    (output / "flash_args").write_text("\n".join(lines) + "\n")
    return {"directory": str(output), "files": sorted(p.name for p in output.iterdir())}


def download_release(tag, repository):
    base = f"https://github.com/{repository}/releases/"
    base += "latest/download/" if tag == "latest" else f"download/{tag}/"
    directory = BUILD / "release" / tag
    directory.mkdir(parents=True, exist_ok=True)

    def fetch(name):
        say(f"Downloading {name}")
        try:
            with urllib.request.urlopen(base + name, timeout=60) as response:
                (directory / name).write_bytes(response.read())
        except OSError as error:
            raise Failure(f"could not download {name} (is the repository public?): {error}") from None

    fetch("flash_args")
    for _, path in read_flash_args(directory)[1].items():
        fetch(path.name)
    return directory


def flash(port, directory, key):
    options, images = read_flash_args(directory)
    signed = directory != BUILD  # released images arrive signed
    if directory == BUILD:
        offset = next(o for o, path in images.items() if path.name == APP)
        if key:
            sign(BUILD / APP, BUILD / SIGNED_APP, key)
            images[offset] = BUILD / SIGNED_APP
            signed = True
        else:
            say("No signing key: flashing unsigned. This panel will refuse over-the-air updates until it "
                "runs a signed image (see the keygen command).")
    arguments = [item for offset, path in images.items() for item in (offset, str(path))]
    run([sys.executable, "-m", "esptool", "--chip", "esp32s3", "-p", port, "-b", "460800",
         "--before", "default_reset", "--after", "hard_reset", "write_flash", *options, *arguments])
    return {"flashed": True, "signed": signed}


# ---- serial ------------------------------------------------------------


def find_port(explicit):
    from serial.tools import list_ports

    if explicit or os.environ.get("PANEL_PORT"):
        return explicit or os.environ["PANEL_PORT"]
    matches = [p.device for p in list_ports.comports() if (p.vid, p.pid) == USB_ID]
    if len(matches) != 1:
        raise Failure(f"expected one panel on USB, found {matches or 'none'}; use --port")
    return matches[0]


class Panel:
    def __init__(self, port):
        import serial

        self.serial = serial.Serial(port=None, baudrate=115200, timeout=0.2, write_timeout=5)
        # The bridge wires DTR and RTS to boot mode and reset: the board resets while only RTS is
        # asserted. Opening asserts both, which is harmless; release RTS first, then DTR.
        self.serial.dtr = True
        self.serial.rts = True
        self.serial.port = port
        try:
            self.serial.open()
            self.serial.rts = False
            self.serial.dtr = False
        except serial.SerialException as error:
            raise Failure(f"cannot open {port} (is a serial monitor using it?): {error}") from None
        self.buffer = b""

    def lines(self, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            self.buffer += self.serial.read(512)
            while b"\n" in self.buffer:
                line, self.buffer = self.buffer.split(b"\n", 1)
                yield line.decode(errors="replace").rstrip("\r")

    def reset(self):
        self.serial.dtr = False
        self.serial.rts = True
        time.sleep(0.1)
        self.serial.rts = False

    def request(self, command, timeout=25, **fields):
        """Send one command and return the reply; retries while the panel is still booting."""
        payload = ("\npanel " + json.dumps({"cmd": command, **fields}, separators=(",", ":")) + "\n").encode()
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for start in range(0, len(payload), 256):
                self.serial.write(payload[start:start + 256])
                time.sleep(0.02)
            for line in self.lines(3):
                if not line.startswith("PANEL "):
                    continue
                try:
                    reply = json.loads(line[6:])
                except ValueError:
                    continue
                if reply.get("cmd") != command:
                    continue
                if not reply.pop("ok", False):
                    raise Failure(f"panel refused {command}: {reply.get('error', 'unknown error')}")
                return reply
        raise Failure(f"no reply to {command}; is this firmware new enough, and the port the UART one?")


# ---- provisioning ------------------------------------------------------


def github_repository():
    result = subprocess.run(["git", "-C", str(ROOT), "remote", "get-url", "origin"], capture_output=True, text=True)
    match = re.search(r"github\.com[:/]([^/]+/[^/]+?)(\.git)?$", result.stdout.strip())
    return match.group(1) if match else None


def default_update_url():
    repository = github_repository()
    return f"https://github.com/{repository}/releases/latest/download/manifest.json" if repository else ""


def ask(name, label, *, secret=False, default=""):
    """The environment value, else an answer from the user ("" skips)."""
    if name in os.environ:
        return os.environ[name]
    hint = f" [{default}]" if default else ""
    reader = getpass.getpass if secret else input
    if not secret:
        print(f"{label}{hint}: ", end="", file=sys.stderr, flush=True)
        return reader().strip() or default
    return reader(f"{label}: ") or default


def gather(interactive):
    """The provisioning commands to send, in the order the panel needs them."""
    env = os.environ
    get = (lambda name, label, **kw: ask(name, label, **kw)) if interactive else (
        lambda name, label, **kw: env.get(name, ""))
    commands = []

    for name, variable in (("broker", "PANEL_BROKER_CA"), ("eap", "PANEL_EAP_CA"), ("update", "PANEL_UPDATE_CA")):
        path = env.get(variable)
        if path:
            try:
                pem = Path(path).expanduser().read_text()
            except OSError as error:
                raise Failure(f"{variable}: {error}") from None
            commands.append(("ca", {"name": name, "pem": pem}))

    ssid = get("PANEL_WIFI_SSID", "Wi-Fi network (empty to keep the current one)")
    if ssid:
        wifi = {"ssid": ssid}
        username = get("PANEL_WIFI_USERNAME", "Enterprise username (empty for a normal WPA network)")
        if username:
            wifi |= {"username": username,
                     "identity": get("PANEL_WIFI_IDENTITY", "Outer identity"),
                     "domain": get("PANEL_WIFI_DOMAIN", "Server domain to check the certificate against"),
                     "method": get("PANEL_WIFI_METHOD", "Method (peap or ttls)", default="peap")}
        wifi["password"] = get("PANEL_WIFI_PASSWORD", "Wi-Fi password", secret=True)
        commands.append(("wifi", wifi))

    uri = get("PANEL_BROKER_URI", "Broker address, e.g. mqtt://192.168.1.10:1883 (empty to keep)")
    if uri:
        username = get("MQTT_PANEL_USERNAME", "Panel MQTT username")
        password = get("MQTT_PANEL_PASSWORD", "Panel MQTT password", secret=True)
        if not username or not password:
            raise Failure("the broker needs MQTT_PANEL_USERNAME and MQTT_PANEL_PASSWORD")
        commands.append(("broker", {"uri": uri, "username": username, "password": password}))

    url = get("PANEL_UPDATE_URL", "Update manifest address (empty to keep)", default=default_update_url())
    if url:
        commands.append(("update-url", {"url": url}))
    return commands


def provision(panel, commands, wait):
    if not commands:
        raise Failure("nothing to provision; set the PANEL_* variables or run without --no-input")
    panel.request("status")  # make sure it is listening before sending anything secret
    for command, fields in commands:
        label = command + (f" ({fields['name']})" if command == "ca" else "")
        say(f"Sending {label}")
        panel.request(command, **fields)
    if any(command == "ca" for command, _ in commands):
        say("Restarting so the certificates take effect")
        panel.request("reboot")
        time.sleep(3)

    sent = {command for command, _ in commands}
    if "ca" in sent:  # the panel restarted: wait for it to be back on whatever it had
        status = panel.request("status")
        if status["wifi"]["configured"]:
            sent.add("wifi")
        if status["broker"]["uri"] or "broker" in sent:
            sent.add("broker")
    deadline = time.monotonic() + wait
    while True:
        status = panel.request("status")
        connected = ((("wifi" not in sent) or status["wifi"]["state"] == "connected")
                     and (("broker" not in sent) or status["broker"]["connected"]))
        if connected or time.monotonic() > deadline:
            break
        time.sleep(2)
    result = {"sent": [command for command, _ in commands], "connected": connected, "status": status}
    if not connected:
        raise Failure("settings saved, but not connected yet: "
                      f"Wi-Fi {status['wifi']['state']}, broker connected={status['broker']['connected']}")
    return result


# ---- command line ------------------------------------------------------


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--port", help="serial device (found by USB id if omitted)")
    parser.add_argument("--env-file", action="append", default=[], help="KEY=VALUE file; may repeat")
    parser.add_argument("--json", action="store_true", help="print the result as JSON")
    parser.add_argument("--no-input", action="store_true", help="never prompt")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("build", help="compile the firmware")
    item = commands.add_parser("keygen", help="create the update signing key")
    item.add_argument("path", nargs="?", default=str(DEFAULT_KEY))
    for name, text in (("flash", "write firmware over USB"), ("setup", "build, flash and provision")):
        item = commands.add_parser(name, help=text)
        item.add_argument("--key", help="signing key (default certs/ota_signing_key.pem)")
        item.add_argument("--release", metavar="TAG", help="flash a published release (a tag, or 'latest')")
        item.add_argument("--no-build", action="store_true", help="flash what is already in build/")
    commands.add_parser("provision", help="send Wi-Fi, broker, certificate and update settings")
    commands.add_parser("status", help="what the panel reports")
    item = commands.add_parser("forget", help="remove stored settings")
    item.add_argument("what", nargs="+", choices=("wifi", "broker-ca", "eap-ca", "update-ca", "update-url"))
    commands.add_parser("reboot", help="restart the panel")
    item = commands.add_parser("update", help="check for, or install, an over-the-air update")
    item.add_argument("action", choices=("check", "install"))
    item = commands.add_parser("monitor", help="print the serial log")
    item.add_argument("--seconds", type=float, default=30)
    item.add_argument("--reset", action="store_true", help="restart the panel first")
    item = commands.add_parser("package", help="collect a build for release or later flashing")
    item.add_argument("output", type=Path)
    args = parser.parse_args()
    interactive = not args.no_input and sys.stdin.isatty()

    try:
        for path in args.env_file:
            load_env_file(path)
        if args.command == "build":
            build()
            result = {"built": True}
        elif args.command == "keygen":
            result = keygen(args.path)
        elif args.command == "package":
            result = package(args.output)
        elif args.command in ("flash", "setup"):
            port = find_port(args.port)
            key = signing_key(args.key)
            if args.key and not key:
                raise Failure(f"no signing key at {args.key}")
            if args.release:
                directory = download_release(args.release, github_repository())
            else:
                if not args.no_build:
                    build()
                directory = BUILD
            result = flash(port, directory, key)
            if args.command == "setup":
                time.sleep(3)
                result |= provision(Panel(port), gather(interactive), wait=60)
        else:
            settings = gather(interactive) if args.command == "provision" else None
            panel = Panel(find_port(args.port))
            if args.command == "provision":
                result = provision(panel, settings, wait=60)
            elif args.command == "status":
                result = panel.request("status")
                result.pop("cmd", None)
            elif args.command == "forget":
                for what in args.what:
                    if what == "wifi":
                        panel.request("wifi-forget")
                    elif what == "update-url":
                        panel.request("update-url", url="")
                    else:
                        panel.request("ca", name=what.removesuffix("-ca"), pem="")
                result = {"forgotten": args.what}
            elif args.command == "reboot":
                panel.request("reboot")
                result = {"rebooting": True}
            elif args.command == "monitor":
                if args.reset:
                    panel.reset()
                for line in panel.lines(args.seconds):
                    print(line, flush=True)
                return 0
            else:
                panel.request(f"update-{args.action}")
                # Follow the operation until it settles; an install ends with a restart.
                while True:
                    time.sleep(2)
                    update = panel.request("status", timeout=90)["update"]
                    say(f"{update['state']} {update['progress']}%" if update["state"] == "downloading"
                        else update["state"])
                    if update["state"] not in ("checking", "downloading", "restarting"):
                        break
                if update["state"] == "failed":
                    raise Failure(update["error"])
                result = {"update": update}
    except Failure as error:
        if args.json:
            print(json.dumps({"ok": False, "error": str(error)}))
        else:
            say(f"Error: {error}")
        return 1
    except (KeyboardInterrupt, EOFError):
        say("Interrupted")
        return 1
    print(json.dumps({"ok": True, **result}, indent=None if args.json else 2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
