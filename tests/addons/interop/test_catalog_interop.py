"""Cross-language catalog interoperability test.

The Python catalog tooling signs an index with the restricted canonical JSON
profile.  This test feeds that index to the C host daemon.  It catches
canonicalization, Ed25519 trust-store, and envelope drift between the two
implementations.

Skipped when the C host build has not been produced yet.
"""

from __future__ import annotations

import json
import os
import signal
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tools" / "addons"))

try:
    import catalog_fixture  # type: ignore
except Exception:  # pragma: no cover
    catalog_fixture = None


HOST_BIN = ROOT / "release" / "src" / "router" / "addon-manager" / "host" / "addon-manager"


def _wait_socket(path: Path, timeout: float = 5.0) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        if path.exists():
            return True
        time.sleep(0.05)
    return False


@unittest.skipUnless(catalog_fixture is not None, "catalog_fixture unavailable")
class CatalogInteropTests(unittest.TestCase):
    def setUp(self) -> None:
        if not HOST_BIN.is_file() or not os.access(HOST_BIN, os.X_OK):
            self.skipTest("C host daemon not built")
        self.tmp = Path(tempfile.mkdtemp(prefix="addons-interop-"))
        self.state = self.tmp / "state"
        self.storage = self.tmp / "storage"
        self.keys = self.tmp / "keys"
        self.sock = self.tmp / "manager.sock"
        self.state.mkdir()
        self.storage.mkdir()
        self.keys.mkdir()
        (self.keys / f"{catalog_fixture.TEST_KEY_ID}.pub").write_text(
            catalog_fixture.test_public_key_b64() + "\n", encoding="ascii"
        )
        self.daemon = None

    def tearDown(self) -> None:
        if self.daemon and self.daemon.poll() is None:
            self.daemon.send_signal(signal.SIGTERM)
            try:
                self.daemon.wait(timeout=3)
            except subprocess.TimeoutExpired:
                self.daemon.kill()
        if self.daemon:
            for stream in (self.daemon.stdout, self.daemon.stderr):
                try:
                    if stream:
                        stream.close()
                except OSError:
                    pass
        for child in self.tmp.rglob("*"):
            try:
                if child.is_file() or child.is_symlink():
                    child.unlink()
            except OSError:
                pass
        for child in sorted(self.tmp.rglob("*"), reverse=True):
            try:
                if child.is_dir():
                    child.rmdir()
            except OSError:
                pass
        try:
            self.tmp.rmdir()
        except OSError:
            pass

    def _run(self, *args: str, check: bool = False) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(HOST_BIN), *args],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=check,
        )

    def _start_daemon(self) -> None:
        self.daemon = subprocess.Popen(
            [
                str(HOST_BIN),
                "--root",
                str(self.state),
                "--storage",
                str(self.storage),
                "--socket",
                str(self.sock),
                "--trusted-key-dir",
                str(self.keys),
                "--daemon",
            ],
            cwd=ROOT,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
        )
        self.assertTrue(_wait_socket(self.sock), "daemon socket did not appear")

    def _refresh(self, index_path: Path) -> subprocess.CompletedProcess[str]:
        return self._run(
            "--root",
            str(self.state),
            "--storage",
            str(self.storage),
            "--socket",
            str(self.sock),
            "--trusted-key-dir",
            str(self.keys),
            "catalog.refresh",
            "--file",
            str(index_path),
        )

    def test_python_signed_index_verifies_in_c(self) -> None:
        index = catalog_fixture.build_valid_index()
        index_path = self.tmp / "index.json"
        index_path.write_text(
            json.dumps(index, separators=(",", ":"), sort_keys=True),
            encoding="utf-8",
        )
        self._start_daemon()
        result = self._refresh(index_path)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        cached = self.state / "catalog" / "3006" / "stable" / "index.json"
        self.assertTrue(cached.is_file(), "catalog was not committed")

    def test_tampered_python_index_is_rejected(self) -> None:
        index = catalog_fixture.build_valid_index()
        index["addons"][0]["summary"] = "tampered after signing"
        index_path = self.tmp / "index.json"
        index_path.write_text(
            json.dumps(index, separators=(",", ":"), sort_keys=True),
            encoding="utf-8",
        )
        self._start_daemon()
        result = self._refresh(index_path)
        self.assertNotEqual(result.returncode, 0, result.stdout)
        self.assertIn("E_SIGNATURE", result.stderr + result.stdout)


if __name__ == "__main__":
    unittest.main()
