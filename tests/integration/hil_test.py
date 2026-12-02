"""Exercise the HIL handoff with a model-only station and real UFF wire frames."""
import base64
import json
import os
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/hil"))
import qualify as hil


def encoded(raw):
    return base64.b64encode(raw).decode()


def station_response(request, injection=None):
    identity = dict(request["identity"], kind="model")
    facts = request["run"]
    if request["action"] == "identify":
        return {"identity": identity, "nonce": request["nonce"], "boot_sha256": facts["boot_sha256"],
                "confirmed_manifest": facts["old_manifest"]}
    assert hil.factory.digest(base64.b64decode(request["candidate"])) == facts["candidate_sha256"]
    n = facts["candidate_size"]

    def pair(tag, phase, committed, final=False):
        info = struct.pack("<BBBBIIQQQQQ", hil.uff_update.PHASES.index(phase), int(final),
                           0 if final else 255, 0, 1, facts["candidate_counter"] if final else 1,
                           facts["transaction"], n, committed, committed, 0)
        info += bytes.fromhex(facts["candidate_manifest"])
        info += bytes.fromhex(facts["candidate_manifest"] if final else facts["old_manifest"])
        return {"request": encoded(hil.uff_update.frame(4, tag, b"")),
                "response": encoded(hil.uff_update.frame(132, tag, bytes(4) + info))}

    observed_wave = b"t_us,vdd_mv,trigger\n0,3300,0\n4,3300,1\n8,10,1\n12,5,1\n16,3300,0\n"
    reply = {"identity": identity, "nonce": request["nonce"], "case": facts["case"],
             "waveform": encoded(observed_wave), "trigger_trace": encoded(b"model event: download checkpoint"),
             "uart": {"before": pair(1, "DOWNLOADING", 1024), "restart": pair(2, "DOWNLOADING", 1024),
                      "final": pair(3, "IDLE", n, True)}}
    if injection == "bad-crc":
        reply["uart"]["final"]["response"] = encoded(b"not a frame")
    return reply


