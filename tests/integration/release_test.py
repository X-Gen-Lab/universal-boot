"""End-to-end authenticated fleet release using separate persistent native MCUs."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools" / "image"), str(ROOT / "tools" / "update")]

from uff_image import keygen, pack_image
from uff_release import canonical, decode_json

NATIVE = None


class ReleaseIntegration(unittest.TestCase):
    def test_host_uses_verified_dependency_order_and_waits_for_application(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            launcher = [sys.executable]
            environment = dict(os.environ)
            environment["PYTHONPATH"] = os.pathsep.join(sys.path[0:2])
            for key in ("image", "release"):
                keygen(directory / (key + ".pem"), directory / (key + ".sec1"))
            site = {"fleet": "robot", "release_keys": {"17": {
                "public": "release.sec1", "revoked": False}}, "targets": {}}
            spec = {"fleet": "robot", "version": "2.3.0", "sequence": 8, "components": []}
            interlock = directory / "safety.py"
            log = directory / "interlock.log"
            interlock.write_text("import sys\nfrom pathlib import Path\n"
                                 "with Path(sys.argv[1]).open('a') as f:\n"
                                 "    f.write(' '.join(sys.argv[2:])+'\\n')\n")
            site["interlock"] = [*launcher, str(interlock), str(log)]
            for name, component, version, deps in (("chassis", 12, "2.0.1", {"power": ">=1.4.0"}),
                                                   ("power", 11, "1.4.0+site.2", {})):
                image = pack_image(directory / "image.pem", bytes([component]) * 2500,
                                   vendor=1, product=1, component=component, version=version,
                                   key_id=1, counter=3, link_address=(1 << 64) - 1)
                (directory / (name + ".ufi")).write_bytes(image)
                spec["components"].append({"name": name, "image": name + ".ufi",
                                           "encoding": {"compression": "zlib"}, "requires": deps})
                site["targets"][name] = {
                    "vendor_id": 1, "product_id": 1, "component_id": component,
                    "keys": {"1": {"public": "image.sec1", "revoked": False}},
                    "connection": {"command": [str(NATIVE), "--flash", str(directory / (name + ".nor")),
                        "--public-key", str(directory / "image.sec1"), "--maintenance",
                        "--strategy", "copy", "--component", str(component), "--self-test",
                        "manual" if name == "power" else "pass"]}}
            site_path, spec_path = directory / "site.json", directory / "spec.json"
            bundle, state = directory / "robot.ufr", directory / "fleet-state.json"
            site_path.write_bytes(canonical(site))
            spec_path.write_bytes(canonical(spec))

            def execute(module, *args, expected=0):
                result = subprocess.run([*launcher, "-m", module, *map(str, args)],
                                        cwd=directory, env=environment,
                                        capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout

            execute("uff_release", "build", "--spec", spec_path, "--deployment", site_path,
                    "--key-id", 17, "--private", directory / "release.pem", "--output", bundle)
            execute("uff_release", "verify", "--deployment", site_path, bundle)
            args = (bundle, "--deployment", site_path, "--state", state)
            self.assertIn("HELD", execute("uff_fleet", *args, expected=3))
            snapshot = decode_json(state.read_bytes())
            self.assertEqual(snapshot["nodes"]["power"]["stage"], "WAITING")
            self.assertEqual(snapshot["nodes"]["chassis"]["stage"], "PREPARED")
            self.assertNotIn("release ", log.read_text())

            # Change only the native APP self-test harness. A new process starts
            # against the same NOR and the APP (not the fleet protocol) confirms.
            site["targets"]["power"]["connection"]["command"][-1] = "pass"
            site_path.write_bytes(canonical(site))
            self.assertIn("CONFIRMED", execute("uff_fleet", *args))
            snapshot = decode_json(state.read_bytes())
            self.assertEqual(snapshot["phase"], "COMPLETE")
            self.assertEqual({n["stage"] for n in snapshot["nodes"].values()}, {"CONFIRMED"})
            self.assertEqual(log.read_text().count("release robot "), 1)

            # Exact replay can retrieve the durable receipt with no further
            # device action. A different, older signed rollout is refused.
            self.assertIn("CONFIRMED", execute("uff_fleet", *args))
            self.assertEqual(log.read_text().count("release robot "), 1)
            spec["sequence"] = 7
            spec_path.write_bytes(canonical(spec))
            execute("uff_release", "build", "--spec", spec_path, "--deployment", site_path,
                    "--key-id", 17, "--private", directory / "release.pem", "--output", bundle)
            execute("uff_fleet", *args, expected=1)
            self.assertEqual(log.read_text().count("release robot "), 1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--native", required=True, type=Path)
    args = parser.parse_args()
    NATIVE = args.native.resolve(strict=True)
    unittest.main(argv=[sys.argv[0]])
