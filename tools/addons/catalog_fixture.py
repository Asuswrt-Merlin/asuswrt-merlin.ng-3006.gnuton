#!/usr/bin/env python3
"""Deterministic catalog fixtures for tests and review tooling.

The private key in this module is a well-known test seed.  It is **not** a
production key and must never be used to sign a catalog users install.  The
fixture mirrors the complete example in ``docs/addons/catalog-schema.md`` §18
with real Ed25519 signatures so signature and canonicalization tests are
meaningful.
"""

from __future__ import annotations

import base64
import copy
import datetime as _dt
from dataclasses import dataclass, field
from typing import Any, Mapping

try:  # support both imports and direct script execution
    from . import catalog_canonical as canonical
except ImportError:  # pragma: no cover
    import catalog_canonical as canonical  # type: ignore[no-redef]

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey

# A public, non-secret seed.  Do not use outside tests/review.
TEST_SEED = bytes(range(32))
TEST_KEY_ID = "test-release-2026"
TEST_ROOT_KEY_ID = "test-root-2026"

FIXED_NOW = _dt.datetime(2026, 12, 4, 12, 0, 0, tzinfo=_dt.timezone.utc)
FIXED_GENERATED = "2026-12-04T10:00:00Z"
FIXED_EXPIRES = "2027-01-03T10:00:00Z"
FIXED_REVOCATION_GENERATED = "2026-12-03T12:00:00Z"
FIXED_REVOCATION_EXPIRES = "2027-01-02T12:00:00Z"


def test_private_key() -> Ed25519PrivateKey:
    return Ed25519PrivateKey.from_private_bytes(TEST_SEED)


def test_public_key_bytes() -> bytes:
    from cryptography.hazmat.primitives import serialization

    return test_private_key().public_key().public_bytes(
        encoding=serialization.Encoding.Raw,
        format=serialization.PublicFormat.Raw,
    )


def test_public_key_b64() -> str:
    return base64.b64encode(test_public_key_bytes()).decode("ascii")


def trusted_keys(*, role: str | None = None, now: _dt.datetime | None = None) -> dict[str, Any]:
    """A trust store for the test key.

    ``role`` narrows the key to a single role, which is useful for negative
    tests.  ``now`` is accepted for API symmetry with the validator.
    """

    del now
    roles = (
        [role]
        if role is not None
        else ["index", "artifact", "revocations", "root"]
    )
    return {
        TEST_KEY_ID: {
            "public_key": test_public_key_b64(),
            "roles": roles,
            "status": "active",
        }
    }


def sign_bytes(message: bytes, key: Ed25519PrivateKey | None = None) -> str:
    key = key or test_private_key()
    return base64.b64encode(key.sign(message)).decode("ascii")


def sign_index(document: Mapping[str, Any], key_id: str = TEST_KEY_ID) -> str:
    return sign_bytes(
        canonical.signature_input_bytes(document, canonical.DOMAIN_INDEX)
    )


def sign_revocations(
    document: Mapping[str, Any], key_id: str = TEST_KEY_ID
) -> str:
    return sign_bytes(
        canonical.signature_input_bytes(document, canonical.DOMAIN_REVOCATIONS)
    )


def sign_artifact(sha256: str) -> str:
    return sign_bytes(
        canonical.artifact_signature_input_bytes(bytes.fromhex(sha256))
    )


def remove_signatures(document: dict[str, Any]) -> dict[str, Any]:
    document.pop("signature", None)
    document.pop("signatures", None)
    return document


def resign_index(document: dict[str, Any], key_id: str = TEST_KEY_ID) -> dict[str, Any]:
    remove_signatures(document)
    document["key_id"] = document.get("key_id", key_id)
    document["signature"] = sign_index(document)
    return document


def resign_revocations(
    document: dict[str, Any], key_id: str = TEST_KEY_ID
) -> dict[str, Any]:
    remove_signatures(document)
    document["key_id"] = document.get("key_id", key_id)
    document["signature"] = sign_revocations(document)
    return document


