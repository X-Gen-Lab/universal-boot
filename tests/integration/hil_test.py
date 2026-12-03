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
        reply = {"identity": identity, "nonce": request["nonce"], "boot_sha256": facts["boot_sha256"],
                 "confirmed_manifest": facts["old_manifest"]}
        if "work_order" in facts and injection != "old-station":
            reply["boot_partition"] = encoded(Path(sys.argv[2]).read_bytes())
        return reply
    assert hil.factory.digest(base64.b64decode(request["candidate"])) == facts["candidate_sha256"]
    n = facts["candidate_size"]

    def pair(tag, phase, committed, final=False, repair=False):
        digest = facts["old_manifest"] if repair else facts["candidate_manifest"]
        size = facts["old_size"] if repair else n
        floor = facts["candidate_counter"] if final and not repair else 1
        tid = facts["transaction"] + int(repair and injection != "same-repair")
        result = 4 if phase == "RECOVERY" else int(final)
        attempts = facts["max_attempts"] if phase == "RECOVERY" else 1
        confirmed = digest if final else facts["old_manifest"]
        if facts["expect"] == "rolled-back":
            floor = facts["old_counter"] - int(injection == "lowered-floor")
            if final:
                confirmed, result, attempts = facts["old_manifest"], 3, facts["max_attempts"]
        info = struct.pack("<BBBBIIQQQQQ", hil.uff_update.PHASES.index(phase), result,
                           0 if final else 255, 0, attempts, floor, tid, size, committed, committed, 0)
        info += bytes.fromhex(digest)
        info += bytes.fromhex(confirmed)
        return {"request": encoded(hil.uff_update.frame(4, tag, b"")),
                "response": encoded(hil.uff_update.frame(132, tag, bytes(4) + info))}

    observed_wave = b"t_us,vdd_mv,trigger\n0,3300,0\n4,3300,1\n8,10,1\n12,5,1\n16,3300,0\n"
    reply = {"identity": identity, "nonce": request["nonce"], "case": facts["case"],
             "waveform": encoded(observed_wave), "trigger_trace": encoded(b"model event: download checkpoint"),
             "uart": {"before": pair(1, "DOWNLOADING", 1024), "restart": pair(2, "DOWNLOADING", 1024),
                      "final": pair(3, "IDLE", n, True)}}
    if injection == "bad-crc":
        reply["uart"]["final"]["response"] = encoded(b"not a frame")
    if "work_order" in facts:
        boot = bytearray(Path(sys.argv[2]).read_bytes())
        order = facts["work_order"]
        reply["work_order"] = order["id"]
        address = order["address_windows"][0][0]
        reply["trigger_address"] = address - 1 if injection == "wrong-sector" else address
        reply["trigger_operation"] = "sector-erase" if injection == "wrong-operation" else order["operation"]
        if injection == "tail-changed":
            boot[-1] ^= 1
        reply["boot_partition"] = encoded(boot)
        primary = bytearray(base64.b64decode(request["candidate"]) if facts["expect"] == "confirmed"
                            else Path(sys.argv[2]).with_suffix(".factory.ufi").read_bytes())
        if injection == "wrong-primary":
            primary[-1] ^= 1
        reply["primary_image"] = encoded(primary)
        reply["rcc_csr_before"] = encoded((1 << 27 if injection == "stale-reset" else 0).to_bytes(4, "little"))
        reply["rcc_csr_restart"] = encoded((1 << 27).to_bytes(4, "little"))
        if injection == "lost-download":
            reply["uart"]["restart"] = pair(2, "RECOVERY", 1024)
        if facts["case"] == "swap-copy":
            tid = facts["transaction"] + int(injection == "wrong-activate")
            reply["uart"]["before"] = pair(1, "READY", n)
            reply["uart"]["restart"] = pair(2, "TRIAL", n)
            reply["uart"]["activate"] = {"request": encoded(hil.uff_update.frame(8, 8, tid.to_bytes(8, "little"))),
                                         "response": encoded(hil.uff_update.frame(136, 8, bytes(4)))}
        if facts["expect"] == "recovery":
            reply["uart"] = {"before": pair(1, "TRIAL", n), "restart": pair(2, "TRIAL", n),
                             "final": pair(3, "RECOVERY", n),
                             "repair": pair(4, "IDLE", facts["old_size"], True, True)}
        if facts["expect"] == "rolled-back":
            reply["uart"] = {"before": pair(1, "TRIAL", n), "restart": pair(2, "TRIAL", n),
                             "final": pair(3, "IDLE", n, True)}
    return reply


