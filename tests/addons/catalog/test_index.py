"""Catalog index schema, cross-field and anti-rollback tests."""

from __future__ import annotations

import base64
import copy
import datetime as _dt
import unittest

try:
    from . import helpers
    from .helpers import canonical, fixture, validate
except ImportError:
    import helpers
    from helpers import canonical, fixture, validate


class IndexValidationTests(helpers.CatalogTestCase):
    def setUp(self) -> None:
        self.index = fixture.build_valid_index()

    def validate(self, document=None, **kwargs):
        return helpers.validate_index(document or self.index, **kwargs)

    # -- valid / basic envelope ---------------------------------------
    def test_complete_example_is_valid(self) -> None:
        self.assert_no_errors(self.validate())

    def test_structural_validation_without_keys_is_lenient(self) -> None:
        # The library API performs signature syntax checks but does not demand a
        # trust store unless the caller sets require_trusted_keys.  The CLI is
        # strict by default.
        self.assert_no_errors(
            helpers.validate_index(self.index, trusted_keys=None)
        )

    def test_complete_example_has_expected_shape(self) -> None:
        self.assertEqual(1, self.index["schema"])
        self.assertEqual("3006", self.index["line"])
        self.assertEqual("stable", self.index["channel"])
        addon = fixture.addon_document(self.index)
        self.assertEqual("merlin.transmission", addon["id"])
        version = fixture.version_document(self.index)
        self.assertEqual("4.0.6", version["version"])
        self.assertEqual("private-bundle", version["dependency_mode"])

    def test_beta_index_accepts_community(self) -> None:
        document = fixture.build_valid_index(channel="beta")
        fixture.addon_document(document)["trust"]["level"] = "community"
        fixture.resign_index(document)
        self.assert_no_errors(
            self.validate(document, expected_channel="beta")
        )

    def test_beta_unverified_version_may_omit_artifact_signature(self) -> None:
        document = fixture.build_valid_index(channel="beta")
        fixture.addon_document(document)["trust"] = {
            "level": "unverified",
            "reviewer": "Merlin",
            "reviewed": "2026-11-18",
        }
        version = fixture.version_document(document)
        version.pop("signature", None)
        version.pop("key_id", None)
        fixture.resign_index(document)
        self.assert_no_errors(
            self.validate(document, expected_channel="beta")
        )

    def test_unknown_schema_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["schema"] = 2
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_SCHEMA", path_prefix="$.schema")

    def test_line_mismatch_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["line"] = "3004"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LINE")

    def test_channel_mismatch_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["channel"] = "beta"
        fixture.resign_index(document)
        self.assert_has_error(
            self.validate(document, expected_channel="stable"), "E_CHANNEL"
        )

    def test_unknown_envelope_field_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["extra"] = True
        fixture.resign_index(document)
        self.assert_has_error(
            self.validate(document), "E_UNKNOWN_FIELD", path_prefix="$.extra"
        )

    def test_empty_addons_array_is_allowed(self) -> None:
        document = copy.deepcopy(self.index)
        document["addons"] = []
        fixture.resign_index(document)
        self.assert_no_errors(self.validate(document))

    def test_too_many_addons_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        addon = copy.deepcopy(fixture.addon_document(document))
        document["addons"] = [
            copy.deepcopy(addon) for _ in range(513)
        ]
        # Give each a distinct id so only the array limit is under test.
        for index, item in enumerate(document["addons"]):
            item["id"] = f"merlin.addon-{index}"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LIMIT", path_prefix="$.addons")

    # -- serial / expiry ----------------------------------------------
    def test_expired_index_rejected(self) -> None:
        errors = helpers.validate_index(fixture.expired_index())
        self.assert_has_error(errors, "E_EXPIRED", path_prefix="$.expires")

    def test_expires_before_generated_rejected(self) -> None:
        document = fixture.build_valid_index(
            generated="2026-12-04T10:00:00Z",
            expires="2026-12-04T09:00:00Z",
        )
        self.assert_has_error(self.validate(document), "E_EXPIRES")

    def test_expiry_window_over_90_days_rejected(self) -> None:
        document = fixture.build_valid_index(
            generated="2026-12-04T10:00:00Z",
            expires="2027-04-04T10:00:00Z",
        )
        self.assert_has_error(self.validate(document), "E_EXPIRES")

    def test_timestamp_must_be_utc_z(self) -> None:
        document = copy.deepcopy(self.index)
        document["generated"] = "2026-12-04T10:00:00+00:00"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_FORMAT", path_prefix="$.generated")

    def test_serial_bounds(self) -> None:
        for serial in (0, -1, 1 << 63):
            with self.subTest(serial=serial):
                document = copy.deepcopy(self.index)
                document["serial"] = serial
                fixture.resign_index(document)
                self.assert_has_error(self.validate(document), "E_RANGE", path_prefix="$.serial")

    def test_serial_rollback(self) -> None:
        errors = helpers.validate_index(
            self.index, stored_serial=1043
        )
        self.assert_has_error(errors, "E_ROLLBACK", path_prefix="$.serial")

    def test_serial_equal_with_identical_digest_is_idempotent(self) -> None:
        digest = canonical.digest_hex(self.index)
        self.assert_no_errors(
            helpers.validate_index(
                self.index,
                stored_serial=1042,
                stored_sha256=digest,
                stored_generated=fixture.FIXED_GENERATED,
            )
        )

    def test_serial_equal_with_different_digest_is_equivocation(self) -> None:
        errors = helpers.validate_index(
            self.index,
            stored_serial=1042,
            stored_sha256="0" * 64,
        )
        self.assert_has_error(errors, "E_EQUIVOCATION", path_prefix="$.serial")

    def test_serial_equal_without_stored_digest_rejected(self) -> None:
        errors = helpers.validate_index(self.index, stored_serial=1042)
        self.assert_has_error(errors, "E_EQUIVOCATION")

    def test_generated_must_not_go_backwards(self) -> None:
        document = fixture.build_valid_index(
            serial=1043,
            generated="2026-12-03T10:00:00Z",
        )
        errors = helpers.validate_index(
            document,
            stored_serial=1042,
            stored_generated="2026-12-04T10:00:00Z",
        )
        self.assert_has_error(errors, "E_GENERATED_ROLLBACK")

    # -- trust ---------------------------------------------------------
    def test_stable_rejects_community(self) -> None:
        errors = helpers.validate_index(fixture.unstable_trust_index())
        self.assert_has_error(errors, "E_TRUST_STABLE", path_prefix="$.addons[0].trust")

    def test_stable_rejects_unverified(self) -> None:
        errors = helpers.validate_index(fixture.unverified_stable_index())
        self.assert_has_error(errors, "E_TRUST_STABLE")

    def test_verified_requires_reviewer_and_date(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["trust"] = {"level": "verified"}
        fixture.resign_index(document)
        errors = self.validate(document)
        self.assert_has_error(errors, "E_REQUIRED", path_prefix="$.addons[0].trust.reviewer")
        self.assert_has_error(errors, "E_REQUIRED", path_prefix="$.addons[0].trust.reviewed")

    def test_unknown_trust_level_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["trust"]["level"] = "official"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_ENUM", path_prefix="$.addons[0].trust.level")

    def test_root_permission_requires_verified(self) -> None:
        errors = helpers.validate_index(fixture.root_permission_unverified_index())
        self.assert_has_error(errors, "E_TRUST_ROOT")

    def test_merlin_namespace_requires_merlin_publisher(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["publisher"] = "Someone"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_TRUST", path_prefix="$.addons[0].id")

    # -- add-on / version shapes --------------------------------------
    def test_duplicate_addon_id_rejected(self) -> None:
        errors = helpers.validate_index(fixture.duplicate_addon_id_index())
        self.assert_has_error(errors, "E_DUPLICATE", path_prefix="$.addons[1].id")

    def test_duplicate_version_rejected(self) -> None:
        errors = helpers.validate_index(fixture.duplicate_version_index())
        self.assert_has_error(errors, "E_DUPLICATE", path_prefix="$.addons[0].versions[1].version")

    def test_addon_id_regex_and_post_bounds(self) -> None:
        errors = helpers.validate_index(fixture.bad_addon_id_index())
        self.assert_has_error(errors, "E_FORMAT", path_prefix="$.addons[0].id")

    def test_addon_id_single_label_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["id"] = "transmission"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_FORMAT")

    def test_addon_id_trailing_hyphen_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["id"] = "merlin.transmission-"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_FORMAT")

    def test_version_regex_rejects_shell_characters(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["version"] = "4.0.6;rm -rf /"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_FORMAT", path_prefix="$.addons[0].versions[0].version")

    def test_version_length_bound(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["version"] = "1." + "2" * 39
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LIMIT")

    def test_missing_required_version_field(self) -> None:
        document = copy.deepcopy(self.index)
        del fixture.version_document(document)["changelog"]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_REQUIRED", path_prefix="$.addons[0].versions[0].changelog")

    def test_unknown_version_field(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["surprise"] = 1
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_UNKNOWN_FIELD")

    def test_models_must_be_uppercase_product_ids(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["models"] = ["gt-be98"]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_FORMAT", path_prefix="$.addons[0].versions[0].models[0]")

    def test_models_wildcard_forbidden_in_stable(self) -> None:
        errors = helpers.validate_index(fixture.models_wildcard_index())
        self.assert_has_error(errors, "E_TRUST_STABLE")

    def test_models_duplicate_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["models"] = ["GT-BE98", "GT-BE98"]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DUPLICATE")

    def test_arch_must_have_exactly_one_value(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["arch"] = ["aarch64", "armv7"]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_ARCH")

    def test_arch_and_entware_arch_must_agree(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["compat"]["entware_arch"] = "mips-3.4"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_ARCH", path_prefix="$.addons[0].versions[0].compat.entware_arch")

    def test_firmware_line_must_match_index(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["min_fw"] = "3004.102.9_1-gnuton1"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LINE")

    def test_max_fw_must_not_be_older(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["max_fw"] = "3006.102.1_1-gnuton1"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_FIRMWARE", path_prefix="$.addons[0].versions[0].max_fw")

    def test_released_more_than_24h_in_future_rejected(self) -> None:
        errors = helpers.validate_index(fixture.future_release_index())
        self.assert_has_error(errors, "E_RELEASED")

    def test_breaking_implies_manual_update(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["breaking"] = True
        version["manual_update"] = False
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_CROSS_FIELD")

    def test_min_manager_semver_and_manager_check(self) -> None:
        document = copy.deepcopy(self.index)
        document["min_manager"] = "2.0.0"
        fixture.resign_index(document)
        self.assert_has_error(
            self.validate(document, manager_version="1.9.9"),
            "E_MANAGER_TOO_OLD",
        )
        self.assert_no_errors(self.validate(document, manager_version="2.0.0"))

    def test_min_manager_must_be_full_semver(self) -> None:
        errors = helpers.validate_index(fixture.bad_min_manager_index())
        self.assert_has_error(errors, "E_FORMAT", path_prefix="$.min_manager")

    # -- artifact hash/url/signature ---------------------------------
    def test_bad_hash_rejected(self) -> None:
        errors = helpers.validate_index(fixture.bad_hash_index())
        self.assert_has_error(errors, "E_HASH", path_prefix="$.addons[0].versions[0].sha256")

    def test_artifact_url_rejects_traversal(self) -> None:
        errors = helpers.validate_index(fixture.bad_url_index())
        self.assert_has_error(errors, "E_PATH", path_prefix="$.addons[0].versions[0].url")

    def test_artifact_url_requires_https(self) -> None:
        errors = helpers.validate_index(fixture.http_url_index())
        self.assert_has_error(errors, "E_URL")

    def test_artifact_url_rejects_userinfo(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["url"] = version["url"].replace(
            "https://", "https://user:pass@", 1
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_URL")

    def test_artifact_url_rejects_encoded_separator(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["url"] = version["url"].replace("4.0.6.tar.gz", "4.0.6%2ftar.gz")
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PATH")

    def test_artifact_extension_must_match_artifact_type(self) -> None:
        errors = helpers.validate_index(fixture.wrong_extension_index())
        self.assert_has_error(errors, "E_PATH", path_prefix="$.addons[0].versions[0].url")

    def test_artifact_url_host_must_be_allowlisted(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["url"] = version["url"].replace(
            "catalog.asuswrt-merlin.net", "evil.example", 1
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_URL")

    def test_artifact_url_namespace_must_match_line(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["url"] = version["url"].replace("/addons/3006/", "/addons/3004/")
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LINE")

    def test_verified_version_requires_artifact_signature(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version.pop("signature", None)
        version.pop("key_id", None)
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_SIGNATURE_REQUIRED", path_prefix="$.addons[0].versions[0].signature")

    def test_bad_artifact_signature_rejected(self) -> None:
        errors = helpers.validate_index(fixture.bad_artifact_signature_index())
        self.assert_has_error(errors, "E_SIGNATURE_INVALID", path_prefix="$.addons[0].versions[0].signature")

    def test_artifact_key_id_without_signature_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version.pop("signature", None)
        version["key_id"] = fixture.TEST_KEY_ID
        fixture.resign_index(document)
        errors = self.validate(document)
        self.assert_has_error(errors, "E_SIGNATURE_REQUIRED")
        self.assert_has_error(errors, "E_SIGNATURE_KEY_REQUIRED")

    # -- permissions / firewall / DNS ---------------------------------
    def test_duplicate_permission_params_rejected(self) -> None:
        errors = helpers.validate_index(fixture.duplicate_permission_index())
        self.assert_has_error(errors, "E_DUPLICATE")

    def test_permission_risk_and_consent_floors(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        for permission in version["permissions"]:
            if permission["id"] == "network.open_port" and permission["params"]["scope"] == "wan":
                permission["risk"] = "medium"
                permission["consent"] = "install"
        fixture.resign_index(document)
        errors = self.validate(document)
        self.assert_has_error(errors, "E_PERMISSION", path_prefix="$.addons[0].versions[0].permissions[2].risk")
        self.assert_has_error(errors, "E_PERMISSION", path_prefix="$.addons[0].versions[0].permissions[2].consent")

    def test_telemetry_requires_high_and_opt_in(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["permissions"].append(
            {
                "id": "network.outbound",
                "risk": "medium",
                "consent": "install",
                "i18n": "addons_perm_outbound",
                "params": {
                    "host": "telemetry.example",
                    "port": 443,
                    "protocol": "tls",
                    "telemetry": True,
                },
            }
        )
        fixture.resign_index(document)
        errors = self.validate(document)
        self.assert_has_error(errors, "E_PERMISSION")

    def test_network_outbound_rejects_ip_literal(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["permissions"].append(
            {
                "id": "network.outbound",
                "risk": "medium",
                "consent": "install",
                "i18n": "addons_perm_outbound",
                "params": {
                    "host": "192.0.2.10",
                    "port": 443,
                    "protocol": "tls",
                    "telemetry": False,
                },
            }
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_network_outbound_telemetry_is_optional_off_by_default(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["permissions"].append(
            {
                "id": "network.outbound",
                "risk": "medium",
                "consent": "install",
                "i18n": "addons_perm_outbound",
                "params": {
                    "host": "updates.example",
                    "port": 443,
                    "protocol": "tls",
                },
            }
        )
        fixture.resign_index(document)
        self.assert_no_errors(self.validate(document))

    def test_dns_permission_must_match_record_exactly(self) -> None:
        errors = helpers.validate_index(fixture.bad_permission_index())
        self.assert_has_error(errors, "E_DNS")

    def test_dns_record_requires_permission(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["permissions"] = [
            permission
            for permission in version["permissions"]
            if permission["id"] != "dns.record"
        ]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_dns_permission_requires_record(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dns"]["records"] = []
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_dns_record_name_must_be_owned(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dns"]["ownership"] = ["other.lan"]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_dns_public_zone_rejected(self) -> None:
        errors = helpers.validate_index(fixture.bad_dns_index())
        self.assert_has_error(errors, "E_DNS")

    def test_dns_reserved_names_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        for record in version["dns"]["records"]:
            record["name"] = "router.asus.com"
        version["dns"]["ownership"] = ["router.asus.com"]
        for permission in version["permissions"]:
            if permission["id"] == "dns.record":
                permission["params"]["name"] = "router.asus.com"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_dns_op_must_match_type(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dns"]["records"][0]["op"] = "cname"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_dns_upstream_port_must_match_protocol(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dns"]["forwarders"] = [
            {
                "op": "forward_domain",
                "domain": "lab.lan",
                "upstreams": [
                    {"address": "192.0.2.53", "port": 5353, "protocol": "udp"}
                ],
            }
        ]
        version["permissions"].append(
            {
                "id": "dns.upstream",
                "risk": "high",
                "consent": "step_up",
                "i18n": "addons_perm_dns_upstream",
                "params": {
                    "domain": "lab.lan",
                    "address": "192.0.2.53",
                    "port": 5353,
                    "protocol": "udp",
                },
            }
        )
        fixture.resign_index(document)
        errors = self.validate(document)
        self.assert_has_error(errors, "E_DNS")

    def test_dns_upstream_rejects_loopback(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dns"]["forwarders"] = [
            {
                "op": "forward_domain",
                "domain": "lab.lan",
                "upstreams": [
                    {"address": "127.0.0.1", "port": 53, "protocol": "udp"}
                ],
            }
        ]
        version["permissions"].append(
            {
                "id": "dns.upstream",
                "risk": "high",
                "consent": "step_up",
                "i18n": "addons_perm_dns_upstream",
                "params": {
                    "domain": "lab.lan",
                    "address": "127.0.0.1",
                    "port": 53,
                    "protocol": "udp",
                },
            }
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_dns_upstream_permission_must_match_upstream(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dns"]["forwarders"] = [
            {
                "op": "forward_domain",
                "domain": "lab.lan",
                "upstreams": [
                    {"address": "192.0.2.53", "port": 53, "protocol": "udp"}
                ],
            }
        ]
        version["permissions"].append(
            {
                "id": "dns.upstream",
                "risk": "high",
                "consent": "step_up",
                "i18n": "addons_perm_dns_upstream",
                "params": {
                    "domain": "lab.lan",
                    "address": "192.0.2.54",
                    "port": 53,
                    "protocol": "udp",
                },
            }
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DNS")

    def test_firewall_wan_permission_requires_matching_rule(self) -> None:
        errors = helpers.validate_index(fixture.bad_firewall_index())
        self.assert_has_error(errors, "E_PERMISSION")

    def test_firewall_rule_without_permission_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["firewall"]["rules"].append(
            {
                "op": "open_wan_port",
                "protocol": "tcp",
                "port": 8080,
                "family": "ipv4",
                "consent": "step_up",
            }
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PERMISSION")

    def test_wan_exposure_required_for_wan_rule(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["firewall"]["wan_exposure"] = False
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PERMISSION")

    def test_privileged_port_requires_root_permission(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        for permission in version["permissions"]:
            if permission["id"] == "network.open_port" and permission["params"]["scope"] == "lan":
                permission["params"]["port"] = 80
        for rule in version["firewall"]["rules"]:
            if rule.get("op") == "open_lan_port":
                rule["port"] = 80
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PERMISSION")

    def test_privileged_port_with_root_permission_allowed(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        for permission in version["permissions"]:
            if permission["id"] == "network.open_port" and permission["params"]["scope"] == "lan":
                permission["params"]["port"] = 80
        for rule in version["firewall"]["rules"]:
            if rule.get("op") == "open_lan_port":
                rule["port"] = 80
        version["permissions"].append(
            {
                "id": "root",
                "risk": "critical",
                "consent": "step_up",
                "i18n": "addons_perm_root",
                "params": {
                    "reason": "Binds a privileged port.",
                    "review_id": "REV-2026-001",
                },
            }
        )
        fixture.resign_index(document)
        self.assert_no_errors(self.validate(document))

    def test_service_user_must_match_permission(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["service"]["user"] = "root"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PERMISSION")

    def test_service_autostart_must_match_permission(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["service"]["autostart"] = False
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_CROSS_FIELD")

    def test_service_requires_background_permission(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["permissions"] = [
            permission
            for permission in version["permissions"]
            if permission["id"] != "service.background"
        ]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_CROSS_FIELD")

    def test_init_service_requires_root(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["service"]["type"] = "init"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PERMISSION")

    def test_service_exec_rejects_traversal(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["service"]["exec"] = "../bin/evil"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PATH")

    def test_service_exec_rejects_shell_metacharacters(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["service"]["exec"] = "files/bin/x;id"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PATH")

    def test_health_host_must_be_localhost(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["service"]["health"]["host"] = "192.0.2.1"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_SERVICE")

    # -- dependency closure -------------------------------------------
    def test_bad_closure_hash_rejected(self) -> None:
        errors = helpers.validate_index(fixture.bad_closure_index())
        self.assert_has_error(errors, "E_DEPENDENCY")

    def test_private_bundle_requires_files(self) -> None:
        errors = helpers.validate_index(fixture.missing_closure_files_index())
        self.assert_has_error(errors, "E_TYPE", path_prefix="$.addons[0].versions[0].dependency_lock.closure[0].files")

    def test_closure_mixing_shapes_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        entry = fixture.version_document(document)["dependency_lock"]["closure"][0]
        entry["url"] = (
            "https://catalog.asuswrt-merlin.net/addons/3006/deps/"
            "libevent-2.1.12-1.ipk"
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DEPENDENCY")

    def test_closure_unresolved_edge_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        entry = fixture.version_document(document)["dependency_lock"]["closure"][0]
        entry["depends"] = [
            {"name": "missing", "version": "1.0", "arch": "aarch64"}
        ]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DEPENDENCY")

    def test_closure_cycle_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        closure = version["dependency_lock"]["closure"]
        closure[0]["depends"] = [
            {"name": "libevent", "version": "2.1.12-1", "arch": "aarch64"}
        ]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DEPENDENCY")

    def test_shared_opkg_shape_is_valid(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dependency_mode"] = "shared-opkg"
        version["dependency_lock"]["install_mode"] = "local-ipk-only"
        entry = version["dependency_lock"]["closure"][0]
        entry.pop("bundle_dir")
        entry.pop("files")
        entry["url"] = (
            "https://catalog.asuswrt-merlin.net/addons/3006/deps/"
            "libevent-2.1.12-1.ipk"
        )
        entry["key_id"] = fixture.TEST_KEY_ID
        entry["signature"] = fixture.sign_artifact(entry["sha256"])
        entry["script_paths"] = ["/opt/lib/opkg/info/libevent.postinst"]
        fixture.resign_index(document)
        self.assert_no_errors(self.validate(document))

    def test_shared_opkg_requires_signature_for_verified(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dependency_mode"] = "shared-opkg"
        version["dependency_lock"]["install_mode"] = "local-ipk-only"
        entry = version["dependency_lock"]["closure"][0]
        entry.pop("bundle_dir")
        entry.pop("files")
        entry["url"] = (
            "https://catalog.asuswrt-merlin.net/addons/3006/deps/"
            "libevent-2.1.12-1.ipk"
        )
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_SIGNATURE_REQUIRED")

    def test_private_bundle_install_mode_must_match(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["dependency_lock"]["install_mode"] = "local-ipk-only"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_CROSS_FIELD")

    def test_dependency_lock_arch_must_match(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["dependency_lock"]["arch"] = "mips"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_ARCH")

    def test_dependency_lock_mirrors_and_depends_are_optional(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dependency_lock"].pop("mirrors", None)
        version["dependency_lock"]["closure"][0].pop("depends", None)
        fixture.resign_index(document)
        self.assert_no_errors(self.validate(document))

    def test_script_path_outside_opt_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["dependency_mode"] = "shared-opkg"
        version["dependency_lock"]["install_mode"] = "local-ipk-only"
        entry = version["dependency_lock"]["closure"][0]
        entry.pop("bundle_dir")
        entry.pop("files")
        entry["url"] = (
            "https://catalog.asuswrt-merlin.net/addons/3006/deps/"
            "libevent-2.1.12-1.ipk"
        )
        entry["key_id"] = fixture.TEST_KEY_ID
        entry["signature"] = fixture.sign_artifact(entry["sha256"])
        entry["script_paths"] = ["/jffs/scripts/firewall-start"]
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PATH")

    # -- locales / plain text -----------------------------------------
    def test_en_locale_must_equal_canonical(self) -> None:
        errors = helpers.validate_index(fixture.en_locale_mismatch_index())
        self.assert_has_error(errors, "E_LOCALE")

    def test_bad_locale_key_rejected(self) -> None:
        errors = helpers.validate_index(fixture.bad_locale_key_index())
        self.assert_has_error(errors, "E_LOCALE")

    def test_too_many_locales_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        locales = fixture.addon_document(document)["locales"]
        for index in range(31):
            locales[f"de-{index:02d}"] = {"name": "Transmission"}
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LIMIT")

    def test_locale_unknown_field_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["locales"]["de"]["publisher"] = "Merlin"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_UNKNOWN_FIELD")

    def test_summary_over_160_rejected(self) -> None:
        errors = helpers.validate_index(fixture.oversized_fields_index())
        self.assert_has_error(errors, "E_LIMIT", path_prefix="$.addons[0].summary")

    def test_description_over_8192_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["description"] = "x" * 8193
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_LIMIT")

    def test_bidi_override_rejected(self) -> None:
        errors = helpers.validate_index(fixture.bidi_summary_index())
        self.assert_has_error(errors, "E_TEXT")

    def test_html_rejected(self) -> None:
        errors = helpers.validate_index(fixture.html_description_index())
        self.assert_has_error(errors, "E_TEXT")

    def test_html_entity_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["description"] = "A &amp; B"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_TEXT")

    def test_markdown_link_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["description"] = "[link](https://example.com)"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_TEXT")

    def test_tab_in_summary_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["summary"] = "Lightweight\tclient"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_TEXT")

    # -- config / hooks / backup --------------------------------------
    def test_secret_cannot_have_default(self) -> None:
        errors = helpers.validate_index(fixture.bad_config_index())
        self.assert_has_error(errors, "E_CROSS_FIELD")

    def test_config_key_duplicate_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        version["config_schema"].append(copy.deepcopy(version["config_schema"][0]))
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_DUPLICATE")

    def test_config_path_default_must_be_one_component(self) -> None:
        document = copy.deepcopy(self.index)
        version = fixture.version_document(document)
        for entry in version["config_schema"]:
            if entry["key"] == "download_dir":
                entry["default"] = "../etc"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PATH")

    def test_hook_timeout_bounds(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["hooks"]["post_install"]["timeout"] = 121
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_RANGE")

    def test_hook_path_traversal_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.version_document(document)["hooks"]["post_install"]["path"] = "../hook.sh"
        fixture.resign_index(document)
        self.assert_has_error(self.validate(document), "E_PATH")

    def test_backup_path_traversal_rejected(self) -> None:
        errors = helpers.validate_index(fixture.path_traversal_index())
        self.assert_has_error(errors, "E_PATH", path_prefix="$.addons[0].versions[0].backup_paths[0]")

    def test_unknown_addon_field_rejected(self) -> None:
        errors = helpers.validate_index(fixture.unknown_field_index())
        self.assert_has_error(errors, "E_UNKNOWN_FIELD", path_prefix="$.addons[0].unexpected")

    def test_null_optional_field_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["icon"] = None
        fixture.resign_index(document)
        self.assert_has_error(
            self.validate(document),
            "E_TYPE",
            path_prefix="$.addons[0].icon",
        )

    # -- profile / limits ---------------------------------------------
    def test_float_in_document_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["addons"][0]["summary_size"] = 1.5
        errors = helpers.validate_index(document)
        self.assert_has_error(errors, "E_JSON")

    def test_non_ascii_json_key_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document["addons"][0]["é"] = 1
        errors = helpers.validate_index(document)
        self.assert_has_error(errors, "E_TYPE", path_prefix="$.addons[0]")

    def test_duplicate_keys_rejected_by_parser(self) -> None:
        with self.assertRaises(canonical.CanonicalJSONError) as caught:
            canonical.loads(fixture.duplicate_keys_bytes())
        self.assertEqual("$.schema", caught.exception.path)

    def test_missing_signature_rejected(self) -> None:
        document = copy.deepcopy(self.index)
        document.pop("signature")
        errors = helpers.validate_index(document)
        self.assert_has_error(errors, "E_SIGNATURE_REQUIRED")

    def test_no_trusted_keys_is_rejected(self) -> None:
        errors = helpers.validate_index(
            self.index, trusted_keys=None, require_trusted_keys=True
        )
        self.assert_has_error(errors, "E_SIGNATURE_UNTRUSTED_KEY")

    def test_skip_signature_allows_structural_validation(self) -> None:
        document = copy.deepcopy(self.index)
        document["signature"] = base64.b64encode(bytes(64)).decode("ascii")
        errors = helpers.validate_index(
            document, verify_signature=False, trusted_keys=None
        )
        self.assert_no_errors(errors)

    def test_all_errors_are_reported_not_just_first(self) -> None:
        document = copy.deepcopy(self.index)
        addon = fixture.addon_document(document)
        addon["summary"] = "x" * 200
        addon["source"] = "http://insecure.example/x"
        addon["category"] = "bogus"
        fixture.resign_index(document)
        errors = self.validate(document)
        found = {error.code for error in errors}
        self.assertIn("E_LIMIT", found)
        self.assertIn("E_URL", found)
        self.assertIn("E_ENUM", found)
        self.assertGreaterEqual(len(errors), 3)

    def test_error_paths_are_json_paths(self) -> None:
        document = copy.deepcopy(self.index)
        fixture.addon_document(document)["summary"] = "   "
        fixture.resign_index(document)
        errors = self.validate(document)
        summary_error = self.assert_has_error(errors, "E_TEXT")
        self.assertEqual("$.addons[0].summary", summary_error.path)


class InvalidVariantTests(helpers.CatalogTestCase):
    def test_registered_variants_produce_expected_codes(self) -> None:
        for name, variant in fixture.invalid_variants().items():
            with self.subTest(variant=name):
                if isinstance(variant.payload, bytes):
                    with self.assertRaises(canonical.CanonicalJSONError):
                        canonical.loads(variant.payload)
                    continue
                errors = helpers.validate_index(
                    variant.payload,
                    stored_serial=variant.stored_serial,
                )
                found = {error.code for error in errors}
                for code in variant.expected_codes:
                    self.assertIn(
                        code,
                        found,
                        f"{name}: expected {code}; got "
                        + ", ".join(f"{e.code} {e.path}" for e in errors),
                    )


if __name__ == "__main__":
    unittest.main()