def _base_index() -> dict[str, Any]:
    return {
        "schema": 1,
        "line": "3006",
        "channel": "stable",
        "serial": 1042,
        "generated": FIXED_GENERATED,
        "expires": FIXED_EXPIRES,
        "min_manager": "1.0.0",
        "key_id": TEST_KEY_ID,
        "signature": "",
        "addons": [
            {
                "id": "merlin.transmission",
                "publisher": "Merlin",
                "name": "Transmission",
                "summary": "Lightweight BitTorrent client",
                "description": (
                    "Transmission is a lightweight BitTorrent client with a "
                    "web interface. This curated build runs as a background "
                    "service and stores its configuration and downloads on the "
                    "router's USB storage."
                ),
                "category": "media",
                "license": "GPL-2.0-or-later",
                "source": "https://github.com/transmission/transmission",
                "support": {
                    "url": "https://www.asuswrt-merlin.net/addons/transmission"
                },
                "trust": {
                    "level": "verified",
                    "reviewer": "Merlin",
                    "reviewed": "2026-11-18",
                },
                "icon": {
                    "url": (
                        "https://catalog.asuswrt-merlin.net/addons/3006/icons/"
                        "transmission-4.0.6.png"
                    ),
                    "sha256": "1" * 64,
                    "size": 5120,
                    "width": 128,
                    "height": 128,
                },
                "ui": {
                    "type": "external",
                    "url_template": "http://{{router}}:9091/",
                    "label": "Open Transmission",
                    "new_tab": True,
                    "warning_i18n": "addons_ui_external_warning",
                },
                "locales": {
                    "de": {
                        "name": "Transmission",
                        "summary": "Leichter BitTorrent-Client",
                        "description": (
                            "Transmission ist ein schlanker BitTorrent-Client "
                            "mit Weboberfläche. Dieser kuratierte Build läuft "
                            "als Hintergrunddienst und speichert Konfiguration "
                            "und Downloads auf dem USB-Speicher des Routers."
                        ),
                    }
                },
                "versions": [
                    {
                        "version": "4.0.6",
                        "released": "2026-11-20",
                        "min_fw": "3006.102.9_1-gnuton1",
                        "max_fw": "3006.102.99_99-gnuton1",
                        "models": [
                            "GT-BE98",
                            "RT-BE58U",
                            "RT-BE82U",
                            "RT-BE82M",
                        ],
                        "arch": ["aarch64"],
                        "compat": {
                            "kernel": {"min": "4.19.0", "max": "4.19.999"},
                            "libc": {"family": "glibc", "min": "2.27"},
                            "entware_arch": "aarch64-3.10",
                            "addon_api": {"min": 1, "max": 1},
                        },
                        "artifact_type": "bundle",
                        "dependency_mode": "private-bundle",
                        "url": (
                            "https://catalog.asuswrt-merlin.net/addons/3006/"
                            "artifacts/merlin.transmission/4.0.6/"
                            "transmission-4.0.6.tar.gz"
                        ),
                        "sha256": "2" * 64,
                        "size": 3251200,
                        "signature": "",
                        "key_id": TEST_KEY_ID,
                        "dependencies": [
                            {
                                "name": "libevent",
                                "version": "2.1.12-1",
                                "sha256": "3" * 64,
                            }
                        ],
                        "dependency_lock": {
                            "lock_version": 1,
                            "generated": "2026-11-20T09:00:00Z",
                            "arch": "aarch64",
                            "install_mode": "embedded-in-bundle",
                            "mirrors": [],
                            "closure": [
                                {
                                    "name": "libevent",
                                    "version": "2.1.12-1",
                                    "arch": "aarch64",
                                    "kind": "ipk",
                                    "size": 187334,
                                    "sha256": "3" * 64,
                                    "bundle_dir": (
                                        "files/deps/libevent-2.1.12-1"
                                    ),
                                    "files": [
                                        {
                                            "path": "lib/libevent-2.1.so.7",
                                            "size": 187334,
                                            "sha256": (
                                                "35333333333333333333333333333333"
                                                "33333333333333333333333333333333"
                                            ),
                                        },
                                        {
                                            "path": "lib/libevent_core-2.1.so.7",
                                            "size": 120000,
                                            "sha256": (
                                                "35433333333333333333333333333333"
                                                "33333333333333333333333333333333"
                                            ),
                                        },
                                    ],
                                    "depends": [],
                                }
                            ],
                        },
                        "conflicts": ["transmission-daemon"],
                        "provides": ["transmission"],
                        "permissions": [
                            {
                                "id": "service.background",
                                "risk": "medium",
                                "consent": "install",
                                "i18n": "addons_perm_service_background",
                                "purpose": (
                                    "Runs the BitTorrent client as a "
                                    "background service."
                                ),
                                "params": {
                                    "service": "transmission",
                                    "run_as": "addon",
                                    "autostart": True,
                                },
                            },
                            {
                                "id": "network.open_port",
                                "risk": "medium",
                                "consent": "install",
                                "i18n": "addons_perm_open_lan_port",
                                "purpose": "Web interface and RPC on the LAN.",
                                "params": {
                                    "protocol": "tcp",
                                    "port": 9091,
                                    "scope": "lan",
                                },
                            },
                            {
                                "id": "network.open_port",
                                "risk": "high",
                                "consent": "step_up",
                                "i18n": "addons_perm_open_wan_port",
                                "purpose": (
                                    "Incoming BitTorrent peer connections."
                                ),
                                "params": {
                                    "protocol": "udp",
                                    "port": 51413,
                                    "scope": "wan",
                                },
                            },
                            {
                                "id": "storage.write",
                                "risk": "medium",
                                "consent": "install",
                                "i18n": "addons_perm_storage_write",
                                "purpose": (
                                    "Stores downloads and configuration on "
                                    "USB storage."
                                ),
                                "params": {
                                    "path": "data/merlin.transmission",
                                    "persistent": True,
                                    "estimate_bytes": 1073741824,
                                },
                            },
                            {
                                "id": "usb",
                                "risk": "medium",
                                "consent": "install",
                                "i18n": "addons_perm_usb",
                                "purpose": (
                                    "Requires a mounted USB filesystem."
                                ),
                                "params": {
                                    "min_free_mb": 512,
                                    "filesystems": ["ext4", "ext3"],
                                },
                            },
                            {
                                "id": "dns.record",
                                "risk": "high",
                                "consent": "step_up",
                                "i18n": "addons_perm_dns_record",
                                "purpose": (
                                    "Publishes transmission.lan on the LAN."
                                ),
                                "params": {
                                    "name": "transmission.lan",
                                    "type": "A",
                                    "value": "{{router.lan_ip}}",
                                    "ttl": 300,
                                },
                            },
                        ],
                        "service": {
                            "type": "supervised",
                            "exec": "files/bin/transmission-daemon",
                            "args": ["-f", "-g", "{{data}}/config"],
                            "env": {
                                "LD_LIBRARY_PATH": (
                                    "{{release}}/files/deps/"
                                    "libevent-2.1.12-1/lib"
                                )
                            },
                            "user": "addon",
                            "autostart": True,
                            "health": {
                                "type": "tcp",
                                "host": "127.0.0.1",
                                "port": 9091,
                                "timeout_ms": 2000,
                            },
                            "restart": {
                                "policy": "on-failure",
                                "max_retries": 3,
                                "backoff_ms": 2000,
                            },
                        },
                        "config_schema": [
                            {
                                "key": "rpc_port",
                                "type": "port",
                                "label_i18n": "addons_tx_rpc_port",
                                "default": 9091,
                                "min": 1024,
                                "max": 65535,
                                "restart": True,
                            },
                            {
                                "key": "download_dir",
                                "type": "path",
                                "label_i18n": "addons_tx_download_dir",
                                "default": "downloads",
                                "scope": "data",
                                "writable": True,
                            },
                        ],
                        "firewall": {
                            "wan_exposure": True,
                            "rules": [
                                {
                                    "op": "open_lan_port",
                                    "protocol": "tcp",
                                    "port": 9091,
                                    "family": "ipv4",
                                    "purpose": "Web UI",
                                },
                                {
                                    "op": "open_wan_port",
                                    "protocol": "udp",
                                    "port": 51413,
                                    "family": "ipv4",
                                    "purpose": "BitTorrent peer traffic",
                                    "consent": "step_up",
                                },
                                {
                                    "op": "join_chain",
                                    "chain": "ADDONS_INPUT",
                                },
                            ],
                        },
                        "dns": {
                            "ownership": ["transmission.lan"],
                            "records": [
                                {
                                    "op": "host_record",
                                    "name": "transmission.lan",
                                    "type": "A",
                                    "value": "{{router.lan_ip}}",
                                    "ttl": 300,
                                }
                            ],
                            "forwarders": [],
                        },
                        "hooks": {
                            "post_install": {
                                "path": "hooks/post-install.sh",
                                "timeout": 60,
                            },
                            "pre_start": {
                                "path": "hooks/pre-start.sh",
                                "timeout": 30,
                            },
                        },
                        "backup_paths": [
                            "data/merlin.transmission/config"
                        ],
                        "update_policy": "security",
                        "breaking": False,
                        "manual_update": False,
                        "security": False,
                        "changelog": (
                            "First curated release. Runs Transmission 4.0.6 "
                            "with a LAN-only web interface and an opt-in WAN "
                            "peer port."
                        ),
                        "locales": {
                            "de": {
                                "changelog": (
                                    "Erste kuratierte Version. Transmission "
                                    "4.0.6 mit Webinterface nur im LAN und "
                                    "optionalem WAN-Peer-Port."
                                )
                            }
                        },
                    }
                ],
            }
        ],
    }


