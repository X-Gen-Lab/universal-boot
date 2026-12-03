"""Regression for an older qualification receipt read by a newer device."""

from copy import deepcopy
import json
from pathlib import Path
import unittest

from compatibility_matrix import compare_recoveries


RECEIPT = Path(__file__).resolve().parents[1] / "fixtures/recovery/rc2-readback.json"


class RetainedRecovery(unittest.TestCase):
    def setUp(self):
        self.previous = json.loads(RECEIPT.read_text())
        self.reader = "1.0.0-rc.3+test"
        self.current = deepcopy(self.previous["recoveries"])
        for row in self.current:
            row["boot_version"] = self.reader

    def test_new_reader_replays_the_original_receipt(self):
        compare_recoveries(self.previous, self.current, self.reader)
        self.assertEqual(self.previous, json.loads(RECEIPT.read_text()))

    def test_both_device_versions_must_match_their_inputs(self):
        for source in ("historical", "current"):
            with self.subTest(source=source):
                history, observed = deepcopy(self.previous), deepcopy(self.current)
                rows = history["recoveries"] if source == "historical" else observed
                rows[0]["boot_version"] = "0.0.0"
                with self.assertRaisesRegex(ValueError, "SemVer"):
                    compare_recoveries(history, observed, self.reader)

    def test_changed_transition_or_missing_checkpoint_is_rejected(self):
        observed = deepcopy(self.current)
        observed[0]["after_restart"]["committed"] += 1
        for rows in (observed, self.current[:-1], list(reversed(self.current))):
            with self.assertRaisesRegex(ValueError, "transitions"):
                compare_recoveries(self.previous, rows, self.reader)


if __name__ == "__main__":
    unittest.main()
