"""Public board layout, generation and factory bundle contracts."""
import copy
import json
import sys
import struct
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "config"))
import board_config as board
import factory


PUBLIC_KEY = bytes.fromhex(
    "046b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296"
    "4fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5"
)


class LayoutTest(unittest.TestCase):
    def setUp(self):
        self.model = board.read_toml(ROOT / "boards/stm32f407g-disc1/board.toml")
        self.facts = board.read_toml(ROOT / "ports/vendor/stm32/devices/stm32f407vgt6.toml")

    def test_geometry_and_link_target(self):
        profile = board.validate(self.model, self.facts)
        self.assertEqual(profile["total_flash"], 1048576)
        self.assertEqual(profile["addresses"]["primary"], 0x08060200)
        self.assertEqual(profile["addresses"]["secondary"], 0x08060200)

    def test_erase_holes_and_overlap_rejected(self):
        for name, extent in [("state0", [0x20000, 4096]),
                             ("primary", [0x40000, 0x40000]),
                             ("primary", [0xe0000, 0x40000]),
                             ("primary", [0x60000, 0])]:
            with self.subTest(extent=extent):
                cfg = copy.deepcopy(self.model)
                cfg["partitions"][name] = extent
                with self.assertRaises(ValueError):
                    board.validate(cfg, self.facts)

    def test_xip_uses_separate_link_addresses(self):
        self.model["strategy"] = "xip"
        prof = board.validate(self.model, self.facts)
        self.assertEqual(prof["addresses"]["secondary"], 0x080a0200)

    def test_schema_refuses_unknown_flag_and_signed_size(self):
        for key, value in [("envelope_size", 513), ("product_id", -1),
                           ("max_attempts", False), ("can_fd", True)]:
            with self.subTest(key=key):
                cfg = copy.deepcopy(self.model)
                cfg[key] = value
                with self.assertRaises(ValueError):
                    board.validate(cfg, self.facts)

    def test_swap_requires_matching_sector_sequences(self):
        self.model["partitions"]["secondary"] = [0xa0000, 0x20000]
        with self.assertRaises(ValueError):
            board.validate(self.model, self.facts)

    def test_signed_vector_bounds_and_thumb_instruction_length(self):
        address = 0x08010200
        profile = {"sram_base": 0x20000000, "sram_size": 16384}
        vectors = struct.pack("<4I", 0x20002000, address + 17, address + 17, address + 17)
        factory.check_vectors(vectors + bytes.fromhex("00bf"), address, profile)
        for suffix in (b"\x00", bytes.fromhex("00f0"), bytes.fromhex("00f000")):
            with self.subTest(suffix=suffix), self.assertRaises(ValueError):
                factory.check_vectors(vectors + suffix, address, profile)
        factory.check_vectors(vectors + bytes.fromhex("00f00080"), address, profile)
        bad_nmi = bytearray(vectors + bytes.fromhex("00bf"))
        bad_nmi[8:12] = (address + 64).to_bytes(4, "little")
        with self.assertRaises(ValueError):
            factory.check_vectors(bad_nmi, address, profile)

    def test_all_shipped_profiles_generate(self):
        for path in sorted((ROOT / "boards").glob("*/*.toml")):
            with self.subTest(profile=path), tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp)
                args = (PUBLIC_KEY[:33] + bytes.fromhex(
                    "b01cbd1c01e58065711814b583f061e9d431cca994cea1313449bf97c840ae0a"), 9
                ) if path.name == "two-stage.toml" else ()
                board.generate(path, out, PUBLIC_KEY, 1, *args)
                profile = json.loads((out / "host.json").read_text())
                self.assertEqual(profile["board"], path.parent.name)
                for member in ("board_config.h", "board_config.c", "boot.ld", "app.ld"):
                    self.assertTrue((out / member).is_file())
                if path.name == "two-stage.toml":
                    self.assertTrue((out / "stage1b.ld").is_file())

if __name__ == "__main__":
    unittest.main()
