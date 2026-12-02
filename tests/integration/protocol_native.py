"""Drive the installed wire contract against an actual file-backed C device."""
import argparse
import os
from pathlib import Path
import pty
import socket
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "image"))
sys.path.insert(0, str(ROOT / "tools" / "update"))
import uff_image
import uff_update


class NativeProtocol(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        self.private = self.dir / "signing.pem"
        self.public = self.dir / "trusted.sec1"
        subprocess.run([sys.executable, str(ROOT / "tools/image/uff_image.py"), "keygen",
                        "--private", str(self.private), "--public", str(self.public)], check=True)
        self.first = self.sign("1.0.1+first", 3)
        self.second = self.sign("1.1.0-rc.3+second", 6)

    def sign(self, version, counter, product=1):
        payload = (bytes(range(256)) * 36) + version.encode("ascii")
        packed = uff_image.pack_image(self.private, payload, vendor=1, product=product,
                                      component=1, key_id=1, version=version, counter=counter,
                                      link_address=(1 << 64) - 1)
        path = self.dir / version
        path.write_bytes(packed)
        return path

    def args(self, strategy="copy", app="manual", *, maintenance=True, medium=None):
        path = self.dir / (medium or f"{strategy}.flash")
        args = [NATIVE, "--flash", str(path), "--public-key", str(self.public),
                "--strategy", strategy, "--self-test", app]
        return args + (["--maintenance"] if maintenance else [])

    def device(self, *args, **kwargs):
        return uff_update.open_client(command=self.args(*args, **kwargs), timeout=5)

    def install(self, client, image):
        ready = client.prepare(image)
        self.assertEqual(ready["phase"], "READY")
        self.assertNotEqual(client.last_result()["result"], "CONFIRMED")
        client.activate(ready["transaction"])
        client.reboot(ready["transaction"])

    def test_all_four_strategies_confirm_and_persist_across_processes(self):
        identity = uff_image.inspect_image(self.first.read_bytes())
        for strategy in ("direct", "copy", "swap", "xip"):
            with self.subTest(strategy=strategy):
                with self.device(strategy, "pass") as client:
                    self.assertEqual(client.capabilities()["strategy"], strategy.upper())
                    self.assertEqual(client.slot_info("primary")["size"], 65536)
                    self.install(client, self.first)
                    self.assertEqual(client.last_result()["result"], "CONFIRMED")
                with self.device(strategy) as client:
                    self.assertEqual(client.query_image()["manifest_digest"], identity["manifest_digest"])
                    self.assertEqual(client.status()["phase"], "IDLE")
                    self.assertEqual(client.status()["security_floor"], 3)
                    self.assertEqual(client.query_image()["version"], "1.0.1+first")

    def test_resume_committed_sector_after_process_loss_and_reject_conflicts(self):
        raw = self.first.read_bytes()
        with self.device() as client:
            client.begin(10, raw[:512])
            for offset in range(0, 4096, 1024):
                client.write(10, offset, raw[offset:offset + 1024])
            self.assertEqual(client.write(10, 4096, raw[4096:4603]),
                             {"received": 4603, "committed": 4096})
            client.write(10, 4096, raw[4096:4603])
            with self.assertRaises(uff_update.DeviceError) as changed:
                client.write(10, 4096, b"x")
            self.assertEqual(changed.exception.status, -15)
            with self.assertRaises(uff_update.DeviceError):
                client.write(10, 7000, b"next")
        with self.device() as client:
            self.assertEqual(client.status()["received"], 4096)
            with self.assertRaises(uff_update.DeviceError) as changed:
                client.prepare(self.second)
            self.assertEqual(changed.exception.status, -15)
            self.assertEqual(client.prepare(self.first)["phase"], "READY")
            client.abort(10)
            client.abort(10)
            self.assertEqual(client.last_result(), {"transaction": 10, "result": "ABORTED"})

    def test_reject_untrusted_manifest_before_direct_erase_and_prevent_downgrade(self):
        with self.device("direct", "pass") as client:
            self.install(client, self.first)
            self.assertEqual(client.last_result()["result"], "CONFIRMED")
            before = (self.dir / "direct.flash").read_bytes()
            raw = bytearray(self.second.read_bytes()[:512])
            raw[-1] ^= 1
            for envelope, code in ((raw, -10), (self.sign("3.0.0", 6, product=2).read_bytes()[:512], -11),
                                   (self.sign("4.0.0", 1).read_bytes()[:512], -12)):
                with self.assertRaises(uff_update.DeviceError) as denied:
                    client.begin(2, bytes(envelope))
                self.assertEqual(denied.exception.status, code)
                self.assertEqual((self.dir / "direct.flash").read_bytes(), before)
            self.assertEqual(client.query_image()["version"], "1.0.1+first")
        with self.device("direct", maintenance=False) as client:
            self.assertEqual(client.device_info()["component_id"], 1)
            with self.assertRaises(uff_update.DeviceError) as denied:
                client.reboot()
            self.assertEqual(denied.exception.status, -4)

    def test_corrupt_payload_never_reaches_ready_and_prior_confirmation_survives(self):
        with self.device("copy", "pass") as client:
            self.install(client, self.first)
            raw = bytearray(self.second.read_bytes())
            raw[-1] ^= 4
            bad = self.dir / "bad.ufi"
            bad.write_bytes(raw)
            with self.assertRaises(uff_update.DeviceError) as error:
                client.prepare(bad)
            self.assertIn(error.exception.status, (-9, -10))
            self.assertEqual(client.status()["phase"], "DOWNLOADING")
            self.assertEqual(client.query_image()["version"], "1.0.1+first")
            with self.assertRaises(uff_update.DeviceError):
                client.activate()

    def test_unconfirmed_trials_revert_or_enter_rescue_on_budget(self):
        for strategy in ("direct", "copy", "swap", "xip"):
            with self.subTest(strategy=strategy):
                with self.device(strategy, "pass") as client:
                    self.install(client, self.first)
                with self.device(strategy) as client:
                    self.install(client, self.second)
                    self.assertEqual(client.status()["attempts"], 1)
                    # A delayed retry of the activation reset may not debit a second trial.
                    client.reboot()
                    self.assertEqual(client.status()["attempts"], 1)
                for attempt in range(2, 4):
                    # A fresh Native process simulates an independent watchdog reset.
                    with self.device(strategy) as client:
                        state = client.status()
                        self.assertEqual((state["phase"], state["attempts"], state["security_floor"]),
                                         ("TRIAL", attempt, 3))
                with self.device(strategy) as client:
                    if strategy in ("swap", "xip"):
                        self.assertEqual(client.last_result()["result"], "ROLLED_BACK")
                        self.assertEqual(client.query_image()["version"], "1.0.1+first")
                    else:
                        self.assertEqual(client.status()["phase"], "RECOVERY")
                        self.assertEqual(client.last_result()["result"], "FAILED")
                        with self.assertRaises(uff_update.DeviceError) as missing:
                            client.query_image()
                        self.assertEqual(missing.exception.status, -6)
                        self.assertEqual(client.prepare(self.second)["phase"], "READY")

    def test_exclusive_flash_and_truncated_existing_file(self):
        with self.device() as owner:
            self.assertEqual(owner.status()["phase"], "IDLE")
            conflict = subprocess.run(self.args(), input=b"", capture_output=True)
            self.assertNotEqual(conflict.returncode, 0)
            self.assertIn(b"-15", conflict.stderr)
        damaged = self.dir / "truncated.flash"
        damaged.write_bytes(b"original evidence")
        result = subprocess.run(self.args(medium=damaged.name), input=b"", capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"-9", result.stderr)
        self.assertEqual(damaged.read_bytes(), b"original evidence")

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux CAN frame ABI")
    def test_socketcan_classic_and_fd_device_wire_on_datagram_sockets(self):
        for mtu in (8, 64):
            with self.subTest(mtu=mtu):
                host, device = socket.socketpair(socket.AF_UNIX, socket.SOCK_DGRAM)
                with host, device:
                    command = self.args(app="pass", medium=f"can{mtu}.flash") + [
                        "--can-socket-fd", str(device.fileno()), "--mtu", str(mtu)]
                    child = subprocess.Popen(command, pass_fds=(device.fileno(),))
                    try:
                        client = uff_update.Client(uff_update.CanTransport(host, 0x601, 0x581, mtu), 5)
                        self.install(client, self.first)
                        self.assertEqual(client.query_image()["version"], "1.0.1+first")
                    finally:
                        child.terminate()
                        child.wait(timeout=3)

    def test_application_download_into_inactive_slot_is_independently_verified(self):
        with self.device("xip", "pass") as client:
            self.install(client, self.first)
            self.assertEqual(client.last_result()["result"], "CONFIRMED")
        tampered = self.dir / "bad-ota.ufi"
        raw = bytearray(self.second.read_bytes())
        raw[-1] ^= 1
        tampered.write_bytes(raw)
        bad = subprocess.run(self.args("xip") + ["--app-ota", str(tampered)],
                             input=b"", capture_output=True)
        self.assertNotEqual(bad.returncode, 0)
        with self.device("xip") as client:
            self.assertEqual(client.query_image()["version"], "1.0.1+first")
            self.assertEqual(client.status()["phase"], "IDLE")
        with uff_update.open_client(command=self.args("xip", "pass") + [
                "--app-ota", str(self.second)]) as client:
            self.assertEqual(client.status()["phase"], "READY")
            client.activate()
            client.reboot()
            self.assertEqual(client.query_image()["version"], "1.1.0-rc.3+second")

    def test_tcp_loopback_with_binary_service_and_local_application_confirmation(self):
        errors = []
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen(1)
            listener.settimeout(5)
            def bridge():
                try:
                    with listener.accept()[0] as conn:
                        subprocess.run(self.args(app="pass"), stdin=conn, stdout=conn,
                                       timeout=10, check=True)
                except Exception as exc:
                    errors.append(exc)
            worker = threading.Thread(target=bridge)
            worker.start()
            try:
                with uff_update.open_client(tcp=listener.getsockname()) as client:
                    self.install(client, self.first)
                    self.assertEqual(client.query_image()["version"], "1.0.1+first")
            finally:
                worker.join(timeout=12)
            self.assertFalse(worker.is_alive())
            self.assertEqual(errors, [])

    def test_uart_pty_is_interoperable_and_restores_line_settings(self):
        import termios
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        initial = termios.tcgetattr(slave)
        with uff_update.open_client(tty=os.ttyname(slave), timeout=3) as client:
            child = subprocess.Popen(self.args(app="pass"), stdin=master, stdout=master)
            try:
                self.install(client, self.first)
                self.assertEqual(client.status()["security_floor"], 3)
            finally:
                child.terminate()
                child.wait(timeout=3)
        self.assertEqual(termios.tcgetattr(slave), initial)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--native", required=True)
    args, rest = parser.parse_known_args()
    NATIVE = str(Path(args.native).resolve())
    unittest.main(argv=[__file__, *rest], verbosity=2)