class Handoff(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.configure(ROOT / "boards/nucleo-f103rb/board.toml")

    def configure(self, board):
        self.board = board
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
                        "board": profile["board"], "device": profile["device"],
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

    def work_order(self, order, fault=None):
        self.args.case = self.args.expect = None
        self.args.work_order = order
        boot = self.base / "boot-partition.bin"
        parts = hil.board_config.read_toml(self.board)["partitions"]
        factory_bytes = (self.factory / "factory.bin").read_bytes()
        boot.write_bytes(factory_bytes[:parts["boot"][1]])
        start = parts["primary"][0]
        segments = json.loads((self.factory / "factory.json").read_text())["segments"]
        size = next(s["size"] for s in segments if s["partition"] == "primary")
        boot.with_suffix(".factory.ufi").write_bytes(factory_bytes[start:start + size])
        self.station["adapter"].append(str(boot))
        if fault:
            self.station["adapter"].append(fault)

    def test_direct_repair_requires_another_confirmed_transaction_and_source_evidence(self):
        self.work_order("direct-rescue-reinstall")
        self.launch()
        report = json.loads((self.args.out / "result.json").read_text())
        self.assertEqual(report["physical_hil"], "not_executed")
        self.assertEqual(report["case_result"], "model_checked")
        self.assertEqual(report["uart"]["final"]["phase"], "RECOVERY")
        self.assertEqual(report["uart"]["repair"]["confirmed_manifest_digest"], report["run"]["old_manifest"])
        self.assertNotEqual(report["uart"]["repair"]["transaction"], report["run"]["transaction"])
        self.assertEqual(report["reset"]["rcc_csr_address"], 0x40021024)
        for name in ("boot-before.bin", "boot-after.bin", "primary-final.ufi",
                     "rcc-csr-before.bin", "rcc-csr-restart.bin"):
            self.assertIn(name, report["evidence_sha256"])

    def test_repair_requires_a_fresh_uint64_transaction_before_accessing_station(self):
        self.work_order("direct-rescue-reinstall")
        self.args.transaction = 2**64 - 1
        with self.assertRaisesRegex(ValueError, "later transaction"):
            self.launch()
        self.assertFalse(self.args.out.exists())

    def test_work_order_catches_protected_padding_stale_reset_and_replayed_repair(self):
        self.work_order("direct-rescue-reinstall")
        for injection, reason in (("tail-changed", "protected"), ("wrong-primary", "primary readback"),
                                  ("wrong-sector", "trigger address"), ("wrong-operation", "trigger operation"),
                                  ("stale-reset", "reset flag"),
                                  ("same-repair", "repair"), ("old-station", "protected")):
            with self.subTest(injection=injection):
                self.station["adapter"] = self.station["adapter"][:4] + [injection]
                self.args.out = self.base / injection
                with self.assertRaisesRegex(ValueError, reason):
                    self.launch()
                report = json.loads((self.args.out / "result.json").read_text())
                self.assertEqual(report["case_result"], "incomplete")
                self.assertEqual(report["physical_hil"], "not_executed")
                if injection == "old-station":
                    self.assertFalse((self.args.out / "capture.json").exists())

    def test_download_work_order_requires_interior_window_and_reopened_download(self):
        self.work_order("download-checkpoint", "lost-download")
        with self.assertRaisesRegex(ValueError, "phase or checkpoint"):
            self.launch()

    def test_swap_trigger_accepts_ready_plus_matching_wire_activation_on_fast_board(self):
        self.base = self.base / "f407"
        self.base.mkdir()
        self.configure(ROOT / "boards/stm32f407g-disc1/board.toml")
        self.work_order("swap-save")
        self.launch()
        report = json.loads((self.args.out / "result.json").read_text())
        self.assertEqual(report["physical_hil"], "not_executed")
        self.assertEqual(report["trigger_address"], 0x080e0000)
        self.assertEqual(report["reset"]["rcc_csr_address"], 0x40023874)
        self.assertIn("activate.rx.bin", report["evidence_sha256"])
        self.station["adapter"].append("wrong-activate")
        self.args.out = self.base / "mismatch"
        with self.assertRaisesRegex(ValueError, "ACTIVATE"):
            self.launch()

    def test_trial_rollback_restores_the_old_f407_image_and_its_exact_confirmed_floor(self):
        self.base = self.base / "f407"
        self.base.mkdir()
        self.configure(ROOT / "boards/stm32f407g-disc1/board.toml")
        self.work_order("swap-restore-old")
        self.launch()
        report = json.loads((self.args.out / "result.json").read_text())
        self.assertEqual(report["physical_hil"], "not_executed")
        self.assertEqual(report["uart"]["final"]["last_result"], "ROLLED_BACK")
        self.assertEqual(report["evidence_sha256"]["primary-final.ufi"], report["run"]["old_sha256"])
        self.station["adapter"].append("lowered-floor")
        self.args.out = self.base / "mismatch"
        with self.assertRaisesRegex(ValueError, "factory floor"):
            self.launch()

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
            orders = {o["id"]: o for o in result["work_orders"]}
            self.assertIn("state-marker", orders)
            self.assertEqual(result["uart"]["baud"], 115200)
            if board.name == "two-stage.toml":
                self.assertEqual(result["ranges"]["root_floor"], [0x08010000, 0x10000])
                self.assertIn("stage1-reject", orders)
                self.assertIn("stage1-floor", orders)
                self.assertNotIn("download-checkpoint", orders)
            elif result["strategy"] == "swap":
                self.assertEqual(result["ranges"]["scratch"], [0x080e0000, 0x20000])
                self.assertIn("swap-restore-old", orders)
                self.assertEqual({orders[k]["regions"][0] for k in ("swap-save", "swap-install", "swap-restore")},
                                 {"scratch", "primary", "secondary"})
            else:
                self.assertEqual(result["ranges"]["primary"], [0x08010800, 0xf800])
                self.assertIn("direct-rescue-reinstall", orders)
                self.assertEqual(orders["download-checkpoint"]["address_windows"], [[0x08010c00, 1024]])
                self.assertEqual(orders["state-marker"]["address_windows"], [[0x08010214, 4], [0x08010614, 4]])
                self.assertEqual(orders["direct-rescue-reinstall"]["address_windows"], [[0x08010a00, 0xf600]])


if __name__ == "__main__":
    if "--model" in sys.argv:
        print(json.dumps(station_response(json.load(sys.stdin), sys.argv[-1] if len(sys.argv) > 2 else None)))
    else:
        unittest.main()
