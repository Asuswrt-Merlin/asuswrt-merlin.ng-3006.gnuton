"""CLI smoke tests (subprocesses, no network)."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

try:
    from . import helpers
    from .helpers import canonical, fixture
except ImportError:
    import helpers
    from helpers import canonical, fixture


class CliTests(helpers.CatalogTestCase):
    def run_tool(self, *args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [sys.executable, *args],
            cwd=str(cwd or helpers.REPO_ROOT),
            text=True,
            capture_output=True,
            check=False,
        )

    def test_validator_cli_structural_success(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "index.json"
            path.write_bytes(canonical.dumpb(fixture.build_valid_index()) + b"\n")
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_validate.py"),
                "index",
                str(path),
                "--channel",
                "stable",
                "--now",
                "2026-12-04T12:00:00Z",
                "--skip-signature",
                "--json",
            )
            self.assertEqual(0, result.returncode, result.stderr)
            payload = json.loads(result.stdout)
            self.assertTrue(payload["valid"])
            self.assertEqual([], payload["errors"])

    def test_validator_cli_reports_all_errors_with_paths(self) -> None:
        document = copy_index()
        document["addons"][0]["summary"] = "x" * 200
        document["addons"][0]["category"] = "bogus"
        fixture.resign_index(document)
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "index.json"
            path.write_bytes(canonical.dumpb(document) + b"\n")
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_validate.py"),
                "index",
                str(path),
                "--skip-signature",
                "--json",
            )
            self.assertEqual(1, result.returncode)
            payload = json.loads(result.stdout)
            self.assertFalse(payload["valid"])
            codes = {error["code"] for error in payload["errors"]}
            self.assertIn("E_LIMIT", codes)
            self.assertIn("E_ENUM", codes)
            paths = {error["path"] for error in payload["errors"]}
            self.assertIn("$.addons[0].summary", paths)
            self.assertIn("$.addons[0].category", paths)

    def test_validator_cli_rejects_duplicate_keys(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "index.json"
            path.write_bytes(fixture.duplicate_keys_bytes())
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_validate.py"),
                "index",
                str(path),
                "--skip-signature",
                "--json",
            )
            self.assertEqual(1, result.returncode)
            payload = json.loads(result.stdout)
            self.assertEqual("E_JSON", payload["errors"][0]["code"])
            self.assertEqual("$.schema", payload["errors"][0]["path"])

    def test_validator_cli_sidecar_disagreement(self) -> None:
        document = fixture.build_valid_index()
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "index.json"
            path.write_bytes(canonical.dumpb(document) + b"\n")
            sidecar = Path(str(path) + ".sig")
            import base64

            sidecar.write_text(
                base64.b64encode(bytes(64)).decode("ascii") + "\n",
                encoding="ascii",
            )
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_validate.py"),
                "index",
                str(path),
                "--skip-signature",
                "--json",
            )
            self.assertEqual(1, result.returncode)
            payload = json.loads(result.stdout)
            self.assertIn(
                "E_SIGNATURE_DISAGREEMENT",
                {error["code"] for error in payload["errors"]},
            )

    def test_sign_cli_round_trip(self) -> None:
        with tempfile.TemporaryDirectory() as directory:
            directory_path = Path(directory)
            key = directory_path / "test.pem"
            public = directory_path / "test.pub"
            source = directory_path / "index.json"
            signed = directory_path / "signed.json"
            sidecar = directory_path / "signed.json.sig"
            source.write_bytes(canonical.dumpb(fixture.build_valid_index()) + b"\n")

            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_sign.py"),
                "keygen",
                "--out",
                str(key),
                "--public-out",
                str(public),
            )
            self.assertEqual(0, result.returncode, result.stderr)

            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_sign.py"),
                "sign-index",
                "--in",
                str(source),
                "--out",
                str(signed),
                "--key",
                str(key),
                "--key-id",
                "cli-test-2026",
                "--sidecar",
                str(sidecar),
            )
            self.assertEqual(0, result.returncode, result.stderr)

            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_sign.py"),
                "verify-index",
                "--in",
                str(signed),
                "--public-key",
                str(public),
                "--key-id",
                "cli-test-2026",
                "--sig",
                str(sidecar),
                "--json",
            )
            self.assertEqual(0, result.returncode, result.stderr)
            payload = json.loads(result.stdout)
            self.assertTrue(payload["valid"])

    def test_sign_cli_artifact_round_trip(self) -> None:
        digest = "a" * 64
        with tempfile.TemporaryDirectory() as directory:
            directory_path = Path(directory)
            key = directory_path / "test.pem"
            public = directory_path / "test.pub"
            signature = directory_path / "artifact.sig"
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_sign.py"),
                "keygen",
                "--out",
                str(key),
                "--public-out",
                str(public),
            )
            self.assertEqual(0, result.returncode, result.stderr)
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_sign.py"),
                "sign-artifact",
                "--sha256",
                digest,
                "--key",
                str(key),
                "--out",
                str(signature),
            )
            self.assertEqual(0, result.returncode, result.stderr)
            result = self.run_tool(
                str(helpers.TOOLS_DIR / "catalog_sign.py"),
                "verify-artifact",
                "--sha256",
                digest,
                "--signature-file",
                str(signature),
                "--public-key",
                str(public),
                "--key-id",
                "cli-test-2026",
                "--json",
            )
            self.assertEqual(0, result.returncode, result.stderr)
            self.assertTrue(json.loads(result.stdout)["valid"])

    def test_sign_help_contains_offline_warning(self) -> None:
        result = self.run_tool(
            str(helpers.TOOLS_DIR / "catalog_sign.py"), "--help"
        )
        self.assertEqual(0, result.returncode)
        text = " ".join(result.stdout.split())
        self.assertIn("Production catalog signing is offline", text)
        self.assertIn("never be committed", text)
        self.assertIn("Do not wire", text)

    def test_validator_help_mentions_offline_keys(self) -> None:
        result = self.run_tool(
            str(helpers.TOOLS_DIR / "catalog_validate.py"), "--help"
        )
        self.assertEqual(0, result.returncode)
        self.assertIn("Signing keys are offline", result.stdout)


def copy_index():
    import copy

    return copy.deepcopy(fixture.build_valid_index())


if __name__ == "__main__":
    unittest.main()
