import json
import unittest
from unittest.mock import patch

import alerts
import devices
import printer

OBSERVED = "2026-12-26T10:00:00+00:00"


def detail(**changes):
    base = {"status": "ready", "printProgress": 0.0, "printLayer": 0, "targetPrintLayer": 0,
            "estimatedTime": 0.0, "printFileName": "", "rightTemp": 26.2, "rightTargetTemp": 0.0,
            "platTemp": 25.3, "platTargetTemp": 0.0, "coolingFanSpeed": 0, "firmwareVersion": "5.1.8",
            "errorCode": ""}
    base.update(changes)
    return base


class SummaryTests(unittest.TestCase):
    def build(self, **changes):
        return printer.summarize(detail(**changes), OBSERVED)

    def test_ready_is_ok_with_empty_gauges(self):
        summary, status, shown = self.build()
        self.assertEqual((status, shown, summary["headline"], summary.get("level")), ("ready", None, "Ready", None))
        self.assertEqual([g["value"] for g in summary["gauges"]], [None, None, None])
        self.assertIn(["Nozzle", "26 C"], summary["facts"])
        self.assertNotIn("File", [fact[0] for fact in summary["facts"]])

    def test_printing_shows_progress_time_left_and_file(self):
        summary, status, shown = self.build(
            status="printing", printProgress=0.4237, printLayer=120, targetPrintLayer=300, estimatedTime=4380.0,
            printFileName="benchy.gcode", rightTemp=219.6, rightTargetTemp=220.0, platTemp=60.0,
            platTargetTemp=60.0, coolingFanSpeed=100)
        self.assertEqual(summary["headline"], "Printing 42% - 1h 13m left")
        self.assertAlmostEqual(shown, 42.37, places=1)
        self.assertEqual(summary["gauges"][0], {"label": "PRINT", "value": 42.4, "kind": "progress"})
        facts = dict(summary["facts"])
        self.assertEqual((facts["File"], facts["Layer"], facts["Nozzle"], facts["Bed"], facts["Fan"]),
                         ("benchy.gcode", "120 / 300", "220 / 220 C", "60 / 60 C", "100%"))
        self.assertLess(len(json.dumps(summary)), 700)

    def test_states_and_levels(self):
        for status, headline, level in (("heating", "Heating up", None), ("pause", "Paused at 10%", "warn"),
                                        ("cancel", "Print cancelled", "warn"), ("completed", "Finished", None),
                                        ("error", "Error E042", "bad"), ("downloading", "Busy", None),
                                        ("somethingnew", "Busy", None)):
            summary, _, _ = self.build(status=status, printProgress=0.1, errorCode="E042")
            self.assertEqual((summary["headline"], summary.get("level")), (headline, level), status)

    def test_bad_numbers_do_not_break_it(self):
        summary, _, shown = self.build(status="printing", printProgress="nan", estimatedTime=None, rightTemp="x",
                                       printLayer="?", targetPrintLayer=None)
        self.assertEqual((summary["headline"], shown), ("Printing", None))

    def test_heating_gauges_are_percent_of_target(self):
        summary, _, _ = self.build(status="heating", rightTemp=110.0, rightTargetTemp=220.0, platTemp=30.0,
                                   platTargetTemp=60.0)
        self.assertEqual([g["value"] for g in summary["gauges"]], [None, 50.0, 50.0])

    def test_off_is_idle_not_offline(self):
        summary = printer.idle_summary(OBSERVED)
        self.assertEqual((summary["status"], summary["level"], summary["headline"]),
                         ("online", "idle", "Switched off"))

    def test_poll_delay(self):
        self.assertEqual([printer.poll_delay(s) for s in (None, "ready", "printing", "heating", "completed")],
                         [30, 15, 5, 5, 15])


class FetchTests(unittest.TestCase):
    def reply(self, body):
        class Response:
            def __enter__(self_inner): return self_inner
            def __exit__(self_inner, *args): return False
            def read(self_inner): return json.dumps(body).encode()
        return Response()

    def test_fetch_sends_credentials_and_returns_detail(self):
        with patch("printer.urllib.request.urlopen", return_value=self.reply({"code": 0, "detail": {"status": "ready"}})) as opened:
            self.assertEqual(printer.fetch("192.0.2.9", "SN123", "abcd1234"), {"status": "ready"})
        request = opened.call_args.args[0]
        self.assertEqual(request.full_url, "http://192.0.2.9:8898/detail")
        self.assertEqual(json.loads(request.data), {"serialNumber": "SN123", "checkCode": "abcd1234"})

    def test_rejected_credentials(self):
        with patch("printer.urllib.request.urlopen", return_value=self.reply({"code": 1, "message": "SN is different"})):
            with self.assertRaises(PermissionError):
                printer.fetch("192.0.2.9", "bad", "bad")


class AlertTests(unittest.TestCase):
    def test_finished_print_raises_an_info_alert_until_the_printer_moves_on(self):
        now = [1_000_000.0]
        engine = alerts.AlertEngine(clock=lambda: now[0])
        topic = devices.topic("printer")
        engine.observe(topic, json.dumps(printer.summarize(detail(status="completed", printProgress=1.0), OBSERVED)[0]))
        (alert,) = engine.active()
        self.assertEqual((alert["id"], alert["sev"]), ("print-finished", "info"))
        engine.observe(topic, json.dumps(printer.idle_summary(OBSERVED)))  # switched off after collecting it
        self.assertEqual(engine.active(), [])

    def test_a_printer_that_is_off_never_alerts(self):
        now = [1_000_000.0]
        engine = alerts.AlertEngine(clock=lambda: now[0])
        engine.observe(devices.topic("printer"), json.dumps(printer.idle_summary(OBSERVED)))
        now[0] += 10_000
        self.assertEqual(engine.active(), [])

    def test_a_printer_error_is_critical_after_a_few_minutes(self):
        now = [1_000_000.0]
        engine = alerts.AlertEngine(clock=lambda: now[0])
        engine.observe(devices.topic("printer"),
                       json.dumps(printer.summarize(detail(status="error", errorCode="E042"), OBSERVED)[0]))
        now[0] += 301
        (alert,) = engine.active()
        self.assertEqual((alert["sev"], alert["t"]), ("crit", "Printer: Error E042"))