def build_valid_index(
    *,
    serial: int = 1042,
    generated: str = FIXED_GENERATED,
    expires: str = FIXED_EXPIRES,
    channel: str = "stable",
    line: str = "3006",
) -> dict[str, Any]:
    document = _base_index()
    document["serial"] = serial
    document["generated"] = generated
    document["expires"] = expires
    document["channel"] = channel
    document["line"] = line
    version = document["addons"][0]["versions"][0]
    version["signature"] = sign_artifact(version["sha256"])
    return resign_index(document)


def build_valid_revocations(
    catalog_index: Mapping[str, Any] | None = None,
    *,
    serial: int = 88,
    generated: str = FIXED_REVOCATION_GENERATED,
    expires: str = FIXED_REVOCATION_EXPIRES,
    channel: str = "stable",
    line: str = "3006",
) -> dict[str, Any]:
    del catalog_index
    document = {
        "schema": 1,
        "line": line,
        "channel": channel,
        "serial": serial,
        "generated": generated,
        "expires": expires,
        "key_id": TEST_KEY_ID,
        "signature": "",
        "revocations": [
            {
                "id": "merlin.transmission",
                "publisher": "Merlin",
                "versions": ["4.0.6"],
                "severity": "critical",
                "reason": "security",
                "summary": (
                    "Remote code execution in the RPC endpoint."
                ),
                "cve": "CVE-2026-00000",
                "fixed_in": "4.0.7",
                "action": "stop_and_block",
                "issued": "2026-12-03T12:00:00Z",
                "url": (
                    "https://catalog.asuswrt-merlin.net/advisories/TX-2026-01"
                ),
            }
        ],
    }
    return resign_revocations(document)


