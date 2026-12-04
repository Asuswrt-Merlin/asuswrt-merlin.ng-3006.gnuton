"""Shared helpers for the add-on catalog tests.

Run from the repository root with::

    python3 -m unittest discover -s tests/addons/catalog -v

The tests are deliberately self-contained: no network, no pytest dependency,
and no router hardware.
"""

from __future__ import annotations

import sys
import unittest
from pathlib import Path
from typing import Any, Iterable

REPO_ROOT = Path(__file__).resolve().parents[3]
TOOLS_DIR = REPO_ROOT / "tools" / "addons"
for _path in (str(REPO_ROOT), str(TOOLS_DIR)):
    if _path not in sys.path:
        sys.path.insert(0, _path)

import catalog_canonical as canonical  # noqa: E402
import catalog_fixture as fixture  # noqa: E402
import catalog_validate as validate  # noqa: E402

NOW = fixture.FIXED_NOW


def validate_index(document: Any, **kwargs: Any) -> list[validate.ValidationError]:
    kwargs.setdefault("expected_channel", "stable")
    kwargs.setdefault("now", NOW)
    kwargs.setdefault("trusted_keys", fixture.trusted_keys())
    return validate.validate_index(document, **kwargs)


def validate_revocations(
    document: Any, **kwargs: Any
) -> list[validate.ValidationError]:
    kwargs.setdefault("expected_channel", "stable")
    kwargs.setdefault("now", NOW)
    kwargs.setdefault("trusted_keys", fixture.trusted_keys())
    return validate.validate_revocations(document, **kwargs)


def codes(errors: Iterable[validate.ValidationError]) -> list[str]:
    return [error.code for error in errors]


def paths(errors: Iterable[validate.ValidationError]) -> list[str]:
    return [error.path for error in errors]


class CatalogTestCase(unittest.TestCase):
    """Small assertion helpers with useful failure messages."""

    def assert_no_errors(self, errors: list[validate.ValidationError]) -> None:
        self.assertEqual(
            [],
            errors,
            "unexpected errors:\n"
            + "\n".join(
                f"  {error.code} {error.path}: {error.message}"
                for error in errors
            ),
        )

    def assert_has_error(
        self,
        errors: list[validate.ValidationError],
        code: str,
        *,
        path_prefix: str | None = None,
        message_contains: str | None = None,
    ) -> validate.ValidationError:
        for error in errors:
            if error.code != code:
                continue
            if path_prefix is not None and not error.path.startswith(path_prefix):
                continue
            if message_contains is not None and message_contains not in error.message:
                continue
            return error
        self.fail(
            f"expected error {code}"
            f"{' at ' + path_prefix if path_prefix else ''}"
            f"{' containing ' + repr(message_contains) if message_contains else ''}"
            "; got:\n"
            + "\n".join(
                f"  {error.code} {error.path}: {error.message}"
                for error in errors
            )
        )

    def mutate_index(self, index: dict[str, Any], mutation: Any) -> dict[str, Any]:
        mutation(index)
        return fixture.resign_index(index)