MJPEG = (b"--boundarydonotcross\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n%s\r\n")


def jpeg(size=(64, 48)):
    import io
    from PIL import Image
    out = io.BytesIO()
    Image.new("RGB", size, (200, 30, 30)).save(out, "JPEG")
    return out.getvalue()


class CameraTests(unittest.TestCase):
    def stream(self, body, chunk=1000):
        class Response:
            def __init__(self): self.data = body
            def __enter__(self): return self
            def __exit__(self, *args): return False
            def read(self, size):
                piece, self.data = self.data[:chunk], self.data[chunk:]
                return piece
        return Response()

    def test_first_frame_uses_content_length_and_ignores_the_next_frame(self):
        frame = jpeg()
        body = MJPEG % (len(frame), frame) + MJPEG % (len(frame), frame)
        with patch("printer.urllib.request.urlopen", return_value=self.stream(body, 97)):
            self.assertEqual(printer.first_frame("http://192.0.2.9:8080/?action=stream"), frame)

    def test_a_stream_that_ends_early_is_an_error(self):
        frame = jpeg()
        body = MJPEG % (len(frame), frame)
        with patch("printer.urllib.request.urlopen", return_value=self.stream(body[:-300])):
            with self.assertRaises(ValueError):
                printer.first_frame("http://192.0.2.9:8080/")

    def test_the_stream_address_never_leaves_the_configured_host(self):
        self.assertEqual(printer.stream_url("192.0.2.9", {"cameraStreamUrl": "http://evil.example:8081/x?y"}),
                         "http://192.0.2.9:8081/?action=stream")
        self.assertEqual(printer.stream_url("192.0.2.9", {"cameraStreamUrl": "http://192.0.2.9:80/"}),
                         "http://192.0.2.9:8080/?action=stream")
        self.assertEqual(printer.stream_url("192.0.2.9", {}), "http://192.0.2.9:8080/?action=stream")

    def test_camera_without_a_stream_is_unusable(self):
        camera = printer.PrinterCamera("192.0.2.9", "SN123", "abcd1234")
        with patch("printer.fetch", return_value={"status": "ready"}):
            with self.assertRaises(ValueError):
                camera.fetch_jpeg()


class SnapshotRegistryTests(unittest.TestCase):
    def build(self, sources):
        import cameras
        from threading import Event
        sent = []

        class Mqtt:
            def publish(self, topic, payload, qos=0, retain=False):
                sent.append((topic, payload))
                class Info:
                    rc = 0
                    def wait_for_publish(self, timeout=None): pass
                    def is_published(self): return True
                return Info()
        return cameras.CameraSnapshots(sources, Mqtt(), Event()), sent

    def message(self, camera, request_id="0000000a"):
        class Message:
            topic = "panel/v1/command/camera/snapshot"
            retain = False
            payload = json.dumps({"id": request_id, "camera": camera}).encode()
        return Message()

    def test_unknown_camera_is_not_configured(self):
        snapshots, sent = self.build({})
        snapshots.receive(None, None, self.message("printer"))
        self.assertIn("camera_not_configured", sent[0][1])

    def test_each_camera_uses_its_own_source_and_topic(self):
        import cameras

        class Source(cameras.CameraSource):
            def fetch_jpeg(self): return jpeg((800, 600))
        snapshots, sent = self.build({"printer": Source()})
        snapshots.receive(None, None, self.message("printer"))
        camera, request_id, received = snapshots.pending.get_nowait()
        snapshots.capture(camera, request_id, received)
        image = [item for item in sent if "/snapshot/" in item[0]]
        self.assertEqual(len(image), 2)  # the grid thumbnail first, then the full still
        self.assertRegex(image[0][0], r"^panel/v1/state/camera/snapshot/printer-thumb/0000000a/\d{8}T\d{6}Z$")
        self.assertRegex(image[1][0], r"^panel/v1/state/camera/snapshot/printer/0000000a/\d{8}T\d{6}Z$")
        from PIL import Image
        import io
        self.assertEqual(Image.open(io.BytesIO(image[0][1])).size, (240, 180))  # 4:3 source, fitted in 320x180
        self.assertEqual(Image.open(io.BytesIO(image[1][1])).size, (480, 360))
        self.assertEqual(sent[-1][1].count("complete"), 1)

    def test_only_jpeg_is_decoded(self):
        import cameras
        import io
        from PIL import Image, UnidentifiedImageError
        png = io.BytesIO()
        Image.new("RGB", (8, 8)).save(png, "PNG")
        with self.assertRaises(UnidentifiedImageError):
            cameras.panel_thumbnail(png.getvalue())
        self.assertTrue(cameras.panel_thumbnail(jpeg()).startswith(b"\xff\xd8"))

    def test_a_failing_source_reports_failure_not_a_crash(self):
        import cameras

        class Broken(cameras.CameraSource):
            def fetch_jpeg(self): raise OSError("off")
        snapshots, sent = self.build({"printer": Broken()})
        snapshots.receive(None, None, self.message("printer"))
        snapshots.capture(*snapshots.pending.get_nowait())
        self.assertIn("camera_unavailable", sent[-1][1])


if __name__ == "__main__":
    unittest.main()