def addon_document(index: Mapping[str, Any]) -> Mapping[str, Any]:
    addons = index.get("addons")
    if not isinstance(addons, list) or not addons:
        raise ValueError("index has no addon")
    return addons[0]


def version_document(index: Mapping[str, Any]) -> Mapping[str, Any]:
    versions = addon_document(index).get("versions")
    if not isinstance(versions, list) or not versions:
        raise ValueError("addon has no version")
    return versions[0]


def bad_signature_index() -> dict[str, Any]:
    document = build_valid_index()
    document["signature"] = base64.b64encode(bytes(64)).decode("ascii")
    return document


def expired_index(now: _dt.datetime = FIXED_NOW) -> dict[str, Any]:
    generated = now - _dt.timedelta(days=10)
    expires = now - _dt.timedelta(days=1)
    document = build_valid_index(
        generated=_format_timestamp(generated),
        expires=_format_timestamp(expires),
    )
    return document


def unstable_trust_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["trust"]["level"] = "community"
    return resign_index(document)


def bad_dns_index() -> dict[str, Any]:
    document = build_valid_index()
    version = version_document(document)
    version["dns"]["records"][0]["name"] = "bank.com"
    version["dns"]["ownership"] = ["bank.com"]
    for permission in version["permissions"]:
        if permission.get("id") == "dns.record":
            permission["params"]["name"] = "bank.com"
    return resign_index(document)


def bad_hash_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["sha256"] = "A" * 64
    return resign_index(document)


def oversized_fields_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["summary"] = "x" * 161
    return resign_index(document)


def duplicate_keys_bytes() -> bytes:
    document = build_valid_index()
    text = canonical.dumps(document)
    # Add a second top-level "schema" member.  The parser must reject the
    # duplicate before canonicalization or signature verification.
    return ("{" + '"schema":1,' + text[1:]).encode("utf-8")


def duplicate_addon_id_index() -> dict[str, Any]:
    document = build_valid_index()
    addon = copy.deepcopy(addon_document(document))
    document["addons"].append(addon)
    return resign_index(document)