class Handoff(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.board = ROOT / "boards/nucleo-f103rb/board.toml"
        self.key = self.base / "public.sec1"
        private = self.base / "ephemeral.pem"
        hil.uff_image.keygen(private, self.key)
        pub = self.key.read_bytes()
        profile, _ = hil.board_config.inputs(self.board, pub, 7)

        def payload(address):
            return bytearray(struct.pack("<IIII", 0x20001000, address + 17, address + 17, address + 17) + bytes(1600))

        boot = payload(profile["flash_base"])
        bind = hil.board_config.build_identity(profile, pub, 7)
        boot[0x200:0x200 + len(bind)] = bind
        self.boot_hash = hil.factory.digest(boot)
        address = profile["addresses"]["primary"]

        def signed(counter):
            data = payload(address)
            data[-1] = counter
            return hil.uff_image.pack_image(private, data, vendor=profile["vendor_id"],
                                            product=profile["product_id"], component=1,
                                            version=f"1.{counter}.0", counter=counter,
                                            link_address=address, key_id=7)

        binary, plan = hil.factory.build({"boot": bytes(boot), "primary": signed(1)}, profile,
                                         pub, 7, None, self.boot_hash)
        self.factory = self.base / "factory"
        self.factory.mkdir()
        (self.factory / "factory.bin").write_bytes(binary)
        (self.factory / "factory.json").write_text(json.dumps(plan))
        self.candidate = self.base / "candidate.ufi"
        self.candidate.write_bytes(signed(2))
        self.station = {"schema": 1, "kind": "model", "station_id": "fixture",
                        "board": "nucleo-f103rb", "device": "stm32f103rbt6",
                        "dut_uid": "123456789abc123456789abc", "pcb_revision": "fixture-A",
                        "authorization": "contract-test-only", "vdd_testpoint": "scope 1",
                        "trigger_source": "fixture edge", "timeout_s": 3, "on_min_mv": 3000,
                        "off_max_mv": 100, "off_min_us": 4, "max_sample_gap_us": 4,
                        "instruments": {k: "model-" + k for k in hil.INSTRUMENTS},
                        "adapter": [sys.executable, str(Path(__file__).resolve()), "--model"]}
        self.args = SimpleNamespace(board=self.board, public_key=self.key, key_id=7,
                                    root_public_key=None, root_key_id=None, boot_sha256=self.boot_hash,
                                    factory=self.factory, image=self.candidate, case="download-checkpoint",
                                    expect="confirmed", transaction=9, out=self.base/"result",
                                    authorization=self.station["authorization"], station=self.base/"station.json")

    def launch(self):
        self.args.station.write_text(json.dumps(self.station))
        hil.run_case(self.args)

    def test_model_capture_preserves_raw_data_without_physical_credit(self):
        self.launch()
        report = json.loads((self.args.out / "result.json").read_text())
        self.assertEqual(report["physical_hil"], "not_executed")
        self.assertEqual(report["case_result"], "model_checked")
        self.assertEqual(report["power"]["off_dwell_us"], 4)
        self.assertEqual(report["uart"]["final"]["last_result"], "CONFIRMED")
        self.assertEqual(report["evidence_sha256"]["vdd.csv"],
                         hil.factory.digest((self.args.out / "vdd.csv").read_bytes()))

    def test_station_cannot_convert_model_identity_into_physical_evidence(self):
        self.station["kind"] = "physical"
        with self.assertRaisesRegex(ValueError, "identity"):
            self.launch()
        self.assertFalse((self.args.out / "capture.json").exists())
        self.assertEqual(json.loads((self.args.out / "result.json").read_text())["physical_hil"],
                         "not_executed")

    def test_hardware_access_waits_for_valid_image_scope_and_authorization(self):
        self.args.authorization = "wrong station"
        with self.assertRaisesRegex(ValueError, "authorization"):
            self.launch()
        self.assertFalse(self.args.out.exists())
        self.args.authorization = self.station["authorization"]
        self.args.case = "swap-copy"
        with self.assertRaisesRegex(ValueError, "unsupported"):
            self.launch()
        self.assertFalse(self.args.out.exists())
        self.args.case = "download-checkpoint"
        self.candidate.write_bytes(self.candidate.read_bytes()[:-1])
        with self.assertRaises(ValueError):
            self.launch()
        self.assertFalse(self.args.out.exists())

    def test_corrupt_uart_keeps_evidence_and_incomplete_result(self):
        self.station["adapter"].append("bad-crc")
        with self.assertRaises(ValueError):
            self.launch()
        report = json.loads((self.args.out / "result.json").read_text())
        self.assertEqual(report["case_result"], "incomplete")
        self.assertIn("capture.json", report["evidence_sha256"])

    def test_timed_out_identification_keeps_the_capture_unissued(self):
        self.station["timeout_s"] = 1
        self.station["adapter"] = [sys.executable, "-c", "import time; time.sleep(5)"]
        with self.assertRaises(subprocess.TimeoutExpired):
            self.launch()
        report = json.loads((self.args.out / "result.json").read_text())
        self.assertEqual(report["physical_hil"], "not_executed")
        self.assertFalse((self.args.out / "capture.json").exists())

    def test_separated_low_samples_and_sampling_gaps_fail(self):
        for tail in (b"8,0,1\n12,200,1\n16,0,1\n20,3300,0\n",
                     b"9,0,1\n13,0,1\n17,3300,0\n"):
            with self.assertRaises(ValueError):
                hil.waveform(b"t_us,vdd_mv,trigger\n0,3300,0\n4,3300,1\n" + tail, self.station)

    def test_https_adapter_posts_once_and_never_follows_a_power_rpc_redirect(self):
        received = []

        class Endpoint(BaseHTTPRequestHandler):
            def do_POST(self):
                payload = self.rfile.read(int(self.headers["Content-Length"]))
                received.append((self.path, self.headers.get("Authorization"), json.loads(payload)))
                self.send_response(307 if self.path == "/redirect" else 200)
                if self.path == "/redirect":
                    self.send_header("Location", "/unexpected")
                self.end_headers()
                self.wfile.write(b'{"fixture":true}')

            def log_message(self, *args):
                pass

        cert, key = self.base / "station.crt", self.base / "station.key"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                        "-days", "1", "-subj", "/CN=127.0.0.1", "-addext",
                        "subjectAltName=IP:127.0.0.1", "-keyout", str(key), "-out", str(cert)],
                       check=True, capture_output=True)
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        server = HTTPServer(("127.0.0.1", 0), Endpoint)
        server.socket = context.wrap_socket(server.socket, server_side=True)
        runner = threading.Thread(target=server.serve_forever, daemon=True)
        runner.start()
        try:
            payload = {"action": "identify"}
            endpoint = f"https://127.0.0.1:{server.server_port}"
            for route, expected in (("/rpc", 0), ("/redirect", 2)):
                call = subprocess.run([sys.executable, str(ROOT / "tools/hil/station_http.py"),
                                       "--url", endpoint + route, "--timeout", "4"],
                                      input=json.dumps(payload).encode(), capture_output=True,
                                      timeout=8, env=dict(os.environ, SSL_CERT_FILE=str(cert),
                                                          UFF_HIL_TOKEN="test-only",
                                                          no_proxy="127.0.0.1", NO_PROXY="127.0.0.1"))
                self.assertEqual(call.returncode, expected, call.stderr)
                if expected == 0:
                    self.assertEqual(json.loads(call.stdout), {"fixture": True})
            self.assertEqual(received, [(p, "Bearer test-only", payload) for p in ("/rpc", "/redirect")])
        finally:
            server.shutdown()
            server.server_close()
            runner.join(timeout=2)

    def test_plan_for_all_profiles_never_contacts_a_station(self):
        for board in sorted((ROOT / "boards").glob("*/*.toml")):
            run = subprocess.run([sys.executable, str(ROOT / "tools/hil/qualify.py"), "plan",
                                  "--board", str(board)], capture_output=True, check=True)
            result = json.loads(run.stdout)
            self.assertEqual(result["physical_hil"], "not_executed")
            self.assertEqual("swap-copy" in result["cases"], board.name == "board.toml"
                             and board.parent.name == "stm32f407g-disc1")


if __name__ == "__main__":
    if "--model" in sys.argv:
        print(json.dumps(station_response(json.load(sys.stdin), sys.argv[2] if len(sys.argv) > 2 else None)))
    else:
        unittest.main()
