"""Revocation feed tests (catalog-schema.md §16)."""

from __future__ import annotations

import copy
import unittest

try:
    from . import helpers
    from .helpers import canonical, fixture, validate
except ImportError:
    import helpers
    from helpers import canonical, fixture, validate


class RevocationValidationTests(helpers.CatalogTestCase):
    def setUp(self) -> None:
        self.index = fixture.build_valid_index()
        self.feed = fixture.build_valid_revocations(self.index)

    def validate(self, document=None, **kwargs):
        kwargs.setdefault("catalog", None)
        return helpers.validate_revocations(document or self.feed, **kwargs)

    def test_valid_revocation_feed(self) -> None:
        self.assert_no_errors(self.validate())

    def test_feed_requires_signature(self) -> None:
        document = copy.deepcopy(self.feed)
        document.pop("signature")
        self.assert_has_error(self.validate(document), "E_SIGNATURE_REQUIRED")

    def test_feed_expired(self) -> None:
        document = fixture.build_valid_revocations(
            generated="2026-10-01T00:00:00Z",
            expires="2026-10-31T00:00:00Z",
        )
        self.assert_has_error(self.validate(document), "E_EXPIRED")

    def test_feed_expiry_window(self) -> None:
        document = fixture.build_valid_revocations(
            generated="2026-12-03T12:00:00Z",
            expires="2027-04-03T12:00:00Z",
        )
        self.assert_has_error(self.validate(document), "E_EXPIRES")

    def test_feed_line_mismatch(self) -> None:
        document = fixture.build_valid_revocations(line="3004")
        self.assert_has_error(self.validate(document), "E_LINE")

    def test_feed_serial_rollback(self) -> None:
        errors = helpers.validate_revocations(
            self.feed, stored_serial=89
        )
        self.assert_has_error(errors, "E_ROLLBACK")

    def test_feed_serial_equal_equivocation(self) -> None:
        errors = helpers.validate_revocations(
            self.feed,
            stored_serial=88,
            stored_sha256="0" * 64,
        )
        self.assert_has_error(errors, "E_EQUIVOCATION")

    def test_action_must_be_at_least_severity_default(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["severity"] = "critical"
        document["revocations"][0]["action"] = "warn"
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_REVOCATION", path_prefix="$.revocations[0].action")

    def test_high_severity_default(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["severity"] = "high"
        document["revocations"][0]["action"] = "warn"
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_REVOCATION")

    def test_cve_format(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["cve"] = "cve-2026-00000"
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_FORMAT", path_prefix="$.revocations[0].cve")

    def test_versions_wildcard_must_be_alone(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["versions"] = ["*", "4.0.6"]
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_ENUM")

    def test_duplicate_revocation_coverage(self) -> None:
        document = copy.deepcopy(self.feed)
        duplicate = copy.deepcopy(document["revocations"][0])
        document["revocations"].append(duplicate)
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_DUPLICATE")

    def test_wildcard_overlap_rejected(self) -> None:
        document = copy.deepcopy(self.feed)
        wildcard = copy.deepcopy(document["revocations"][0])
        wildcard["versions"] = ["*"]
        document["revocations"].append(wildcard)
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_DUPLICATE")

    def test_publisher_must_match_catalog(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["publisher"] = "Other"
        fixture.resign_revocations(document)
        self.assert_has_error(
            self.validate(document, catalog={"merlin.transmission": fixture.addon_document(self.index)}),
            "E_REVOCATION",
            path_prefix="$.revocations[0].publisher",
        )

    def test_fixed_in_must_exist_or_be_newer(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["fixed_in"] = "4.0.5"
        fixture.resign_revocations(document)
        self.assert_has_error(
            self.validate(document, catalog={"merlin.transmission": fixture.addon_document(self.index)}),
            "E_REVOCATION",
            path_prefix="$.revocations[0].fixed_in",
        )

    def test_fixed_in_newer_is_accepted(self) -> None:
        self.assert_no_errors(
            self.validate(
                catalog={"merlin.transmission": fixture.addon_document(self.index)}
            )
        )

    def test_revocation_unknown_id_is_allowed(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["id"] = "someone.unknown-addon"
        fixture.resign_revocations(document)
        self.assert_no_errors(self.validate(document))

    def test_revocation_unknown_field(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["extra"] = True
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_UNKNOWN_FIELD")

    def test_revocation_signature_role_must_be_revocations(self) -> None:
        errors = helpers.validate_revocations(
            self.feed,
            trusted_keys=fixture.trusted_keys(role="index"),
        )
        self.assert_has_error(errors, "E_SIGNATURE_KEY_ROLE")

    def test_bad_summary_bounds(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["summary"] = "x" * 513
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_LIMIT")

    def test_bad_url_scheme(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"][0]["url"] = "http://catalog.asuswrt-merlin.net/a"
        fixture.resign_revocations(document)
        self.assert_has_error(self.validate(document), "E_URL")

    def test_empty_revocation_array_allowed(self) -> None:
        document = copy.deepcopy(self.feed)
        document["revocations"] = []
        fixture.resign_revocations(document)
        self.assert_no_errors(self.validate(document))

    def test_duplicate_keys_rejected_by_parser(self) -> None:
        text = canonical.dumps(self.feed)
        duplicate = ("{" + '"schema":1,' + text[1:]).encode("utf-8")
        with self.assertRaises(canonical.CanonicalJSONError):
            canonical.loads(duplicate)

    def test_no_trusted_keys_rejected(self) -> None:
        errors = helpers.validate_revocations(
            self.feed, trusted_keys=None, require_trusted_keys=True
        )
        self.assert_has_error(errors, "E_SIGNATURE_UNTRUSTED_KEY")


if __name__ == "__main__":
    unittest.main()
