import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from fleet_build import inspect_build_version


class FleetBuildVersionTest(unittest.TestCase):
    def test_expected_commit(self):
        firmware = b"\xE9CrossPoint-ESP32-2.1.0-dev-detached-4c36e7c\0other data"
        inspect_build_version(firmware, "2.1.0", "4c36e7c")

    def test_rejects_stale_firmware(self):
        firmware = b"\xE9CrossPoint-ESP32-2.1.0-dev-detached-6b86823\0"
        with self.assertRaisesRegex(ValueError, "2.1.0-dev-detached-4c36e7c"):
            inspect_build_version(firmware, "2.1.0", "4c36e7c")

    def test_rejects_partial_match(self):
        firmware = b"\xE9CrossPoint-ESP32-2.1.0-dev-detached-4c36e7c0\0"
        with self.assertRaises(ValueError):
            inspect_build_version(firmware, "2.1.0", "4c36e7c")