def duplicate_version_index() -> dict[str, Any]:
    document = build_valid_index()
    versions = addon_document(document)["versions"]
    duplicate = copy.deepcopy(versions[0])
    duplicate["released"] = "2026-11-21"
    versions.append(duplicate)
    return resign_index(document)


def bad_permission_index() -> dict[str, Any]:
    """DNS record permission disagrees with the DNS record TTL."""

    document = build_valid_index()
    version = version_document(document)
    for permission in version["permissions"]:
        if permission.get("id") == "dns.record":
            permission["params"]["ttl"] = 600
    return resign_index(document)


def bad_firewall_index() -> dict[str, Any]:
    """WAN permission has no matching open_wan_port rule."""

    document = build_valid_index()
    version = version_document(document)
    version["firewall"]["rules"] = [
        rule
        for rule in version["firewall"]["rules"]
        if rule.get("op") != "open_wan_port"
    ]
    return resign_index(document)


def bad_closure_index() -> dict[str, Any]:
    """Direct dependency hash disagrees with the signed closure."""

    document = build_valid_index()
    version = version_document(document)
    version["dependencies"][0]["sha256"] = "7" * 64
    return resign_index(document)


def missing_closure_files_index() -> dict[str, Any]:
    document = build_valid_index()
    version = version_document(document)
    entry = version["dependency_lock"]["closure"][0]
    entry.pop("files", None)
    return resign_index(document)


def bad_artifact_signature_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["signature"] = base64.b64encode(bytes(64)).decode(
        "ascii"
    )
    return resign_index(document)


def unverified_stable_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["trust"] = {
        "level": "unverified",
        "reviewer": "Merlin",
        "reviewed": "2026-11-18",
    }
    version = version_document(document)
    version.pop("signature", None)
    version.pop("key_id", None)
    return resign_index(document)


def models_wildcard_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["models"] = ["*"]
    return resign_index(document)


def future_release_index(now: _dt.datetime = FIXED_NOW) -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["released"] = _format_date(
        now + _dt.timedelta(days=2)
    )
    return resign_index(document)


def long_expiry_index() -> dict[str, Any]:
    document = build_valid_index()
    document["expires"] = "2027-04-04T10:00:00Z"
    return resign_index(document)


def bad_min_manager_index() -> dict[str, Any]:
    document = build_valid_index()
    document["min_manager"] = "1.0"
    return resign_index(document)


def bad_url_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["url"] = (
        "https://catalog.asuswrt-merlin.net/addons/3006/artifacts/../"
        "evil-4.0.6.tar.gz"
    )
    return resign_index(document)


def http_url_index() -> dict[str, Any]:
    document = build_valid_index()
    version = version_document(document)
    version["url"] = version["url"].replace("https://", "http://", 1)
    return resign_index(document)


def wrong_extension_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["url"] = (
        "https://catalog.asuswrt-merlin.net/addons/3006/artifacts/"
        "merlin.transmission/4.0.6/transmission-4.0.6.ipk"
    )
    return resign_index(document)


def bidi_summary_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["summary"] = "Lightweight \u202eBitTorrent client"
    return resign_index(document)


def html_description_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["description"] = (
        "Transmission is <b>lightweight</b>."
    )
    return resign_index(document)


def en_locale_mismatch_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["locales"]["en"] = {"name": "Different"}
    return resign_index(document)


def bad_locale_key_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["locales"]["English"] = {"name": "English"}
    return resign_index(document)


def bad_config_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["config_schema"].append(
        {
            "key": "rpc_password",
            "type": "secret",
            "label_i18n": "addons_tx_rpc_password",
            "default": "hunter2",
        }
    )
    return resign_index(document)


def path_traversal_index() -> dict[str, Any]:
    document = build_valid_index()
    version_document(document)["backup_paths"] = [
        "data/merlin.transmission/../other"
    ]
    return resign_index(document)


def unknown_field_index() -> dict[str, Any]:
    document = build_valid_index()
    addon_document(document)["unexpected"] = True
    return resign_index(document)


def bad_addon_id_index() -> dict[str, Any]:
    document = build_valid_index()
    addon = addon_document(document)
    addon["id"] = "Merlin..transmission-"
    return resign_index(document)


