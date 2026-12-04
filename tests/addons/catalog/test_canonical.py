"""Canonical JSON profile tests (catalog-schema.md §3.2/§3.3)."""

from __future__ import annotations

import hashlib
import unittest

try:
    from . import helpers
    from .helpers import canonical
except ImportError:  # direct execution / unittest discover from the test dir
    import helpers
    from helpers import canonical


class CanonicalizationTests(helpers.CatalogTestCase):
    def test_sorted_keys_and_compact_separators(self) -> None:
        value = {"b": 2, "a": [1, True, None, "x"], "A": 3}
        self.assertEqual(
            b'{"A":3,"a":[1,true,null,"x"],"b":2}',
            canonical.dumpb(value),
        )

    def test_arrays_preserve_order(self) -> None:
        self.assertEqual(
            b'["z","a","m"]',
            canonical.dumpb(["z", "a", "m"]),
        )

    def test_control_and_quote_escapes_are_lowercase_u00xx(self) -> None:
        value = {"s": 'a\n\t"\\/\x01'}
        self.assertEqual(
            b'{"s":"a\\u000a\\u0009\\"\\\\/\\u0001"}',
            canonical.dumpb(value),
        )

    def test_utf8_is_not_escaped_and_slash_is_not_escaped(self) -> None:
        self.assertEqual(
            '{"s":"café/é"}'.encode("utf-8"),
            canonical.dumpb({"s": "café/é"}),
        )

    def test_integer_and_literal_forms(self) -> None:
        self.assertEqual(
            b"[0,1,-7,true,false,null]",
            canonical.dumpb([0, 1, -7, True, False, None]),
        )
        self.assertEqual(b"1", canonical.dumpb(canonical.loads("1")))

    def test_duplicate_key_is_rejected_with_path(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads('{"a":1,"a":2}')
        self.assertEqual("$.a", caught.exception.path)
        self.assertIn("duplicate", caught.exception.message)

    def test_nested_duplicate_key_path(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads('{"addons":[{"id":"x.y","id":"x.z"}]}')
        self.assertEqual("$.addons[0].id", caught.exception.path)

    def test_float_rejected_anywhere(self) -> None:
        for document in ("1.5", '{"size":1.5}', "[1e3]", "[1.0]"):
            with self.subTest(document=document):
                with self.assertRaises(canonical.CanonicalJSONError):
                    canonical.loads(document)
        with self.assertRaises(canonical.CanonicalJSONError):
            canonical.dumpb({"size": 1.5})

    def test_non_ascii_object_keys_are_rejected(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads('{"é":1}')
        self.assertIn("not ASCII", caught.exception.message)

    def test_key_with_space_is_rejected(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError):
            canonical.loads('{"a b":1}')

    def test_bom_rejected(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads(b'\xef\xbb\xbf{"a":1}')
        self.assertIn("BOM", caught.exception.message)

    def test_invalid_utf8_rejected(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError):
            canonical.loads(b'{"a":"\xff"}')

    def test_trailing_data_rejected(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads('{"a":1} {"b":2}')
        self.assertIn("trailing", caught.exception.message)

    def test_leading_zero_and_negative_zero_rejected(self) -> None:
        for document in ("01", "-0", "+1", ".5"):
            with self.subTest(document=document):
                with self.assertRaises(canonical.CanonicalJSONError):
                    canonical.loads(document)

    def test_lone_surrogate_and_noncharacter_rejected(self) -> None:
        for document in ('"\\ud800"', '"\\udc00"', '"\\ufdd0"', '"\\ufffe"'):
            with self.subTest(document=document):
                with self.assertRaises(canonical.CanonicalJSONError):
                    canonical.loads(document)

    def test_valid_surrogate_pair_is_accepted(self) -> None:
        value = canonical.loads('"\\ud83d\\ude00"')
        self.assertEqual("\U0001f600", value)

    def test_depth_limit(self) -> None:
        accepted = "[" * 16 + "0" + "]" * 16
        self.assertEqual(accepted, canonical.dumps(canonical.loads(accepted)))
        rejected = "[" * 17 + "0" + "]" * 17
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads(rejected)
        self.assertIn("nesting depth", caught.exception.message)

    def test_domain_prefixes_are_exact(self) -> None:
        self.assertEqual(
            b"ASUSWRT-MERLIN-ADDONS/INDEX/V1\n",
            canonical.domain_prefix(canonical.DOMAIN_INDEX),
        )
        self.assertEqual(
            b"ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n",
            canonical.domain_prefix(canonical.DOMAIN_ARTIFACT),
        )
        self.assertEqual(
            b"ASUSWRT-MERLIN-ADDONS/REVOCATIONS/V1\n",
            canonical.domain_prefix(canonical.DOMAIN_REVOCATIONS),
        )
        self.assertEqual(
            b"ASUSWRT-MERLIN-ADDONS/KEY-ROTATION/V1\n",
            canonical.domain_prefix(canonical.DOMAIN_KEY_ROTATION),
        )

    def test_signature_members_are_removed_from_signed_payload(self) -> None:
        document = {
            "schema": 1,
            "signature": "ignored",
            "signatures": [{"key_id": "x", "alg": "Ed25519", "value": "y"}],
            "addons": [],
        }
        self.assertEqual(
            b'{"addons":[],"schema":1}',
            canonical.payload_bytes(document),
        )
        self.assertEqual(
            hashlib.sha256(b'{"addons":[],"schema":1}').digest(),
            canonical.digest_bytes(document),
        )

    def test_signature_input_is_prefix_plus_payload(self) -> None:
        document = {"schema": 1, "signature": "ignored"}
        self.assertEqual(
            b"ASUSWRT-MERLIN-ADDONS/INDEX/V1\n"
            b'{"schema":1}',
            canonical.signature_input_bytes(
                document, canonical.DOMAIN_INDEX
            ),
        )

    def test_artifact_digest_must_be_32_bytes(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError):
            canonical.artifact_signature_input_bytes(b"short")

    def test_canonical_key_is_stable(self) -> None:
        self.assertEqual(
            canonical.dumps({"b": 1, "a": 2}),
            canonical.canonical_key({"a": 2, "b": 1}),
        )


if __name__ == "__main__":
    unittest.main()
