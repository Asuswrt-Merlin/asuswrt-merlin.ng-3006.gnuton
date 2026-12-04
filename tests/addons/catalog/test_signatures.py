"""Signature, trust-store, sidecar and artifact tests."""

from __future__ import annotations

import base64
import copy
import datetime as _dt
import unittest

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

try:
    from . import helpers
    from .helpers import canonical, fixture, validate
except ImportError:
    import helpers
    from helpers import canonical, fixture, validate


class SignatureTests(helpers.CatalogTestCase):
    def setUp(self) -> None:
        self.index = fixture.build_valid_index()

    def test_inline_index_signature_verifies(self) -> None:
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_no_errors(errors)

    def test_tampered_payload_fails(self) -> None:
        document = copy.deepcopy(self.index)
        document["addons"][0]["name"] = "Tampered"
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_INVALID")

    def test_artifact_signature_uses_raw_digest(self) -> None:
        digest_hex = fixture.version_document(self.index)["sha256"]
        signature = fixture.version_document(self.index)["signature"]
        errors = validate.verify_artifact_signature(
            digest_hex,
            signature,
            fixture.TEST_KEY_ID,
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_no_errors(errors)

    def test_artifact_signature_over_ascii_hex_is_rejected(self) -> None:
        digest_hex = fixture.version_document(self.index)["sha256"]
        # Sign the ASCII hex string instead of the raw 32 bytes.  This is the
        # classic domain/encoding mistake the schema requires us to catch.
        message = (
            canonical.domain_prefix(canonical.DOMAIN_ARTIFACT)
            + digest_hex.encode("ascii")
        )
        wrong = base64.b64encode(
            fixture.test_private_key().sign(message)
        ).decode("ascii")
        errors = validate.verify_artifact_signature(
            digest_hex,
            wrong,
            fixture.TEST_KEY_ID,
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_INVALID")

    def test_index_signature_does_not_verify_in_another_domain(self) -> None:
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_REVOCATIONS,
            role="revocations",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_INVALID")

    def test_untrusted_key_id_fails(self) -> None:
        document = copy.deepcopy(self.index)
        document["key_id"] = "unknown-key"
        # The key_id is signed, so also re-sign with the test key; the validator
        # must still refuse because the key id is not trusted.
        fixture.resign_index(document)
        document["key_id"] = "unknown-key"
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_UNTRUSTED_KEY")

    def test_wrong_role_fails(self) -> None:
        errors = validate.verify_artifact_signature(
            fixture.version_document(self.index)["sha256"],
            fixture.version_document(self.index)["signature"],
            fixture.TEST_KEY_ID,
            trusted_keys=fixture.trusted_keys(role="index"),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_KEY_ROLE")

    def test_inactive_key_fails(self) -> None:
        store = {
            fixture.TEST_KEY_ID: {
                "public_key": fixture.test_public_key_b64(),
                "roles": ["index"],
                "not_after": "2026-11-01T00:00:00Z",
            }
        }
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=store,
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_KEY_INACTIVE")

    def test_revoked_key_status_fails(self) -> None:
        store = {
            fixture.TEST_KEY_ID: {
                "public_key": fixture.test_public_key_b64(),
                "roles": ["index"],
                "status": "retired",
            }
        }
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=store,
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_KEY_INACTIVE")

    def test_at_least_one_valid_signature_is_accepted(self) -> None:
        document = copy.deepcopy(self.index)
        second_key = Ed25519PrivateKey.generate()
        second_id = "secondary-2026"
        second_signature = base64.b64encode(
            second_key.sign(
                canonical.signature_input_bytes(
                    document, canonical.DOMAIN_INDEX
                )
            )
        ).decode("ascii")
        document["signature"] = base64.b64encode(bytes(64)).decode("ascii")
        document["signatures"] = [
            {
                "key_id": second_id,
                "alg": "Ed25519",
                "value": second_signature,
            }
        ]
        store = fixture.trusted_keys()
        from cryptography.hazmat.primitives import serialization

        store[second_id] = second_key.public_key().public_bytes(
            encoding=serialization.Encoding.Raw,
            format=serialization.PublicFormat.Raw,
        )
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=store,
            now=fixture.FIXED_NOW,
        )
        self.assert_no_errors(errors)

    def test_conflicting_duplicate_signature_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["signatures"] = [
            {
                "key_id": fixture.TEST_KEY_ID,
                "alg": "Ed25519",
                "value": base64.b64encode(bytes(64)).decode("ascii"),
            }
        ]
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_DISAGREEMENT")

    def test_detached_sidecar_matching_inline_is_accepted(self) -> None:
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            sidecar=self.index["signature"].encode("ascii"),
            now=fixture.FIXED_NOW,
        )
        self.assert_no_errors(errors)

    def test_detached_sidecar_json_shape_is_accepted(self) -> None:
        sidecar = canonical.dumpb(
            {
                "key_id": fixture.TEST_KEY_ID,
                "alg": "Ed25519",
                "value": self.index["signature"],
            }
        )
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            sidecar=sidecar,
            now=fixture.FIXED_NOW,
        )
        self.assert_no_errors(errors)

    def test_detached_sidecar_raw_64_bytes_is_accepted(self) -> None:
        raw = base64.b64decode(self.index["signature"])
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            sidecar=raw,
            now=fixture.FIXED_NOW,
        )
        self.assert_no_errors(errors)

    def test_detached_sidecar_disagreement_is_rejected(self) -> None:
        wrong = base64.b64encode(bytes(64)).decode("ascii")
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            sidecar=wrong.encode("ascii"),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_DISAGREEMENT")

    def test_detached_sidecar_with_other_key_is_rejected(self) -> None:
        sidecar = canonical.dumpb(
            {
                "key_id": "other-key",
                "alg": "Ed25519",
                "value": self.index["signature"],
            }
        )
        errors = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            sidecar=sidecar,
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_DISAGREEMENT")

    def test_malformed_base64_signature_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["signature"] = "not base64!!!"
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_FORMAT")

    def test_short_signature_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["signature"] = base64.b64encode(b"short").decode("ascii")
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_FORMAT")

    def test_signature_alg_must_be_ed25519(self) -> None:
        document = copy.deepcopy(self.index)
        document["signatures"] = [
            {
                "key_id": "secondary",
                "alg": "RSA",
                "value": self.index["signature"],
            }
        ]
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_ALG")

    def test_too_many_extra_signatures_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["signatures"] = [
            {
                "key_id": f"key-{index}",
                "alg": "Ed25519",
                "value": self.index["signature"],
            }
            for index in range(5)
        ]
        errors = validate.verify_document_signatures(
            document,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_LIMIT")

    def test_artifact_signature_wrong_digest_fails(self) -> None:
        errors = validate.verify_artifact_signature(
            "f" * 64,
            fixture.version_document(self.index)["signature"],
            fixture.TEST_KEY_ID,
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_INVALID")

    def test_artifact_signature_requires_valid_key_id(self) -> None:
        errors = validate.verify_artifact_signature(
            fixture.version_document(self.index)["sha256"],
            fixture.version_document(self.index)["signature"],
            "bad key id",
            trusted_keys=fixture.trusted_keys(),
            now=fixture.FIXED_NOW,
        )
        self.assert_has_error(errors, "E_SIGNATURE_KEY_REQUIRED")

    def test_public_key_must_decode_to_32_bytes(self) -> None:
        with self.assertRaises(ValueError):
            validate.normalize_trusted_keys(
                {fixture.TEST_KEY_ID: base64.b64encode(b"short").decode("ascii")}
            )

    def test_trust_store_roles_are_optional_and_default_to_all(self) -> None:
        normalized = validate.normalize_trusted_keys(
            {fixture.TEST_KEY_ID: fixture.test_public_key_bytes()}
        )
        assert normalized is not None
        self.assertEqual(
            {"index", "artifact", "revocations", "root"},
            set(normalized[fixture.TEST_KEY_ID].roles),
        )

    def test_now_argument_controls_key_validity(self) -> None:
        store = {
            fixture.TEST_KEY_ID: {
                "public_key": fixture.test_public_key_b64(),
                "roles": ["index"],
                "not_before": "2027-01-01T00:00:00Z",
            }
        }
        before = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=store,
            now=_dt.datetime(2026, 12, 4, tzinfo=_dt.timezone.utc),
        )
        after = validate.verify_document_signatures(
            self.index,
            domain=canonical.DOMAIN_INDEX,
            role="index",
            trusted_keys=store,
            now=_dt.datetime(2027, 2, 1, tzinfo=_dt.timezone.utc),
        )
        self.assert_has_error(before, "E_SIGNATURE_KEY_INACTIVE")
        self.assert_no_errors(after)


if __name__ == "__main__":
    unittest.main()