def duplicate_permission_index() -> dict[str, Any]:
    document = build_valid_index()
    version = version_document(document)
    version["permissions"].append(copy.deepcopy(version["permissions"][1]))
    return resign_index(document)


def root_permission_unverified_index() -> dict[str, Any]:
    document = build_valid_index()
    addon = addon_document(document)
    addon["trust"] = {
        "level": "unverified",
        "reviewer": "Merlin",
        "reviewed": "2026-11-18",
    }
    version = version_document(document)
    version["permissions"].append(
        {
            "id": "root",
            "risk": "critical",
            "consent": "step_up",
            "i18n": "addons_perm_root",
            "params": {
                "reason": "Installs a kernel helper.",
                "review_id": "REV-2026-001",
            },
        }
    )
    return resign_index(document)


# ---------------------------------------------------------------------------
# Variant registry
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class InvalidVariant:
    payload: Any
    expected_codes: tuple[str, ...]
    stored_serial: int | None = None
    description: str = ""
    extra_options: Mapping[str, Any] = field(default_factory=dict)


def invalid_variants(
    now: _dt.datetime = FIXED_NOW,
) -> dict[str, InvalidVariant]:
    return {
        "bad_signature": InvalidVariant(
            bad_signature_index(),
            ("E_SIGNATURE_INVALID",),
            description="index signature does not match the payload",
        ),
        "expired": InvalidVariant(
            expired_index(now),
            ("E_EXPIRED",),
            description="validly signed but expired",
        ),
        "serial_rollback": InvalidVariant(
            build_valid_index(serial=1042),
            ("E_ROLLBACK",),
            stored_serial=1043,
            description="stored serial is newer",
        ),
        "unstable_trust": InvalidVariant(
            unstable_trust_index(),
            ("E_TRUST_STABLE",),
            description="community add-on in a stable index",
        ),
        "bad_dns": InvalidVariant(
            bad_dns_index(),
            ("E_DNS",),
            description="public zone in v1 DNS",
        ),
        "duplicate_keys": InvalidVariant(
            duplicate_keys_bytes(),
            ("E_JSON",),
            description="duplicate JSON object key",
        ),
        "bad_hash": InvalidVariant(
            bad_hash_index(),
            ("E_HASH",),
            description="uppercase SHA-256",
        ),
        "oversized_fields": InvalidVariant(
            oversized_fields_index(),
            ("E_LIMIT",),
            description="summary exceeds 160 characters",
        ),
    }


def _format_timestamp(value: _dt.datetime) -> str:
    return value.astimezone(_dt.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")


def _format_date(value: _dt.datetime | _dt.date) -> str:
    if isinstance(value, _dt.datetime):
        return value.astimezone(_dt.timezone.utc).strftime("%Y-%m-%d")
    return value.strftime("%Y-%m-%d")


__all__ = [
    "FIXED_EXPIRES",
    "FIXED_GENERATED",
    "FIXED_NOW",
    "FIXED_REVOCATION_EXPIRES",
    "FIXED_REVOCATION_GENERATED",
    "InvalidVariant",
    "TEST_KEY_ID",
    "TEST_ROOT_KEY_ID",
    "TEST_SEED",
    "addon_document",
    "bad_addon_id_index",
    "bad_artifact_signature_index",
    "bad_closure_index",
    "bad_config_index",
    "bad_dns_index",
    "bad_firewall_index",
    "bad_hash_index",
    "bad_locale_key_index",
    "bad_min_manager_index",
    "bad_permission_index",
    "bad_signature_index",
    "bad_url_index",
    "bidi_summary_index",
    "build_valid_index",
    "build_valid_revocations",
    "duplicate_addon_id_index",
    "duplicate_keys_bytes",
    "duplicate_permission_index",
    "duplicate_version_index",
    "en_locale_mismatch_index",
    "expired_index",
    "future_release_index",
    "html_description_index",
    "http_url_index",
    "invalid_variants",
    "long_expiry_index",
    "missing_closure_files_index",
    "models_wildcard_index",
    "path_traversal_index",
    "resign_index",
    "resign_revocations",
    "root_permission_unverified_index",
    "sign_artifact",
    "sign_bytes",
    "sign_index",
    "sign_revocations",
    "test_private_key",
    "test_public_key_b64",
    "test_public_key_bytes",
    "trusted_keys",
    "unknown_field_index",
    "unstable_trust_index",
    "unverified_stable_index",
    "version_document",
    "wrong_extension_index",
]
