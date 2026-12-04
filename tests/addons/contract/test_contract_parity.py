"""Static parity checks between the API contract, backend, and WebUI.

These catch drift while the implementation is still in progress. They do not
prove runtime behavior; the backend host tests and router checklist do that.
"""

from __future__ import annotations

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
API_C = ROOT / "release" / "src" / "router" / "addon-manager" / "api.c"
JS = ROOT / "release" / "src" / "router" / "www" / "js" / "addons.js"
CONTRACT = ROOT / "docs" / "addons" / "api-contract.md"

REQUIRED_OPS = {
    "catalog.refresh",
    "install",
    "update",
    "remove",
    "rollback",
    "start",
    "stop",
    "restart",
    "job.cancel",
    "settings.set",
    "raw.install",
    "raw.update",
    "raw.remove",
    "external.manage",
    "external.unmanage",
    "pause_all",
    "resume_all",
    "state.reset",
    "entware.bootstrap",
    "entware.adopt",
    "entware.repair",
    "entware.remove",
    "advanced.enable",
    "advanced.disable",
    "diagnostics.export",
    "reauth",
}


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig")


class ContractParityTests(unittest.TestCase):
    def test_contract_lists_required_ops(self) -> None:
        text = read(CONTRACT)
        for op in REQUIRED_OPS:
            self.assertIn(f"`{op}`", text, f"contract missing {op}")

    def test_webui_mutation_ops_match_contract(self) -> None:
        text = read(JS)
        match = re.search(r"var MUTATION_OPS = \{(.*?)\};", text, re.S)
        self.assertIsNotNone(match)
        ops = set(re.findall(r'"([a-z][a-z0-9_.]+)"\s*:', match.group(1)))
        missing = REQUIRED_OPS - ops
        self.assertFalse(missing, f"WebUI missing mutation ops: {sorted(missing)}")

    def test_backend_implements_contract_ops(self) -> None:
        text = read(API_C)
        discovered = set(re.findall(r'strcmp\(op,\s*"([a-z][a-z0-9_.]+)"\)', text))
        missing = REQUIRED_OPS - discovered
        self.assertFalse(missing, f"backend missing ops: {sorted(missing)}")

    def test_webui_read_hooks_are_named_in_contract(self) -> None:
        js = read(JS)
        contract = read(CONTRACT)
        hooks = set(re.findall(r'"(addons_[a-z_]+)"', js))
        self.assertTrue(hooks)
        for hook in hooks:
            self.assertIn(hook, contract, f"contract missing read hook {hook}")


if __name__ == "__main__":
    unittest.main()
