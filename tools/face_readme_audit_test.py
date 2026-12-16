#!/usr/bin/env python3
#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
"""Regression checks for tools/face_readme_audit.py."""

from __future__ import annotations

import json
import http.client
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import face_readme_audit

HEADER = (
    "| Device | Codename | Vendor face service | Engine libraries |\n"
    "| --- | --- | --- | --- |\n"
)

DEVICES = {
    "vantage": {
        "branch": "user-17-WWV36HV-16-ST1.1-4548c-release-keys",
        "models": ["motorola signature"],
        "aidl": 4,
    },
    "xpeng": {
        "branch": "user-12-S1RX32.50-13-ffb1b-release-keys",
        "models": ["moto g200 5G"],
        "aidl": None,
    },
}

ISV = "android.hardware.biometrics.face-service.face-isv"
SHIM = "android.hardware.biometrics.face@1.0-service.faceauth"
FACE3D = ["libFace3DTA.so", "libFace3D_hlos.so", "libface3d_dev.so"]


class AuditTest(unittest.TestCase):
    def audit(
        self,
        row: str,
        face_services: dict[str, list[str]] | None = None,
        extra: str = "",
        face_libraries: dict[str, list[str]] | None = None,
        trees: list[str] | None = None,
    ) -> list[str]:
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            readme = root / "README.md"
            evidence = root / "evidence.json"
            device_dir = root / "device/motorola"
            # By default the fixture has a tree for the row's own codename, so
            # the tree check only fails in the tests that ask for it.
            cells = [cell.strip() for cell in row.strip().strip("|").split("|")]
            if trees is None:
                trees = [cells[1].strip("`")] if len(cells) > 1 else []
            for name in trees:
                if name:
                    (device_dir / name).mkdir(parents=True)
            readme.write_text(HEADER + row + "\n" + extra)
            evidence.write_text(
                json.dumps(
                    {
                        "devices": DEVICES,
                        "face_services": face_services or {},
                        "face_libraries": (
                            face_libraries
                            if face_libraries is not None
                            else {codename: [] for codename in DEVICES}
                        ),
                    }
                )
            )
            return face_readme_audit.audit(readme, evidence, device_dir)

    def test_face_isv_without_aidl_label_fails(self):
        failures = self.audit(
            "| motorola signature | vantage "
            "| `face-service.face-isv` | none |",
            {"vantage": [ISV]},
        )
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("no (AIDL N) label", failures[0])

    def test_face_isv_with_matching_aidl_label_passes(self):
        failures = self.audit(
            "| motorola signature | vantage "
            "| `face-service.face-isv` (AIDL 4) | none |",
            {"vantage": [ISV]},
        )
        self.assertEqual(failures, [])

    def test_face_isv_with_wrong_aidl_label_fails(self):
        failures = self.audit(
            "| motorola signature | vantage "
            "| `face-service.face-isv` (AIDL 1) | none |",
            {"vantage": [ISV]},
        )
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("dump says 4", failures[0])

    def test_hidl_row_without_aidl_label_passes(self):
        failures = self.audit(
            "| moto g200 5G | xpeng | none | none |",
            {"xpeng": []},
        )
        self.assertEqual(failures, [])

    def test_wrong_model_fails(self):
        failures = self.audit("| moto edge 30 | xpeng | none | none |")
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("does not match dump models", failures[0])

    def test_service_absent_from_dump_fails(self):
        failures = self.audit(
            "| motorola signature | vantage "
            "| `face-service.face-isv` (AIDL 4) | none |",
            {"vantage": [SHIM]},
        )
        self.assertTrue(
            any("README service" in failure for failure in failures), failures
        )

    def test_partial_service_name_fails(self):
        failures = self.audit(
            "| motorola signature | vantage "
            "| `face@1.0-service.face` | none |",
            {"vantage": [SHIM]},
        )
        self.assertTrue(
            any("README service" in failure for failure in failures), failures
        )

    def test_service_in_dump_but_row_says_none_fails(self):
        failures = self.audit(
            "| moto g200 5G | xpeng | none in either Android 12 dump | none |",
            {"xpeng": [SHIM]},
        )
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("does not mention it", failures[0])

    def test_service_in_dump_but_row_is_silent_fails(self):
        failures = self.audit("| moto g200 5G | xpeng | | none |", {"xpeng": [SHIM]})
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("does not mention it", failures[0])

    def test_engine_libraries_in_both_directions_pass(self):
        failures = self.audit(
            "| motorola signature | vantage | `face-service.face-isv` (AIDL 4) "
            "| `libFace3DTA.so`, `libFace3D_hlos.so` |",
            {"vantage": [ISV]},
            face_libraries={"vantage": ["libFace3DTA.so", "libFace3D_hlos.so"]},
        )
        self.assertEqual(failures, [])

    def test_engine_library_absent_from_dump_fails(self):
        failures = self.audit(
            "| motorola signature | vantage | `face-service.face-isv` (AIDL 4) "
            "| `libFaceUnlock.so` |",
            {"vantage": [ISV]},
            face_libraries={"vantage": FACE3D},
        )
        self.assertTrue(
            any("README engine library" in failure for failure in failures),
            failures,
        )

    def test_engine_library_in_dump_but_cell_silent_fails(self):
        failures = self.audit(
            "| motorola signature | vantage | `face-service.face-isv` (AIDL 4) "
            "| none |",
            {"vantage": [ISV]},
            face_libraries={"vantage": FACE3D},
        )
        self.assertTrue(
            any("does not mention it" in failure for failure in failures), failures
        )

    def test_engine_library_names(self):
        # Every engine stack the dumps ship is recorded, whatever SoC it is for.
        for name in (
            "libFace3D_hlos.so",
            "libFace3DTA.so",
            "libface3d_dev.so",
            "libFaceUnlock.so",
            "libsprdfaceid.so",
            "libfaceid_ca.so",
            "libmegface.so",
            "libmegface-new.so",
            "libMegviiUnlock.so",
            "libarcsoft_faceid.so",
        ):
            self.assertTrue(
                face_readme_audit.ENGINE_LIBRARY_RE.match(name), name
            )
        # Camera detection, segmentation and beauty stages are not engines.
        for name in (
            "libmmcamera_faceproc.so",
            "libmmcamera_facedetection_lib.so",
            "libAncFaceDetect.so",
            "libfeature.face.so",
            "libFaceDetectCA.so",
            "libFaceDetectV3.so",
            "libfacealgapi.so",
            "libfaceanalyze_SDK.so",
            "libfacepose.so",
            "libsprdfacebeauty.so",
            "libfaceskinseg.so",
            "libfacerelight.so",
            "libvidhance_face_stabilizer.so",
        ):
            self.assertFalse(
                face_readme_audit.ENGINE_LIBRARY_RE.match(name), name
            )

    def test_faceunlock_service_is_recorded(self):
        # pokerp's Tinno HAL names its face service "faceunlock", not "face".
        name = "vendor.tinno.hardware.faceunlock@1.0-service"
        self.assertTrue(face_readme_audit.FACE_SERVICE_RE.match(name))
        self.assertFalse(
            face_readme_audit.FACE_SERVICE_RE.match("faceunlock.default.so")
        )
        failures = self.audit(
            "| motorola signature | vantage "
            "| `face-service.face-isv` (AIDL 4) | none |",
            {"vantage": [ISV], "pokerp": [name]},
        )
        self.assertEqual(failures, [])

    def test_tree_without_a_row_fails(self):
        # device/motorola is what this repository builds, so every tree there
        # needs a row even when its dump ships no face engine.
        failures = self.audit(
            "| moto g200 5G | xpeng | none | none |",
            {"xpeng": []},
            trees=["xpeng", "newdev"],
        )
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("newdev", failures[0])
        self.assertIn("no README row", failures[0])

    def test_common_and_hidden_trees_need_no_row(self):
        failures = self.audit(
            "| moto g200 5G | xpeng | none | none |",
            {"xpeng": []},
            trees=["xpeng", "sm7325-common", ".git"],
        )
        self.assertEqual(failures, [])

    def test_missing_device_dir_fails(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            readme = root / "README.md"
            readme.write_text(
                HEADER + "| moto g200 5G | xpeng | none | none |\n"
            )
            evidence = root / "evidence.json"
            evidence.write_text(
                json.dumps(
                    {
                        "devices": DEVICES,
                        "face_services": {"xpeng": []},
                        "face_libraries": {"xpeng": []},
                    }
                )
            )
            failures = face_readme_audit.audit(
                readme, evidence, root / "no-such-device-dir"
            )
        self.assertEqual(len(failures), 1, failures)
        self.assertIn("not found", failures[0])

    def test_untabulated_dump_is_ignored(self):
        # Only devices this repository builds are documented; other dumps are
        # survey data, so their engines must not fail the audit.
        failures = self.audit(
            "| moto g200 5G | xpeng | none | none |",
            {"xpeng": [], "corfur": [SHIM], "pokerp": [SHIM]},
            face_libraries={"xpeng": [], "corfur": [], "pokerp": FACE3D},
        )
        self.assertEqual(failures, [])


class FetchTest(unittest.TestCase):
    def test_remote_disconnect_is_retried(self):
        # A dropped connection is transient: retry it instead of aborting a
        # refresh that has already spent minutes fetching dumps.
        dropped = http.client.RemoteDisconnected("Remote end closed connection")
        response = mock.MagicMock()
        response.__enter__.return_value.read.return_value = b"body"
        with mock.patch.object(
            face_readme_audit.urllib.request,
            "urlopen",
            side_effect=[dropped, dropped, response],
        ) as urlopen, mock.patch.object(face_readme_audit.time, "sleep") as sleep:
            self.assertEqual(
                face_readme_audit.fetch("https://example.invalid/x", timeout=1),
                "body",
            )
        self.assertEqual(urlopen.call_count, 3)
        self.assertEqual(sleep.call_count, 2)


if __name__ == "__main__":
    unittest.main()
