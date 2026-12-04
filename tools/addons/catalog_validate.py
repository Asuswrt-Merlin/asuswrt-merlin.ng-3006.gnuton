#!/usr/bin/env python3
"""Validate and verify the signed AsusWrt-Merlin add-on catalog.

Two document kinds are supported:

* ``index`` - the signed catalog index (``docs/addons/catalog-schema.md`` §4-§18)
* ``revocations`` - the signed revocation feed (§16)

The validator is intentionally strict: unknown fields, duplicate keys, invalid
UTF-8, out-of-range values and cross-field mismatches reject the document.  It
collects every error it can instead of stopping at the first one, and every
error carries a JSON path.

Signature verification implements the restricted canonical JSON profile from
§3.2 and Ed25519 via the Python ``cryptography`` package.  Domain separation and
signature input rules are in §3.3.  The tool also verifies detached
``index.json.sig`` sidecars, inline ``signature``/``signatures`` members, and
artifact signatures over the raw 32-byte SHA-256.

This is catalog review/test tooling, not a production signer.  See
``tools/addons/README.md`` and ``catalog_sign.py --help``.
"""

from __future__ import annotations

import argparse
import base64
import binascii
import datetime as _dt
import ipaddress
import json
import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Iterable, Mapping, Sequence
from urllib.parse import unquote, urlsplit

try:  # support both ``python tools/addons/catalog_validate.py`` and imports
    from . import catalog_canonical as canonical
except ImportError:  # pragma: no cover - exercised by the CLI/tests
    import catalog_canonical as canonical  # type: ignore[no-redef]


# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------

SCHEMA_VERSION = 1
LINES = ("3006", "3004")
CHANNELS = ("stable", "beta")
CATEGORIES = frozenset(
    {
        "media",
        "network",
        "storage",
        "security",
        "monitoring",
        "utilities",
        "development",
        "system",
    }
)
TRUST_LEVELS = ("verified", "community", "unverified")
ARTIFACT_TYPES = ("bundle", "ipk")
DEPENDENCY_MODES = ("private-bundle", "shared-opkg")
UPDATE_POLICIES = ("manual", "security", "auto")
ARCHES = ("aarch64", "armv7", "armv7l", "mips", "mipsle")
RISK_LEVELS = ("low", "medium", "high", "critical")
CONSENT_LEVELS = ("none", "install", "opt_in", "step_up")
SEVERITIES = ("low", "medium", "high", "critical")
REASONS = ("security", "malware", "policy", "broken", "legal")
REVOCATION_ACTIONS = ("warn", "block_update", "block_install", "stop_and_block")
HOOK_NAMES = (
    "pre_install",
    "post_install",
    "pre_start",
    "post_stop",
    "pre_remove",
    "post_remove",
)
PERMISSION_IDS = (
    "service.background",
    "network.open_port",
    "network.outbound",
    "firewall.forward",
    "dns.record",
    "dns.upstream",
    "storage.write",
    "usb",
    "root",
)
SINGLETON_PERMISSIONS = frozenset(
    {"service.background", "storage.write", "usb", "root"}
)

MAX_INDEX_BYTES = 4 * 1024 * 1024
MAX_REVOCATION_BYTES = 1 * 1024 * 1024
MAX_ADDONS = 512
MAX_VERSIONS = 40
MAX_PERMISSIONS = 32
MAX_FIREWALL_RULES = 32
MAX_DNS_RECORDS = 128
MAX_DNS_OWNERSHIP = 64
MAX_DNS_FORWARDERS = 32
MAX_DIRECT_DEPENDENCIES = 64
MAX_CLOSURE_ENTRIES = 256
MAX_CLOSURE_BYTES = 512 * 1024 * 1024
MAX_SCRIPT_PATHS = 32
MAX_CONFIG_FIELDS = 64
MAX_LOCALES = 30
MAX_BACKUP_PATHS = 16
MAX_MODELS = 64
MAX_REVOCATIONS = 8192
MAX_URL = 2048
MAX_ARTIFACT_BYTES = 512 * 1024 * 1024
MAX_ICON_BYTES = 65536
MAX_SERIAL = (1 << 63) - 1
MAX_DEPENDENCY_FILE_BYTES = 512 * 1024 * 1024

# Default catalog host allowlist.  Callers and the CLI can extend it.
DEFAULT_ALLOWED_HOSTS = frozenset(
    {
        "catalog.asuswrt-merlin.net",
        "www.asuswrt-merlin.net",
    }
)

# ---------------------------------------------------------------------------
# Regexes
# ---------------------------------------------------------------------------

ADDON_ID_RE = re.compile(r"^[a-z][a-z0-9-]{0,31}(?:\.[a-z][a-z0-9-]{0,31}){1,2}$")
PACKAGE_NAME_RE = re.compile(r"^[a-z0-9][a-z0-9+.-]{0,63}$")
VERSION_RE = re.compile(
    r"^[0-9]+(?:\.[0-9]+){1,3}(?:[-+~][0-9A-Za-z.+~-]{1,24})?$"
)
FIRMWARE_RE = re.compile(
    r"^(3006|3004)\.([0-9]{1,3})\.([0-9]{1,3})_([0-9]{1,3})-"
    r"([A-Za-z0-9][A-Za-z0-9._-]{0,31})$"
)
SEMVER_RE = re.compile(r"^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$")
KEY_ID_RE = re.compile(r"^[A-Za-z0-9._-]{1,64}$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
LOCALE_RE = re.compile(r"^[a-z]{2,3}(?:-[A-Za-z0-9]{2,8})*$")
DNS_LABEL_RE = re.compile(r"^[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?$")
I18N_RE = re.compile(r"^addons_[a-z0-9_]{1,64}$")
CONFIG_KEY_RE = re.compile(r"^[a-z][a-z0-9_]{0,63}$")
ENV_KEY_RE = re.compile(r"^[A-Z][A-Z0-9_]{0,63}$")
MODEL_RE = re.compile(r"^[A-Z0-9][A-Z0-9_-]{0,31}$")
ENTWARE_ARCH_RE = re.compile(r"^[a-z0-9]+(?:-[a-z0-9.]+)+$")
CVE_RE = re.compile(r"^CVE-[0-9]{4}-[0-9]{4,}$")
RFC3339_RE = re.compile(
    r"^([0-9]{4})-([0-9]{2})-([0-9]{2})T([0-9]{2}):([0-9]{2}):([0-9]{2})Z$"
)
DATE_RE = re.compile(r"^([0-9]{4})-([0-9]{2})-([0-9]{2})$")
URL_SEGMENT_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$")
HTML_ENTITY_RE = re.compile(
    r"&(?:#[0-9]+|#[xX][0-9A-Fa-f]+|[A-Za-z][A-Za-z0-9]{1,31});"
)
SHELL_PATH_RE = re.compile(r"^[A-Za-z0-9._+/-]+$")
BASE64_RE = re.compile(r"^[A-Za-z0-9+/]+={0,2}$")
PORT_PLACEHOLDER_RE = re.compile(r"^port:([a-z][a-z0-9_]{0,31})$")

RISK_ORDER = {name: index for index, name in enumerate(RISK_LEVELS)}
CONSENT_ORDER = {name: index for index, name in enumerate(CONSENT_LEVELS)}
ACTION_ORDER = {
    name: index for index, name in enumerate(
        ("warn", "block_update", "block_install", "stop_and_block")
    )
}
SEVERITY_DEFAULT_ACTION = {
    "low": "warn",
    "medium": "warn",
    "high": "block_update",
    "critical": "stop_and_block",
}

RISK_FLOORS = {
    "service.background": "medium",
    "network.open_port": "medium",
    "network.outbound": "medium",
    "firewall.forward": "high",
    "dns.record": "high",
    "dns.upstream": "high",
    "storage.write": "medium",
    "usb": "medium",
    "root": "critical",
}
CONSENT_FLOORS = {
    "service.background": "install",
    "network.open_port": "install",
    "network.outbound": "install",
    "firewall.forward": "step_up",
    "dns.record": "step_up",
    "dns.upstream": "step_up",
    "storage.write": "install",
    "usb": "install",
    "root": "step_up",
}

RESERVED_DNS_NAMES = (
    "router.asus.com",
    "asus.com",
    "asuscomm.com",
    "localhost",
)
RESERVED_DNS_EXACT = ("local", "arpa")


# ---------------------------------------------------------------------------
# Errors
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class ValidationError:
    code: str
    path: str
    message: str

    def as_dict(self) -> dict[str, str]:
        return {"code": self.code, "path": self.path, "message": self.message}


def _path_key(parent: str, key: str) -> str:
    if isinstance(key, str) and canonical.KEY_RE.match(key):
        return f"{parent}.{key}"
    return f"{parent}[{key!r}]"


def _sort_errors(errors: Iterable[ValidationError]) -> list[ValidationError]:
    return sorted(errors, key=lambda item: (item.path, item.code, item.message))


# ---------------------------------------------------------------------------
# Time and small value helpers
# ---------------------------------------------------------------------------


def parse_rfc3339(value: str) -> _dt.datetime:
    match = RFC3339_RE.fullmatch(value) if isinstance(value, str) else None
    if match is None:
        raise ValueError("expected RFC 3339 UTC YYYY-MM-DDTHH:MM:SSZ")
    year, month, day, hour, minute, second = (int(part) for part in match.groups())
    return _dt.datetime(
        year, month, day, hour, minute, second, tzinfo=_dt.timezone.utc
    )


def parse_date(value: str) -> _dt.date:
    match = DATE_RE.fullmatch(value) if isinstance(value, str) else None
    if match is None:
        raise ValueError("expected YYYY-MM-DD")
    year, month, day = (int(part) for part in match.groups())
    return _dt.date(year, month, day)


def utcnow() -> _dt.datetime:
    return _dt.datetime.now(tz=_dt.timezone.utc)


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _parse_semver(value: str) -> tuple[int, int, int] | None:
    match = SEMVER_RE.fullmatch(value) if isinstance(value, str) else None
    if match is None:
        return None
    return tuple(int(part) for part in match.groups())  # type: ignore[return-value]


def _parse_firmware(value: str) -> tuple[str, tuple[int, int, int]] | None:
    match = FIRMWARE_RE.fullmatch(value) if isinstance(value, str) else None
    if match is None:
        return None
    line = match.group(1)
    numbers = (int(match.group(2)), int(match.group(3)), int(match.group(4)))
    return line, numbers


def _version_numbers(value: str) -> tuple[int, ...] | None:
    """Numeric part of a catalog/Entware version, for ordering only."""

    if not isinstance(value, str):
        return None
    match = re.fullmatch(
        r"([0-9]+(?:\.[0-9]+){1,3})(?:[-+~][0-9A-Za-z.+~-]{1,24})?", value
    )
    if match is None:
        return None
    return tuple(int(part) for part in match.group(1).split("."))


def _version_at_least(left: str, right: str) -> bool:
    left_numbers = _version_numbers(left)
    right_numbers = _version_numbers(right)
    if left_numbers is None or right_numbers is None:
        return False
    width = max(len(left_numbers), len(right_numbers))
    return left_numbers + (0,) * (width - len(left_numbers)) >= right_numbers + (
        0,
    ) * (width - len(right_numbers))


def _decode_base64_exact(value: str, size: int) -> bytes:
    if not isinstance(value, str):
        raise ValueError("expected a base64 string")
    if not value or len(value) > 128:
        raise ValueError("base64 value has an invalid length")
    if not BASE64_RE.fullmatch(value):
        raise ValueError("invalid standard base64 with padding")
    try:
        raw = base64.b64decode(value, validate=True)
    except (binascii.Error, ValueError) as exc:
        raise ValueError("invalid base64") from exc
    if len(raw) != size:
        raise ValueError(f"decoded value is {len(raw)} bytes, expected {size}")
    return raw


def _encode_base64(raw: bytes) -> str:
    return base64.b64encode(raw).decode("ascii")


def _decode_signature(value: str) -> bytes:
    return _decode_base64_exact(value, 64)


def _decode_public_key(value: str) -> bytes:
    return _decode_base64_exact(value, 32)


def _host_allowed(host: str, allowed_hosts: Iterable[str]) -> bool:
    host = host.lower().rstrip(".")
    for entry in allowed_hosts:
        candidate = entry.lower().rstrip(".")
        if host == candidate or host.endswith("." + candidate):
            return True
    return False


def _valid_hostname(host: str) -> bool:
    if not host or len(host) > 253:
        return False
    try:
        ipaddress.ip_address(host)
        return True
    except ValueError:
        pass
    labels = host.rstrip(".").split(".")
    if len(labels) < 2:
        return False
    for label in labels:
        if not 1 <= len(label) <= 63:
            return False
        if DNS_LABEL_RE.fullmatch(label.lower()) is None:
            return False
    return True


def _is_forbidden_address(address: ipaddress._BaseAddress) -> bool:
    return (
        address.is_loopback
        or address.is_link_local
        or address.is_multicast
        or address.is_unspecified
    )


def _entware_arch_matches(arch: str, entware_arch: str) -> bool:
    base = entware_arch.split("-", 1)[0]
    if base == arch:
        return True
    if arch in ("armv7", "armv7l"):
        return base in ("armv7", "armv7l", "armv7sf")
    if arch == "mipsle":
        return base in ("mipsle", "mipsel")
    return False


# ---------------------------------------------------------------------------
# Trusted keys and signature verification
# ---------------------------------------------------------------------------


@dataclass(frozen=True)
class TrustedKey:
    key_id: str
    public_key: bytes
    roles: frozenset[str] = frozenset(
        {"index", "artifact", "revocations", "root"}
    )
    not_before: _dt.datetime | None = None
    not_after: _dt.datetime | None = None
    status: str = "active"


def _parse_optional_time(value: Any, label: str) -> _dt.datetime | None:
    if value is None:
        return None
    if not isinstance(value, str):
        raise ValueError(f"{label} must be an RFC 3339 UTC string")
    return parse_rfc3339(value)


def _trusted_key_from_mapping(key_id: str, value: Mapping[str, Any]) -> TrustedKey:
    if not KEY_ID_RE.fullmatch(key_id):
        raise ValueError(f"invalid key_id {key_id!r}")
    public_value = value.get("public_key")
    if isinstance(public_value, (bytes, bytearray)):
        public_bytes = bytes(public_value)
        if len(public_bytes) != 32:
            raise ValueError(f"public key for {key_id} must be 32 bytes")
    elif isinstance(public_value, str):
        public_bytes = _decode_public_key(public_value)
    else:
        raise ValueError(f"public key for {key_id} is missing")
    roles_value = value.get("roles")
    if roles_value is None:
        roles = frozenset({"index", "artifact", "revocations", "root"})
    else:
        if not isinstance(roles_value, (list, tuple, set)) or not roles_value:
            raise ValueError(f"roles for {key_id} must be a non-empty array")
        roles = frozenset(str(role) for role in roles_value)
        unknown = roles - {"index", "artifact", "revocations", "root"}
        if unknown:
            raise ValueError(f"unknown roles for {key_id}: {sorted(unknown)}")
    status = value.get("status", "active")
    if not isinstance(status, str):
        raise ValueError(f"status for {key_id} must be a string")
    return TrustedKey(
        key_id=key_id,
        public_key=public_bytes,
        roles=roles,
        not_before=_parse_optional_time(value.get("not_before"), "not_before"),
        not_after=_parse_optional_time(value.get("not_after"), "not_after"),
        status=status,
    )


def normalize_trusted_keys(
    value: Mapping[str, Any] | Sequence[Any] | None,
) -> dict[str, TrustedKey] | None:
    """Normalize a trust store to ``{key_id: TrustedKey}``.

    Accepted forms:

    * ``{"key-id": "<base64 32-byte public key>"}``
    * ``{"key-id": {"public_key": "...", "roles": [...], ...}}``
    * ``{"keys": [{"key_id": "...", "public_key": "...", ...}]}``
    * a list of mappings with ``key_id``/``public_key``
    * already-normalized ``{key_id: TrustedKey}``
    """

    if value is None:
        return None
    if isinstance(value, Mapping) and set(value.keys()) == {"keys"}:
        value = value["keys"]  # type: ignore[assignment]

    result: dict[str, TrustedKey] = {}
    if isinstance(value, Mapping):
        items = value.items()
        for key_id, entry in items:
            if not isinstance(key_id, str):
                raise ValueError("trusted key ids must be strings")
            if isinstance(entry, TrustedKey):
                result[key_id] = entry
            elif isinstance(entry, (bytes, bytearray)):
                raw = bytes(entry)
                if len(raw) != 32:
                    raise ValueError(f"public key for {key_id} must be 32 bytes")
                result[key_id] = TrustedKey(key_id, raw)
            elif isinstance(entry, str):
                result[key_id] = TrustedKey(
                    key_id, _decode_public_key(entry)
                )
            elif isinstance(entry, Mapping):
                result[key_id] = _trusted_key_from_mapping(key_id, entry)
            else:
                raise ValueError(f"unsupported trusted key entry for {key_id}")
        return result

    if isinstance(value, Sequence) and not isinstance(value, (str, bytes, bytearray)):
        for entry in value:
            if not isinstance(entry, Mapping):
                raise ValueError("trusted key entries must be objects")
            key_id = entry.get("key_id")
            if not isinstance(key_id, str):
                raise ValueError("trusted key entry is missing key_id")
            result[key_id] = _trusted_key_from_mapping(key_id, entry)
        return result

    raise ValueError("unsupported trusted key store shape")


def _key_state_error(
    key: TrustedKey, role: str, now: _dt.datetime
) -> tuple[str, str] | None:
    if key.status != "active":
        return (
            "E_SIGNATURE_KEY_INACTIVE",
            f"key {key.key_id!r} has status {key.status!r}",
        )
    if role not in key.roles:
        return (
            "E_SIGNATURE_KEY_ROLE",
            f"key {key.key_id!r} does not have the {role!r} role",
        )
    if key.not_before is not None and now < key.not_before:
        return (
            "E_SIGNATURE_KEY_INACTIVE",
            f"key {key.key_id!r} is not valid before "
            f"{key.not_before.isoformat().replace('+00:00', 'Z')}",
        )
    if key.not_after is not None and now >= key.not_after:
        return (
            "E_SIGNATURE_KEY_INACTIVE",
            f"key {key.key_id!r} expired at "
            f"{key.not_after.isoformat().replace('+00:00', 'Z')}",
        )
    return None


def _ed25519_public_key(raw: bytes) -> Any:
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey

    return Ed25519PublicKey.from_public_bytes(raw), InvalidSignature


def _verify_ed25519(public_key: bytes, signature: bytes, message: bytes) -> bool:
    try:
        key, invalid_signature = _ed25519_public_key(public_key)
        key.verify(signature, message)
        return True
    except Exception:  # InvalidSignature and malformed key both fail closed
        return False


@dataclass(frozen=True)
class _SignatureEntry:
    key_id: str
    value: bytes
    encoded: str
    path: str


def _signature_entries(
    document: Mapping[str, Any], errors: list[ValidationError]
) -> list[_SignatureEntry]:
    """Extract primary + extra inline signatures and validate their encoding."""

    entries: list[_SignatureEntry] = []
    primary_value = document.get("signature")
    primary_key = document.get("key_id")
    primary_path = "$.signature"
    if primary_value is None:
        errors.append(
            ValidationError(
                "E_SIGNATURE_REQUIRED",
                primary_path,
                "the document signature is mandatory",
            )
        )
    else:
        if not isinstance(primary_value, str):
            errors.append(
                ValidationError(
                    "E_SIGNATURE_FORMAT",
                    primary_path,
                    "signature must be a base64 string",
                )
            )
        else:
            try:
                raw = _decode_signature(primary_value)
            except ValueError as exc:
                errors.append(
                    ValidationError(
                        "E_SIGNATURE_FORMAT", primary_path, str(exc)
                    )
                )
            else:
                if not isinstance(primary_key, str) or not KEY_ID_RE.fullmatch(
                    primary_key
                ):
                    errors.append(
                        ValidationError(
                            "E_SIGNATURE_KEY_REQUIRED",
                            "$.key_id",
                            "signature requires a valid key_id",
                        )
                    )
                else:
                    entries.append(
                        _SignatureEntry(
                            primary_key, raw, primary_value, primary_path
                        )
                    )

    signatures = document.get("signatures")
    if signatures is not None:
        if not isinstance(signatures, list):
            errors.append(
                ValidationError(
                    "E_SIGNATURE_FORMAT",
                    "$.signatures",
                    "signatures must be an array",
                )
            )
        elif len(signatures) > 4:
            errors.append(
                ValidationError(
                    "E_LIMIT",
                    "$.signatures",
                    "signatures may contain at most 4 entries",
                )
            )
        else:
            seen: dict[str, bytes] = {}
            for index, entry in enumerate(signatures):
                path = f"$.signatures[{index}]"
                if not isinstance(entry, Mapping):
                    errors.append(
                        ValidationError(
                            "E_TYPE", path, "signature entry must be an object"
                        )
                    )
                    continue
                unknown = set(entry) - {"key_id", "alg", "value"}
                if unknown:
                    errors.append(
                        ValidationError(
                            "E_UNKNOWN_FIELD",
                            path,
                            f"unknown signature fields: {sorted(unknown)}",
                        )
                    )
                key_id = entry.get("key_id")
                alg = entry.get("alg")
                value = entry.get("value")
                if not isinstance(key_id, str) or not KEY_ID_RE.fullmatch(key_id):
                    errors.append(
                        ValidationError(
                            "E_SIGNATURE_KEY_REQUIRED",
                            _path_key(path, "key_id"),
                            "invalid or missing key_id",
                        )
                    )
                    continue
                if alg != "Ed25519":
                    errors.append(
                        ValidationError(
                            "E_SIGNATURE_ALG",
                            _path_key(path, "alg"),
                            "schema 1 only supports Ed25519",
                        )
                    )
                if not isinstance(value, str):
                    errors.append(
                        ValidationError(
                            "E_SIGNATURE_FORMAT",
                            _path_key(path, "value"),
                            "signature value must be a base64 string",
                        )
                    )
                    continue
                try:
                    raw = _decode_signature(value)
                except ValueError as exc:
                    errors.append(
                        ValidationError(
                            "E_SIGNATURE_FORMAT",
                            _path_key(path, "value"),
                            str(exc),
                        )
                    )
                    continue
                if key_id in seen:
                    if seen[key_id] != raw:
                        errors.append(
                            ValidationError(
                                "E_SIGNATURE_DISAGREEMENT",
                                _path_key(path, "value"),
                                f"conflicting signatures for key {key_id!r}",
                            )
                        )
                    continue
                seen[key_id] = raw
                entries.append(
                    _SignatureEntry(
                        key_id, raw, value, _path_key(path, "value")
                    )
                )

    # A primary signature and an extra signature for the same key may not
    # disagree.  Identical values are redundant but harmless.
    by_key: dict[str, bytes] = {}
    for entry in entries:
        previous = by_key.get(entry.key_id)
        if previous is not None and previous != entry.value:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_DISAGREEMENT",
                    entry.path,
                    f"conflicting signatures for key {entry.key_id!r}",
                )
            )
        by_key.setdefault(entry.key_id, entry.value)
    return entries


def _sidecar_entries(
    sidecar: Any,
    default_key_id: str | None,
    errors: list[ValidationError],
) -> list[_SignatureEntry]:
    """Parse a detached sidecar (raw base64 or the inline JSON shape)."""

    if sidecar is None:
        return []
    if isinstance(sidecar, (bytes, bytearray)) and len(sidecar) == 64:
        # A detached signature may be a raw 64-byte Ed25519 signature.  Prefer
        # the textual/base64 interpretation when it is unambiguous.
        textual = True
        try:
            candidate = bytes(sidecar).decode("utf-8").strip()
            _decode_signature(candidate)
        except (UnicodeDecodeError, ValueError):
            textual = False
            candidate = ""
        if not textual:
            if default_key_id is None:
                errors.append(
                    ValidationError(
                        "E_SIGNATURE_KEY_REQUIRED",
                        "$.sig",
                        "raw detached signature requires an inline key_id",
                    )
                )
                return []
            raw = bytes(sidecar)
            return [
                _SignatureEntry(
                    default_key_id,
                    raw,
                    base64.b64encode(raw).decode("ascii"),
                    "$.sig",
                )
            ]
    if isinstance(sidecar, Mapping):
        payload: Any = sidecar
    elif isinstance(sidecar, (bytes, bytearray, str)):
        text = (
            sidecar.decode("utf-8", "strict")
            if isinstance(sidecar, (bytes, bytearray))
            else sidecar
        )
        text = text.strip()
        if not text:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_FORMAT", "$.sig", "detached signature is empty"
                )
            )
            return []
        if text.startswith("{"):
            try:
                payload = canonical.loads(text, max_bytes=64 * 1024)
            except canonical.CanonicalJSONError as exc:
                errors.append(
                    ValidationError(
                        "E_SIGNATURE_FORMAT", "$.sig", str(exc)
                    )
                )
                return []
        else:
            payload = text
    else:
        errors.append(
            ValidationError(
                "E_SIGNATURE_FORMAT",
                "$.sig",
                "unsupported detached signature representation",
            )
        )
        return []

    chunks: list[Any]
    if isinstance(payload, str):
        chunks = [payload]
    elif isinstance(payload, Mapping):
        if "signatures" in payload:
            signatures = payload.get("signatures")
            if not isinstance(signatures, list):
                errors.append(
                    ValidationError(
                        "E_SIGNATURE_FORMAT",
                        "$.sig.signatures",
                        "signatures must be an array",
                    )
                )
                return []
            chunks = signatures
        elif "signature" in payload:
            chunks = [payload]
        elif "value" in payload:
            chunks = [payload]
        else:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_FORMAT",
                    "$.sig",
                    "detached signature object has no signature value",
                )
            )
            return []
    elif isinstance(payload, list):
        chunks = payload
    else:
        errors.append(
            ValidationError(
                "E_SIGNATURE_FORMAT", "$.sig", "unsupported detached signature"
            )
        )
        return []

    result: list[_SignatureEntry] = []
    for index, chunk in enumerate(chunks):
        path = f"$.sig[{index}]" if len(chunks) > 1 else "$.sig"
        if isinstance(chunk, str):
            key_id = default_key_id
            alg = "Ed25519"
            value = chunk
        elif isinstance(chunk, Mapping):
            key_id = chunk.get("key_id", default_key_id)
            alg = chunk.get("alg", "Ed25519")
            value = chunk.get("value", chunk.get("signature"))
        else:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_FORMAT", path, "invalid detached signature entry"
                )
            )
            continue
        if alg != "Ed25519":
            errors.append(
                ValidationError(
                    "E_SIGNATURE_ALG", path, "schema 1 only supports Ed25519"
                )
            )
            continue
        if not isinstance(key_id, str) or not KEY_ID_RE.fullmatch(key_id):
            errors.append(
                ValidationError(
                    "E_SIGNATURE_KEY_REQUIRED",
                    path,
                    "detached signature requires a valid key_id",
                )
            )
            continue
        if not isinstance(value, str):
            errors.append(
                ValidationError(
                    "E_SIGNATURE_FORMAT", path, "signature value must be a string"
                )
            )
            continue
        try:
            raw = _decode_signature(value)
        except ValueError as exc:
            errors.append(
                ValidationError("E_SIGNATURE_FORMAT", path, str(exc))
            )
            continue
        result.append(_SignatureEntry(key_id, raw, value, path))
    return result


def _check_sidecar_agreement(
    inline: Sequence[_SignatureEntry],
    detached: Sequence[_SignatureEntry],
    errors: list[ValidationError],
) -> None:
    by_key: dict[str, _SignatureEntry] = {}
    for entry in inline:
        by_key.setdefault(entry.key_id, entry)
    for entry in detached:
        inline_entry = by_key.get(entry.key_id)
        if inline_entry is None:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_DISAGREEMENT",
                    entry.path,
                    f"detached signature uses key {entry.key_id!r} that has "
                    "no inline signature",
                )
            )
        elif inline_entry.value != entry.value:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_DISAGREEMENT",
                    entry.path,
                    "detached signature disagrees with the inline signature",
                )
            )


def verify_document_signatures(
    document: Mapping[str, Any],
    *,
    domain: str,
    role: str,
    trusted_keys: Mapping[str, Any] | Sequence[Any] | None,
    sidecar: Any = None,
    now: _dt.datetime | None = None,
) -> list[ValidationError]:
    """Verify inline and detached signatures for a signed catalog document.

    With ``trusted_keys=None`` this only validates signature syntax, which is
    useful for structural validation.  At least one inline signature must
    verify against a trusted, currently active key with ``role``.  Detached
    sidecars are optional, but when present they must describe exactly the same
    signature bytes as the inline document.
    """

    errors: list[ValidationError] = []
    if not isinstance(document, Mapping):
        return [
            ValidationError("E_TYPE", "$", "signed document must be an object")
        ]
    entries = _signature_entries(document, errors)

    primary_key = document.get("key_id")
    default_key = primary_key if isinstance(primary_key, str) else None
    detached = _sidecar_entries(sidecar, default_key, errors)
    _check_sidecar_agreement(entries, detached, errors)

    if trusted_keys is None:
        return errors

    try:
        trusted = normalize_trusted_keys(trusted_keys)
    except ValueError as exc:
        errors.append(
            ValidationError("E_TRUSTED_KEYS", "$", f"invalid trust store: {exc}")
        )
        return errors
    assert trusted is not None
    current = now or utcnow()

    try:
        message = canonical.signature_input_bytes(document, domain)
    except canonical.CanonicalJSONError as exc:
        errors.append(
            ValidationError("E_CANONICAL", exc.path, exc.message)
        )
        return errors

    valid = 0
    failures: list[ValidationError] = []
    seen: set[tuple[str, str]] = set()
    for entry in entries:
        marker = (entry.key_id, entry.encoded)
        if marker in seen:
            continue
        seen.add(marker)
        key = trusted.get(entry.key_id)
        if key is None:
            failures.append(
                ValidationError(
                    "E_SIGNATURE_UNTRUSTED_KEY",
                    entry.path,
                    f"key {entry.key_id!r} is not trusted",
                )
            )
            continue
        state_error = _key_state_error(key, role, current)
        if state_error is not None:
            failures.append(
                ValidationError(state_error[0], entry.path, state_error[1])
            )
            continue
        if _verify_ed25519(key.public_key, entry.value, message):
            valid += 1
        else:
            failures.append(
                ValidationError(
                    "E_SIGNATURE_INVALID",
                    entry.path,
                    f"Ed25519 signature with key {entry.key_id!r} is invalid",
                )
            )

    if valid == 0:
        if failures:
            errors.extend(failures)
        elif entries:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_UNTRUSTED_KEY",
                    "$.signature",
                    "no signature could be verified with a trusted key",
                )
            )
        else:
            errors.append(
                ValidationError(
                    "E_SIGNATURE_REQUIRED",
                    "$.signature",
                    "no usable signature is present",
                )
            )
    return errors


def verify_artifact_signature(
    sha256: str | bytes,
    signature: str,
    key_id: str,
    *,
    trusted_keys: Mapping[str, Any] | Sequence[Any] | None,
    now: _dt.datetime | None = None,
) -> list[ValidationError]:
    """Verify an artifact signature over the raw 32-byte SHA-256."""

    errors: list[ValidationError] = []
    if isinstance(sha256, str):
        if not SHA256_RE.fullmatch(sha256):
            return [
                ValidationError(
                    "E_HASH", "$.sha256", "expected lowercase 64-hex SHA-256"
                )
            ]
        digest = bytes.fromhex(sha256)
    else:
        digest = bytes(sha256)
        if len(digest) != 32:
            return [
                ValidationError(
                    "E_HASH", "$.sha256", "SHA-256 must be 32 raw bytes"
                )
            ]
    try:
        raw_signature = _decode_signature(signature)
    except ValueError as exc:
        return [
            ValidationError("E_SIGNATURE_FORMAT", "$.signature", str(exc))
        ]
    if not isinstance(key_id, str) or not KEY_ID_RE.fullmatch(key_id):
        return [
            ValidationError(
                "E_SIGNATURE_KEY_REQUIRED",
                "$.key_id",
                "artifact signature requires a valid key_id",
            )
        ]
    if trusted_keys is None:
        return errors
    try:
        trusted = normalize_trusted_keys(trusted_keys)
    except ValueError as exc:
        return [
            ValidationError("E_TRUSTED_KEYS", "$", f"invalid trust store: {exc}")
        ]
    assert trusted is not None
    key = trusted.get(key_id)
    if key is None:
        return [
            ValidationError(
                "E_SIGNATURE_UNTRUSTED_KEY",
                "$.key_id",
                f"key {key_id!r} is not trusted",
            )
        ]
    current = now or utcnow()
    state_error = _key_state_error(key, "artifact", current)
    if state_error is not None:
        return [ValidationError(state_error[0], "$.key_id", state_error[1])]
    message = canonical.artifact_signature_input_bytes(digest)
    if not _verify_ed25519(key.public_key, raw_signature, message):
        return [
            ValidationError(
                "E_SIGNATURE_INVALID",
                "$.signature",
                "artifact Ed25519 signature is invalid",
            )
        ]
    return errors


# ---------------------------------------------------------------------------
# Validator
# ---------------------------------------------------------------------------


@dataclass
class PermissionInfo:
    id: str
    risk: str | None
    consent: str | None
    params: Any
    path: str


@dataclass
class VersionResult:
    path: str
    version: str | None
    sha256: str | None
    dns_names: list[str] = field(default_factory=list)


class CatalogValidator:
    """Validate one index or revocation feed and collect all errors."""

    def __init__(
        self,
        *,
        kind: str,
        expected_line: str = "3006",
        expected_channel: str | None = None,
        now: _dt.datetime | None = None,
        manager_version: str | None = None,
        manager_addon_api: int | None = None,
        allowed_hosts: Iterable[str] | None = None,
        trusted_keys: Mapping[str, Any] | Sequence[Any] | None = None,
        verify_signature: bool = True,
        require_trusted_keys: bool = False,
        sidecar: Any = None,
        stored_serial: int | None = None,
        stored_sha256: str | None = None,
        stored_generated: str | _dt.datetime | _dt.date | None = None,
        min_serial: int | None = None,
        catalog: Mapping[str, Any] | None = None,
        reserved_dns_names: Iterable[str] = (),
        router_lan_ips: Iterable[str] = (),
    ) -> None:
        if kind not in ("index", "revocations"):
            raise ValueError(f"unknown document kind {kind!r}")
        if expected_line not in LINES:
            raise ValueError(f"unsupported line {expected_line!r}")
        if expected_channel is not None and expected_channel not in CHANNELS:
            raise ValueError(f"unsupported channel {expected_channel!r}")
        if stored_sha256 is not None and not SHA256_RE.fullmatch(stored_sha256):
            raise ValueError("stored_sha256 must be lowercase 64-hex")
        if stored_serial is not None and (
            not _is_int(stored_serial) or stored_serial < 0
        ):
            raise ValueError("stored_serial must be a non-negative integer")
        if min_serial is not None and (
            not _is_int(min_serial) or min_serial < 0
        ):
            raise ValueError("min_serial must be a non-negative integer")
        if not _is_int(manager_addon_api) and manager_addon_api is not None:
            raise ValueError("manager_addon_api must be an integer")

        self.kind = kind
        self.expected_line = expected_line
        self.expected_channel = expected_channel
        if now is None:
            self.now = utcnow()
        elif isinstance(now, _dt.datetime):
            self.now = (
                now.replace(tzinfo=_dt.timezone.utc)
                if now.tzinfo is None
                else now.astimezone(_dt.timezone.utc)
            )
        elif isinstance(now, _dt.date):
            self.now = _dt.datetime(
                now.year, now.month, now.day, tzinfo=_dt.timezone.utc
            )
        elif isinstance(now, str):
            self.now = parse_rfc3339(now)
        else:
            raise ValueError("now must be a datetime or date")
        self.manager_version = manager_version
        self.manager_addon_api = manager_addon_api
        self.allowed_hosts = frozenset(
            host.lower() for host in (allowed_hosts or DEFAULT_ALLOWED_HOSTS)
        )
        if not self.allowed_hosts:
            self.allowed_hosts = DEFAULT_ALLOWED_HOSTS
        self.trusted_keys = normalize_trusted_keys(trusted_keys)
        self.verify_signature = verify_signature
        self.require_trusted_keys = require_trusted_keys
        self.sidecar = sidecar
        self.stored_serial = stored_serial
        self.stored_sha256 = stored_sha256
        if isinstance(stored_generated, _dt.datetime):
            self.stored_generated = stored_generated.astimezone(_dt.timezone.utc)
        elif isinstance(stored_generated, _dt.date):
            self.stored_generated = _dt.datetime(
                stored_generated.year,
                stored_generated.month,
                stored_generated.day,
                tzinfo=_dt.timezone.utc,
            )
        else:
            self.stored_generated = (
                parse_rfc3339(stored_generated) if stored_generated else None
            )
        self.min_serial = min_serial
        if (
            isinstance(catalog, Mapping)
            and isinstance(catalog.get("addons"), list)
        ):
            self.catalog = {
                addon.get("id"): addon
                for addon in catalog["addons"]
                if isinstance(addon, Mapping)
                and isinstance(addon.get("id"), str)
            }
        else:
            self.catalog = catalog
        self.reserved_dns_names = frozenset(
            name.lower().rstrip(".") for name in reserved_dns_names
        )
        self.router_lan_ips = frozenset(router_lan_ips)

        self.errors: list[ValidationError] = []
        self.line = expected_line
        self.channel = expected_channel
        self._addon_ids: set[str] = set()
        self._dns_claims: list[tuple[str, str | None, str]] = []

    # -- plumbing ------------------------------------------------------
    def error(self, code: str, path: str, message: str) -> None:
        self.errors.append(ValidationError(code, path, message))

    def _check_document_profile(
        self, value: Any, path: str = "$", depth: int = 1
    ) -> None:
        """Reject values that the signed canonical profile never permits.

        This also catches floats or invalid keys in unknown/unvalidated fields
        and enforces the body-size limit for callers that pass an already
        parsed object.
        """

        if isinstance(value, Mapping):
            if depth > canonical.MAX_DEPTH:
                self.error(
                    "E_LIMIT",
                    path,
                    f"nesting depth exceeds {canonical.MAX_DEPTH}",
                )
                return
            for key, child in value.items():
                if not isinstance(key, str):
                    self.error("E_TYPE", path, "object keys must be strings")
                    continue
                if canonical.KEY_RE.fullmatch(key) is None:
                    self.error(
                        "E_TYPE",
                        _path_key(path, key),
                        "object key is not ASCII [A-Za-z0-9_.-]+",
                    )
                self._check_document_profile(
                    child, _path_key(path, key), depth + 1
                )
            return
        if isinstance(value, list):
            if depth > canonical.MAX_DEPTH:
                self.error(
                    "E_LIMIT",
                    path,
                    f"nesting depth exceeds {canonical.MAX_DEPTH}",
                )
                return
            for index, child in enumerate(value):
                self._check_document_profile(
                    child, f"{path}[{index}]", depth + 1
                )
            return
        if isinstance(value, float):
            self.error(
                "E_JSON",
                path,
                "floating point numbers are not allowed in signed documents",
            )
            return
        if isinstance(value, str):
            try:
                canonical.check_string(value, path)
            except canonical.CanonicalJSONError as exc:
                self.error("E_TEXT", path, exc.message)
            return
        if value is None or isinstance(value, (bool, int)):
            return
        self.error(
            "E_TYPE",
            path,
            f"unsupported JSON value type {type(value).__name__}",
        )

    def _check_document_size(self, document: Any) -> None:
        limit = (
            MAX_INDEX_BYTES if self.kind == "index" else MAX_REVOCATION_BYTES
        )
        try:
            size = len(canonical.dumpb(document))
        except canonical.CanonicalJSONError:
            return
        if size > limit:
            self.error(
                "E_LIMIT",
                "$",
                f"canonical document is {size} bytes, limit is {limit}",
            )

    def _object(
        self,
        value: Any,
        path: str,
        allowed: Iterable[str],
        required: Iterable[str],
    ) -> Mapping[str, Any] | None:
        if not isinstance(value, Mapping):
            self.error("E_TYPE", path, "expected an object")
            return None
        allowed_set = set(allowed)
        for key, child in value.items():
            if not isinstance(key, str):
                self.error("E_TYPE", path, "object keys must be strings")
            elif key not in allowed_set:
                self.error(
                    "E_UNKNOWN_FIELD",
                    _path_key(path, key),
                    f"unknown field {key!r}",
                )
            if isinstance(key, str) and child is None:
                self.error(
                    "E_TYPE",
                    _path_key(path, key),
                    "null is not allowed; omit optional fields instead",
                )
        for key in required:
            if key not in value:
                self.error(
                    "E_REQUIRED",
                    _path_key(path, key),
                    f"required field {key!r} is missing",
                )
        return value

    def _array(
        self, value: Any, path: str, minimum: int, maximum: int
    ) -> list[Any] | None:
        if not isinstance(value, list):
            self.error("E_TYPE", path, "expected an array")
            return None
        if len(value) < minimum or len(value) > maximum:
            self.error(
                "E_LIMIT",
                path,
                f"array has {len(value)} entries, allowed {minimum}..{maximum}",
            )
        return value

    def _string(
        self,
        value: Any,
        path: str,
        minimum: int,
        maximum: int,
    ) -> str | None:
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a string")
            return None
        if len(value) < minimum or len(value) > maximum:
            self.error(
                "E_LIMIT",
                path,
                f"length is {len(value)} characters, allowed {minimum}..{maximum}",
            )
            return None
        try:
            canonical.check_string(value, path)
        except canonical.CanonicalJSONError as exc:
            self.error("E_TEXT", path, exc.message)
            return None
        return value

    def _plain(
        self,
        value: Any,
        path: str,
        minimum: int,
        maximum: int,
        *,
        newline: bool = False,
        tab: bool = False,
        identifiers: bool = False,
        html: bool = True,
        markdown: bool = True,
    ) -> str | None:
        text = self._string(value, path, minimum, maximum)
        if text is None:
            return None
        if not text.strip():
            self.error("E_TEXT", path, "whitespace-only text is invalid")
            return None
        problems: list[str] = []
        if "<" in text or ">" in text:
            problems.append("'<' and '>' are forbidden")
        for character in text:
            codepoint = ord(character)
            if character == "\n":
                if not newline:
                    problems.append("newlines are not allowed here")
            elif character == "\t":
                if not tab:
                    problems.append("tabs are not allowed here")
            elif codepoint < 0x20 or 0x7F <= codepoint <= 0x9F:
                problems.append("C0/C1 control character")
            elif 0x202A <= codepoint <= 0x202E or 0x2066 <= codepoint <= 0x2069:
                problems.append("bidirectional override character")
            elif codepoint == 0xFEFF:
                problems.append("U+FEFF is forbidden")
            elif identifiers and codepoint in (0x200C, 0x200D):
                problems.append("zero-width joiner in an identifier")
        if html and HTML_ENTITY_RE.search(text):
            problems.append("HTML entities are forbidden")
        if markdown and ("](" in text or "![" in text):
            problems.append("Markdown links are forbidden")
        if problems:
            self.error("E_TEXT", path, "; ".join(dict.fromkeys(problems)))
            return None
        return text

    def _int(
        self, value: Any, path: str, minimum: int, maximum: int
    ) -> int | None:
        if not _is_int(value):
            self.error("E_TYPE", path, "expected an integer")
            return None
        if value < minimum or value > maximum:
            self.error(
                "E_RANGE", path, f"integer is {value}, allowed {minimum}..{maximum}"
            )
            return None
        return value

    def _bool(self, value: Any, path: str) -> bool | None:
        if not isinstance(value, bool):
            self.error("E_TYPE", path, "expected a boolean")
            return None
        return value

    def _enum(
        self, value: Any, path: str, values: Iterable[str]
    ) -> str | None:
        allowed = tuple(values)
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a string")
            return None
        if value not in allowed:
            self.error(
                "E_ENUM", path, f"expected one of {list(allowed)}, got {value!r}"
            )
            return None
        return value

    def _pattern(
        self,
        value: Any,
        path: str,
        pattern: re.Pattern[str],
        *,
        maximum: int | None = None,
        label: str = "value",
    ) -> str | None:
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a string")
            return None
        if maximum is not None and len(value) > maximum:
            self.error(
                "E_LIMIT", path, f"{label} exceeds {maximum} characters"
            )
            return None
        if pattern.fullmatch(value) is None:
            self.error("E_FORMAT", path, f"invalid {label}")
            return None
        return value

    def _hash(self, value: Any, path: str) -> str | None:
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a lowercase 64-hex SHA-256")
            return None
        if len(value) != 64 or SHA256_RE.fullmatch(value) is None:
            self.error(
                "E_HASH",
                path,
                "expected lowercase 64-hex SHA-256 (uppercase is rejected)",
            )
            return None
        return value

    def _date(self, value: Any, path: str) -> _dt.date | None:
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a YYYY-MM-DD string")
            return None
        try:
            return parse_date(value)
        except ValueError:
            self.error("E_FORMAT", path, "expected YYYY-MM-DD")
            return None

    def _timestamp(self, value: Any, path: str) -> _dt.datetime | None:
        if not isinstance(value, str):
            self.error(
                "E_TYPE", path, "expected an RFC 3339 UTC timestamp"
            )
            return None
        try:
            return parse_rfc3339(value)
        except ValueError:
            self.error(
                "E_FORMAT", path, "expected YYYY-MM-DDTHH:MM:SSZ"
            )
            return None

    def _key_id(self, value: Any, path: str) -> str | None:
        return self._pattern(value, path, KEY_ID_RE, label="key_id")

    # -- URLs ----------------------------------------------------------
    def _url(
        self,
        value: Any,
        path: str,
        *,
        schemes: tuple[str, ...] = ("https",),
        allowed_hosts: Iterable[str] | None = None,
        maximum: int = MAX_URL,
        artifact_extensions: tuple[str, ...] | None = None,
        single_component: bool = False,
        dotfiles: bool | None = None,
        query: bool = True,
        fragment: bool = False,
    ) -> tuple[str, str] | None:
        text = self._string(value, path, 1, maximum)
        if text is None:
            return None
        if text != text.strip():
            self.error("E_URL", path, "leading/trailing whitespace is not allowed")
            return None
        if any(ord(character) <= 0x20 or ord(character) == 0x7F for character in text):
            self.error("E_URL", path, "whitespace and control characters are not allowed")
            return None
        if "\\" in text or '"' in text or "'" in text or "<" in text or ">" in text:
            self.error("E_URL", path, "URL contains forbidden characters")
            return None
        for match in re.finditer("%", text):
            token = text[match.start() + 1 : match.start() + 3]
            if len(token) != 2 or any(c not in "0123456789abcdefABCDEF" for c in token):
                self.error("E_URL", path, "malformed percent escape")
                return None
        lowered = text.lower()
        for encoded in ("%2f", "%5c", "%00", "%2e"):
            if encoded in lowered:
                self.error(
                    "E_PATH",
                    path,
                    f"encoded separator/dot {encoded} is not allowed in URLs",
                )
                return None
        try:
            split = urlsplit(text)
            port = split.port
        except ValueError as exc:
            self.error("E_URL", path, f"invalid URL: {exc}")
            return None
        if split.scheme not in schemes:
            self.error(
                "E_URL", path, f"expected scheme {'/'.join(schemes)}, got {split.scheme!r}"
            )
            return None
        if not split.netloc:
            self.error("E_URL", path, "URL has no host")
            return None
        if split.username is not None or split.password is not None:
            self.error("E_URL", path, "userinfo is not allowed in URLs")
            return None
        try:
            host = split.hostname
        except ValueError:
            host = None
        if not host:
            self.error("E_URL", path, "URL has no valid host")
            return None
        if port is not None and (port < 1 or port > 65535):
            self.error("E_URL", path, "URL port is out of range")
            return None
        host_ascii = host
        if not all(ord(character) < 128 for character in host_ascii):
            self.error("E_URL", path, "URL host must be ASCII/IDNA")
            return None
        if "%" in host_ascii or not _valid_hostname(host_ascii):
            self.error("E_URL", path, "invalid URL host")
            return None
        if allowed_hosts is not None and not _host_allowed(
            host_ascii, allowed_hosts
        ):
            self.error(
                "E_URL",
                path,
                f"host {host_ascii!r} is not on the allowlist",
            )
            return None
        if split.query and not query:
            self.error("E_URL", path, "query strings are not allowed")
            return None
        if split.fragment and not fragment:
            self.error("E_URL", path, "fragments are not allowed")
            return None

        raw_path = split.path or ""
        if not raw_path:
            raw_path = "/"
        if raw_path.startswith("//") or "//" in raw_path:
            self.error("E_PATH", path, "empty path segments are not allowed")
            return None
        if raw_path != "/" and raw_path.endswith("/"):
            self.error("E_PATH", path, "URL path must not end with '/'")
            return None
        decoded_path = unquote(raw_path)
        segments = decoded_path.split("/")[1:] if decoded_path.startswith("/") else decoded_path.split("/")
        if any(segment in (".", "..") for segment in segments):
            self.error("E_PATH", path, "path traversal segment is not allowed")
            return None
        if single_component and len(segments) != 1:
            self.error("E_PATH", path, "URL path must have exactly one component")
            return None
        if artifact_extensions is not None:
            if not segments or not segments[-1]:
                self.error("E_PATH", path, "artifact URL has no file name")
                return None
            final = segments[-1]
            if URL_SEGMENT_RE.fullmatch(final) is None:
                self.error(
                    "E_PATH",
                    path,
                    "artifact file name does not match "
                    "^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$",
                )
                return None
            if not final.endswith(artifact_extensions):
                self.error(
                    "E_PATH",
                    path,
                    f"file name must end with {' or '.join(artifact_extensions)}",
                )
                return None
        if dotfiles is None:
            dotfiles = artifact_extensions is not None
        if dotfiles:
            for segment in segments:
                if segment.startswith("."):
                    self.error("E_PATH", path, "dotfile path segments are not allowed")
                    return None
        return host_ascii.lower(), raw_path

    def _check_url_line(
        self, host: str, url_path: str, path: str, *, required: bool = False
    ) -> None:
        segments = [segment for segment in url_path.split("/") if segment]
        if "addons" not in segments:
            if required and host.endswith("asuswrt-merlin.net"):
                self.error(
                    "E_LINE",
                    path,
                    f"catalog URL must contain /addons/{self.line}/",
                )
            return
        index = segments.index("addons")
        if index + 1 >= len(segments):
            self.error("E_LINE", path, f"catalog URL must contain /addons/{self.line}/")
            return
        namespace = segments[index + 1]
        if namespace != self.line:
            self.error(
                "E_LINE",
                path,
                f"URL namespace is {namespace!r}, expected {self.line!r}",
            )

    # -- DNS / IP ------------------------------------------------------
    def _dns_name(
        self,
        value: Any,
        path: str,
        *,
        require_private: bool,
        allow_placeholder: bool = False,
        public: bool = True,
    ) -> str | None:
        if allow_placeholder and value == "{{router.lan_ip}}":
            return value
        text = self._string(value, path, 1, 253)
        if text is None:
            return None
        if text.endswith("."):
            self.error("E_DNS", path, "trailing dot must be removed")
            return None
        if text != text.lower():
            self.error("E_DNS", path, "DNS names must be lowercase")
            return None
        if "*" in text or "_" in text:
            self.error("E_DNS", path, "wildcards and underscores are not allowed")
            return None
        if len(text.encode("utf-8")) > 253:
            self.error("E_DNS", path, "DNS name exceeds 253 bytes")
            return None
        labels = text.split(".")
        if len(labels) < 2:
            self.error("E_DNS", path, "DNS name must have at least two labels")
            return None
        for label in labels:
            if len(label) < 1 or len(label) > 63:
                self.error("E_DNS", path, "DNS label length must be 1..63")
                return None
            if DNS_LABEL_RE.fullmatch(label) is None:
                self.error("E_DNS", path, f"invalid DNS label {label!r}")
                return None
        for reserved in RESERVED_DNS_NAMES:
            if text == reserved or text.endswith("." + reserved):
                self.error("E_DNS", path, f"reserved DNS name {reserved!r}")
                return None
        if text in RESERVED_DNS_EXACT:
            self.error("E_DNS", path, f"reserved DNS name {text!r}")
            return None
        if text in self.reserved_dns_names:
            self.error("E_DNS", path, f"DNS name {text!r} is already in use")
            return None
        if require_private:
            if not (
                text.endswith(".lan")
                or text.endswith(".local")
                or text.endswith(".home.arpa")
            ):
                self.error(
                    "E_DNS",
                    path,
                    "v1 DNS names must be in .lan, .local or .home.arpa",
                )
                return None
        if not public and not require_private:
            self.error("E_DNS", path, "public DNS names are not allowed")
            return None
        return text

    def _ip_address(
        self,
        value: Any,
        path: str,
        *,
        version: int | None = None,
        allow_router_placeholder: bool = False,
    ) -> ipaddress._BaseAddress | str | None:
        if allow_router_placeholder and value == "{{router.lan_ip}}":
            return value
        text = self._string(value, path, 1, 64)
        if text is None:
            return None
        if "%" in text:
            self.error("E_DNS", path, "IPv6 zone identifiers are not allowed")
            return None
        try:
            address = ipaddress.ip_address(text)
        except ValueError:
            self.error("E_DNS", path, "expected a literal IP address")
            return None
        if version is not None and address.version != version:
            self.error("E_DNS", path, f"expected an IPv{version} address")
            return None
        if _is_forbidden_address(address):
            self.error(
                "E_DNS",
                path,
                "loopback, link-local, multicast and unspecified addresses "
                "are not allowed",
            )
            return None
        if str(address) in self.router_lan_ips:
            self.error("E_DNS", path, "the router's own LAN address is not allowed")
            return None
        return address

    def _check_ip_family(
        self,
        address: ipaddress._BaseAddress | str | None,
        family: str | None,
        path: str,
    ) -> None:
        if address is None or isinstance(address, str):
            return
        if family == "ipv4" and address.version != 4:
            self.error("E_DNS", path, "family ipv4 does not match the address")
        elif family == "ipv6" and address.version != 6:
            self.error("E_DNS", path, "family ipv6 does not match the address")

    # -- signatures ----------------------------------------------------
    def _signature_block(
        self, document: Mapping[str, Any], domain: str, role: str
    ) -> None:
        trusted = self.trusted_keys if self.verify_signature else None
        self.errors.extend(
            verify_document_signatures(
                document,
                domain=domain,
                role=role,
                trusted_keys=trusted,
                sidecar=self.sidecar,
                now=self.now,
            )
        )
        if self.verify_signature and self.trusted_keys is None and self.require_trusted_keys:
            self.error(
                "E_SIGNATURE_UNTRUSTED_KEY",
                "$.signature",
                "no trusted keys were supplied; pass --skip-signature for "
                "structural validation only",
            )

    def _artifact_signature(
        self,
        sha256: str | None,
        signature: Any,
        key_id: Any,
        path: str,
        *,
        trust_level: str | None,
    ) -> None:
        if signature is None:
            if trust_level in ("verified", "community"):
                self.error(
                    "E_SIGNATURE_REQUIRED",
                    _path_key(path, "signature"),
                    f"artifact signatures are mandatory for {trust_level!r} "
                    "versions",
                )
            if key_id is not None:
                self.error(
                    "E_SIGNATURE_KEY_REQUIRED",
                    _path_key(path, "key_id"),
                    "key_id is present without a signature",
                )
            return
        if not isinstance(signature, str):
            self.error(
                "E_SIGNATURE_FORMAT",
                _path_key(path, "signature"),
                "signature must be a base64 string",
            )
            return
        try:
            _decode_signature(signature)
        except ValueError as exc:
            self.error(
                "E_SIGNATURE_FORMAT", _path_key(path, "signature"), str(exc)
            )
            return
        if not isinstance(key_id, str) or not KEY_ID_RE.fullmatch(key_id):
            self.error(
                "E_SIGNATURE_KEY_REQUIRED",
                _path_key(path, "key_id"),
                "artifact signature requires a valid key_id",
            )
            return
        if sha256 is None or self.trusted_keys is None or not self.verify_signature:
            return
        errors = verify_artifact_signature(
            sha256,
            signature,
            key_id,
            trusted_keys=self.trusted_keys,
            now=self.now,
        )
        for error in errors:
            prefix = path
            if error.path.startswith("$."):
                relative = error.path[2:]
                target = f"{prefix}.{relative}"
            else:
                target = error.path
            self.errors.append(
                ValidationError(error.code, target, error.message)
            )

    # -- envelope ------------------------------------------------------
    def _validate_envelope(
        self,
        document: Any,
        *,
        allowed: Iterable[str],
        required: Iterable[str],
        domain: str,
        role: str,
    ) -> Mapping[str, Any] | None:
        if not isinstance(document, Mapping):
            self.error("E_TYPE", "$", "document must be a JSON object")
            return None
        obj = self._object(document, "$", allowed, required)
        if obj is None:
            return None

        schema = obj.get("schema")
        if not _is_int(schema):
            self.error("E_TYPE", "$.schema", "schema must be an integer")
        elif schema != SCHEMA_VERSION:
            self.error(
                "E_SCHEMA",
                "$.schema",
                f"unsupported schema {schema}; this manager supports 1",
            )

        line = obj.get("line")
        if not isinstance(line, str):
            self.error("E_TYPE", "$.line", "line must be a string")
        elif line not in LINES:
            self.error("E_LINE", "$.line", "line must be '3006' or '3004'")
        else:
            self.line = line
            if line != self.expected_line:
                self.error(
                    "E_LINE",
                    "$.line",
                    f"line {line!r} does not match firmware line "
                    f"{self.expected_line!r}",
                )

        channel = obj.get("channel")
        if not isinstance(channel, str):
            self.error("E_TYPE", "$.channel", "channel must be a string")
        elif channel not in CHANNELS:
            self.error(
                "E_CHANNEL", "$.channel", "channel must be 'stable' or 'beta'"
            )
        else:
            self.channel = channel
            if (
                self.expected_channel is not None
                and channel != self.expected_channel
            ):
                self.error(
                    "E_CHANNEL",
                    "$.channel",
                    f"channel {channel!r} does not match requested "
                    f"{self.expected_channel!r}",
                )

        serial = self._int(obj.get("serial"), "$.serial", 1, MAX_SERIAL)

        generated = self._timestamp(obj.get("generated"), "$.generated")
        expires = self._timestamp(obj.get("expires"), "$.expires")
        if generated is not None and expires is not None:
            if expires <= generated:
                self.error(
                    "E_EXPIRES",
                    "$.expires",
                    "expires must be after generated",
                )
            elif expires - generated > _dt.timedelta(days=90):
                self.error(
                    "E_EXPIRES",
                    "$.expires",
                    "validity window exceeds 90 days",
                )
            if expires <= self.now:
                self.error(
                    "E_EXPIRED",
                    "$.expires",
                    "the document has expired",
                )

        if "min_manager" in obj:
            min_manager = obj.get("min_manager")
            parsed = None
            if not isinstance(min_manager, str):
                self.error("E_TYPE", "$.min_manager", "min_manager must be a string")
            else:
                parsed = _parse_semver(min_manager)
                if parsed is None:
                    self.error(
                        "E_FORMAT",
                        "$.min_manager",
                        "min_manager must be MAJOR.MINOR.PATCH",
                    )
            if parsed is not None and self.manager_version is not None:
                manager = _parse_semver(self.manager_version)
                if manager is None:
                    self.error(
                        "E_CONFIG",
                        "--manager-version",
                        "manager version must be MAJOR.MINOR.PATCH",
                    )
                elif manager < parsed:
                    self.error(
                        "E_MANAGER_TOO_OLD",
                        "$.min_manager",
                        f"manager {self.manager_version} is older than "
                        f"{min_manager}",
                    )

        self._key_id(obj.get("key_id"), "$.key_id")
        self._signature_block(obj, domain, role)
        self._validate_serial_state(obj, serial, generated)
        return obj

    def _validate_serial_state(
        self,
        document: Mapping[str, Any],
        serial: int | None,
        generated: _dt.datetime | None,
    ) -> None:
        if serial is None:
            return
        if self.stored_serial is not None:
            if serial < self.stored_serial:
                self.error(
                    "E_ROLLBACK",
                    "$.serial",
                    f"serial {serial} is older than stored {self.stored_serial}",
                )
            elif serial == self.stored_serial:
                try:
                    digest = canonical.digest_hex(document)
                except canonical.CanonicalJSONError as exc:
                    self.error("E_CANONICAL", exc.path, exc.message)
                    return
                if self.stored_sha256 is None:
                    self.error(
                        "E_EQUIVOCATION",
                        "$.serial",
                        "serial equals the stored serial but no stored digest "
                        "was supplied",
                    )
                elif digest != self.stored_sha256:
                    self.error(
                        "E_EQUIVOCATION",
                        "$.serial",
                        "serial equals the stored serial but the canonical "
                        "digest differs (equivocation)",
                    )
            elif (
                self.stored_generated is not None
                and generated is not None
                and generated < self.stored_generated
            ):
                self.error(
                    "E_GENERATED_ROLLBACK",
                    "$.generated",
                    "generated went backwards for this (line, channel)",
                )
        if self.min_serial is not None and serial < self.min_serial:
            self.error(
                "E_ROLLBACK",
                "$.serial",
                f"serial {serial} is below the minimum {self.min_serial}",
            )

    # -- entry points --------------------------------------------------
    def validate_index(self, document: Any) -> list[ValidationError]:
        self._check_document_profile(document)
        self._check_document_size(document)
        allowed = {
            "schema",
            "line",
            "channel",
            "serial",
            "generated",
            "expires",
            "min_manager",
            "key_id",
            "signature",
            "signatures",
            "addons",
        }
        required = {
            "schema",
            "line",
            "channel",
            "serial",
            "generated",
            "expires",
            "min_manager",
            "key_id",
            "addons",
        }
        obj = self._validate_envelope(
            document,
            allowed=allowed,
            required=required,
            domain=canonical.DOMAIN_INDEX,
            role="index",
        )
        if obj is None:
            return _sort_errors(self.errors)
        addons = self._array(obj.get("addons"), "$.addons", 0, MAX_ADDONS)
        if addons is not None:
            for index, addon in enumerate(addons):
                result = self._validate_addon(addon, f"$.addons[{index}]")
                if result is not None:
                    addon_id, names = result
                    for name, name_path in names:
                        self._register_dns_claim(name, addon_id, name_path)
        return _sort_errors(self.errors)

    def validate_revocations(self, document: Any) -> list[ValidationError]:
        self._check_document_profile(document)
        self._check_document_size(document)
        allowed = {
            "schema",
            "line",
            "channel",
            "serial",
            "generated",
            "expires",
            "key_id",
            "signature",
            "signatures",
            "revocations",
        }
        required = {
            "schema",
            "line",
            "channel",
            "serial",
            "generated",
            "expires",
            "key_id",
            "revocations",
        }
        obj = self._validate_envelope(
            document,
            allowed=allowed,
            required=required,
            domain=canonical.DOMAIN_REVOCATIONS,
            role="revocations",
        )
        if obj is None:
            return _sort_errors(self.errors)
        entries = self._array(
            obj.get("revocations"), "$.revocations", 0, MAX_REVOCATIONS
        )
        if entries is not None:
            coverage: dict[str, set[str] | None] = {}
            for index, entry in enumerate(entries):
                self._validate_revocation(
                    entry, f"$.revocations[{index}]", coverage
                )
        return _sort_errors(self.errors)

    # -- add-ons -------------------------------------------------------
    def _validate_addon(
        self, addon: Any, path: str
    ) -> tuple[str | None, list[tuple[str, str]]] | None:
        allowed = {
            "id",
            "publisher",
            "name",
            "summary",
            "description",
            "category",
            "license",
            "source",
            "support",
            "trust",
            "icon",
            "ui",
            "locales",
            "versions",
        }
        required = {
            "id",
            "publisher",
            "name",
            "summary",
            "description",
            "category",
            "license",
            "source",
            "support",
            "trust",
            "versions",
        }
        obj = self._object(addon, path, allowed, required)
        if obj is None:
            return None

        addon_id = self._pattern(
            obj.get("id"), _path_key(path, "id"), ADDON_ID_RE, maximum=64,
            label="add-on id",
        )
        if isinstance(obj.get("id"), str) and ADDON_ID_RE.fullmatch(obj.get("id")):
            total = obj["id"]
            labels = total.split(".")
            if len(labels) < 2 or len(labels) > 3:
                self.error(
                    "E_FORMAT", _path_key(path, "id"), "add-on id needs 2..3 labels"
                )
                addon_id = None
            else:
                for label in labels:
                    if len(label) > 32 or label.startswith("-") or label.endswith("-"):
                        self.error(
                            "E_FORMAT",
                            _path_key(path, "id"),
                            "each add-on id label must be 1..32 characters and "
                            "must not start or end with '-'",
                        )
                        addon_id = None
                        break
        if addon_id is not None:
            if addon_id in self._addon_ids:
                self.error(
                    "E_DUPLICATE",
                    _path_key(path, "id"),
                    f"duplicate add-on id {addon_id!r}",
                )
            self._addon_ids.add(addon_id)

        publisher = self._plain(
            obj.get("publisher"), _path_key(path, "publisher"), 1, 64
        )
        name = self._plain(obj.get("name"), _path_key(path, "name"), 1, 64)
        summary = self._plain(
            obj.get("summary"), _path_key(path, "summary"), 1, 160
        )
        description = self._plain(
            obj.get("description"),
            _path_key(path, "description"),
            1,
            8192,
            newline=True,
            tab=True,
        )
        category = self._enum(
            obj.get("category"), _path_key(path, "category"), CATEGORIES
        )
        self._license(obj.get("license"), _path_key(path, "license"))
        self._url(
            obj.get("source"),
            _path_key(path, "source"),
            allowed_hosts=None,
            dotfiles=False,
            query=True,
            fragment=True,
        )
        self._validate_support(obj.get("support"), _path_key(path, "support"))
        trust_level = self._validate_trust(
            obj.get("trust"), _path_key(path, "trust")
        )
        if addon_id is not None and addon_id.startswith("merlin.") and publisher != "Merlin":
            self.error(
                "E_TRUST",
                _path_key(path, "id"),
                "the 'merlin.' namespace is reserved for the official "
                "Merlin catalog (publisher must be 'Merlin')",
            )
        if (
            self.channel == "stable"
            and trust_level is not None
            and trust_level != "verified"
        ):
            self.error(
                "E_TRUST_STABLE",
                _path_key(path, "trust"),
                f"stable indexes allow only 'verified' add-ons, got "
                f"{trust_level!r}",
            )

        self._validate_icon(
            obj.get("icon"), _path_key(path, "icon"), required=False
        )
        self._validate_ui(obj.get("ui"), _path_key(path, "ui"))
        self._validate_locale_map(
            obj.get("locales"),
            _path_key(path, "locales"),
            canonical_fields={
                "name": name,
                "summary": summary,
                "description": description,
            },
            lengths={"name": (1, 64), "summary": (1, 160), "description": (1, 8192)},
            allow_newline={"description"},
            allow_tab={"description"},
        )

        versions = self._array(
            obj.get("versions"), _path_key(path, "versions"), 1, MAX_VERSIONS
        )
        dns_names: list[tuple[str, str]] = []
        if versions is not None:
            seen_versions: set[str] = set()
            for index, version in enumerate(versions):
                version_path = f"{_path_key(path, 'versions')}[{index}]"
                version_value = (
                    version.get("version")
                    if isinstance(version, Mapping)
                    else None
                )
                if isinstance(version_value, str):
                    if version_value in seen_versions:
                        self.error(
                            "E_DUPLICATE",
                            _path_key(version_path, "version"),
                            f"duplicate version {version_value!r}",
                        )
                    seen_versions.add(version_value)
                result = self._validate_version(
                    version,
                    version_path,
                    addon_id=addon_id,
                    trust_level=trust_level,
                )
                if result is not None:
                    dns_names.extend(result.dns_names)
        return addon_id, dns_names

    def _license(self, value: Any, path: str) -> None:
        text = self._plain(value, path, 1, 128, html=False, markdown=False)
        if text is None:
            return
        if re.fullmatch(r"[A-Za-z0-9.+()\- ]+|LicenseRef-[A-Za-z0-9.-]+", text) is None:
            self.error("E_FORMAT", path, "expected an SPDX license expression")
        elif "  " in text:
            self.error("E_FORMAT", path, "consecutive spaces are not allowed")
        elif not any(character.isalnum() for character in text):
            self.error("E_FORMAT", path, "SPDX expression is empty")

    def _validate_support(self, value: Any, path: str) -> None:
        obj = self._object(value, path, {"url", "email"}, {"url"})
        if obj is None:
            return
        self._url(
            obj.get("url"),
            _path_key(path, "url"),
            allowed_hosts=None,
            dotfiles=False,
            fragment=True,
        )
        if "email" in obj:
            email = self._plain(
                obj.get("email"), _path_key(path, "email"), 1, 254,
                html=False, markdown=False,
            )
            if email is not None and (
                email.count("@") != 1
                or email.startswith("@")
                or email.endswith("@")
                or " " in email
            ):
                self.error("E_FORMAT", _path_key(path, "email"), "invalid e-mail")

    def _validate_trust(self, value: Any, path: str) -> str | None:
        obj = self._object(
            value, path, {"level", "reviewer", "reviewed"}, {"level"}
        )
        if obj is None:
            return None
        level = self._enum(obj.get("level"), _path_key(path, "level"), TRUST_LEVELS)
        requires = level in ("verified", "community")
        if requires and "reviewer" not in obj:
            self.error(
                "E_REQUIRED",
                _path_key(path, "reviewer"),
                f"reviewer is required for {level!r}",
            )
        if requires and "reviewed" not in obj:
            self.error(
                "E_REQUIRED",
                _path_key(path, "reviewed"),
                f"reviewed date is required for {level!r}",
            )
        if "reviewer" in obj:
            self._plain(
                obj.get("reviewer"), _path_key(path, "reviewer"), 1, 64
            )
        if "reviewed" in obj:
            self._date(obj.get("reviewed"), _path_key(path, "reviewed"))
        return level

    def _validate_icon(
        self, value: Any, path: str, *, required: bool
    ) -> None:
        if value is None and not required:
            return
        obj = self._object(
            value,
            path,
            {"url", "sha256", "size", "width", "height"},
            {"url", "sha256", "size", "width", "height"},
        )
        if obj is None:
            return
        parsed = self._url(
            obj.get("url"),
            _path_key(path, "url"),
            allowed_hosts=self.allowed_hosts,
            artifact_extensions=(".png",),
            dotfiles=True,
            query=False,
        )
        if parsed is not None:
            self._check_url_line(parsed[0], parsed[1], _path_key(path, "url"))
        self._hash(obj.get("sha256"), _path_key(path, "sha256"))
        self._int(obj.get("size"), _path_key(path, "size"), 1, MAX_ICON_BYTES)
        self._int(obj.get("width"), _path_key(path, "width"), 16, 512)
        self._int(obj.get("height"), _path_key(path, "height"), 16, 512)

    def _validate_ui(self, value: Any, path: str) -> None:
        if value is None:
            return
        obj = self._object(
            value,
            path,
            {"type", "url_template", "label", "new_tab", "warning_i18n"},
            {"type"},
        )
        if obj is None:
            return
        ui_type = self._enum(
            obj.get("type"), _path_key(path, "type"), ("external", "none")
        )
        if ui_type == "none":
            extra = set(obj) - {"type"}
            if extra:
                self.error(
                    "E_UNKNOWN_FIELD",
                    path,
                    f"'none' UI does not allow {sorted(extra)}",
                )
            return
        if ui_type != "external":
            return
        for field_name in ("url_template", "label", "new_tab", "warning_i18n"):
            if field_name not in obj:
                self.error(
                    "E_REQUIRED",
                    _path_key(path, field_name),
                    f"external UI requires {field_name}",
                )
        self._ui_url_template(
            obj.get("url_template"), _path_key(path, "url_template")
        )
        self._plain(obj.get("label"), _path_key(path, "label"), 1, 64)
        self._bool(obj.get("new_tab"), _path_key(path, "new_tab"))
        warning = obj.get("warning_i18n")
        if warning is not None:
            self._pattern(
                warning, _path_key(path, "warning_i18n"), I18N_RE,
                maximum=71, label="i18n key",
            )

    def _ui_url_template(self, value: Any, path: str) -> None:
        text = self._string(value, path, 1, MAX_URL)
        if text is None:
            return
        if text != text.strip() or any(
            ord(character) <= 0x20 or ord(character) == 0x7F for character in text
        ):
            self.error("E_URL", path, "URL template contains whitespace")
            return
        if "\\" in text or any(character in text for character in '<>"\''):
            self.error("E_URL", path, "URL template contains forbidden characters")
            return
        if text.startswith("//"):
            self.error("E_URL", path, "protocol-relative URLs are not allowed")
            return
        lowered = text.lower()
        for scheme in ("javascript:", "data:", "file:", "vbscript:"):
            if lowered.startswith(scheme):
                self.error("E_URL", path, f"{scheme} URLs are not allowed")
                return
        if text.count("{{") != text.count("}}"):
            self.error("E_URL", path, "unbalanced placeholder braces")
            return
        sanitized = text.replace("{{router}}", "router.invalid")
        if "{{" in sanitized or "}}" in sanitized or "{" in sanitized or "}" in sanitized:
            self.error(
                "E_URL",
                path,
                "only the {{router}} placeholder is allowed in UI URLs",
            )
            return
        try:
            split = urlsplit(sanitized)
            port = split.port
        except ValueError as exc:
            self.error("E_URL", path, f"invalid URL template: {exc}")
            return
        if split.scheme not in ("http", "https"):
            self.error("E_URL", path, "UI URLs must use http or https")
            return
        if not split.netloc or split.username is not None or split.password is not None:
            self.error("E_URL", path, "invalid UI URL authority")
            return
        if port is not None and (port < 1 or port > 65535):
            self.error("E_URL", path, "UI URL port is out of range")
            return
        if any(ord(character) > 127 for character in split.netloc):
            self.error("E_URL", path, "UI URL host must be ASCII")
            return

    # -- localization --------------------------------------------------
    def _validate_locale_map(
        self,
        value: Any,
        path: str,
        *,
        canonical_fields: Mapping[str, str | None],
        lengths: Mapping[str, tuple[int, int]],
        allow_newline: set[str],
        allow_tab: set[str],
    ) -> None:
        if value is None:
            return
        if not isinstance(value, Mapping):
            self.error("E_TYPE", path, "locales must be an object")
            return
        if len(value) > MAX_LOCALES:
            self.error(
                "E_LIMIT", path, f"locales exceed the {MAX_LOCALES} entry limit"
            )
        allowed_fields = set(lengths)
        for locale, overrides in value.items():
            locale_path = _path_key(path, str(locale))
            if not isinstance(locale, str) or LOCALE_RE.fullmatch(locale) is None:
                self.error("E_LOCALE", locale_path, "invalid locale key")
                continue
            if len(locale) > 35:
                self.error("E_LOCALE", locale_path, "locale key is too long")
                continue
            if not isinstance(overrides, Mapping):
                self.error("E_TYPE", locale_path, "locale override must be an object")
                continue
            for field_name in overrides:
                if field_name not in allowed_fields:
                    self.error(
                        "E_UNKNOWN_FIELD",
                        _path_key(locale_path, str(field_name)),
                        f"locale does not allow field {field_name!r}",
                    )
            for field_name, (minimum, maximum) in lengths.items():
                if field_name not in overrides:
                    continue
                localized = self._plain(
                    overrides.get(field_name),
                    _path_key(locale_path, field_name),
                    minimum,
                    maximum,
                    newline=field_name in allow_newline,
                    tab=field_name in allow_tab,
                )
                if (
                    localized is not None
                    and locale == "en"
                    and canonical_fields.get(field_name) is not None
                    and localized.encode("utf-8")
                    != canonical_fields[field_name].encode("utf-8")
                ):
                    self.error(
                        "E_LOCALE",
                        _path_key(locale_path, field_name),
                        "the 'en' locale must be byte-identical to the "
                        "canonical English field",
                    )

    # -- versions ------------------------------------------------------
    def _validate_version(
        self,
        version: Any,
        path: str,
        *,
        addon_id: str | None,
        trust_level: str | None,
    ) -> VersionResult | None:
        allowed = {
            "version",
            "released",
            "min_fw",
            "max_fw",
            "models",
            "arch",
            "compat",
            "artifact_type",
            "dependency_mode",
            "url",
            "sha256",
            "size",
            "signature",
            "key_id",
            "dependencies",
            "dependency_lock",
            "conflicts",
            "provides",
            "permissions",
            "service",
            "config_schema",
            "firewall",
            "dns",
            "hooks",
            "backup_paths",
            "update_policy",
            "breaking",
            "manual_update",
            "security",
            "changelog",
            "locales",
        }
        required = {
            "version",
            "released",
            "min_fw",
            "models",
            "arch",
            "compat",
            "artifact_type",
            "dependency_mode",
            "url",
            "sha256",
            "size",
            "permissions",
            "update_policy",
            "breaking",
            "manual_update",
            "security",
            "changelog",
        }
        obj = self._object(version, path, allowed, required)
        if obj is None:
            return None

        version_string = self._pattern(
            obj.get("version"),
            _path_key(path, "version"),
            VERSION_RE,
            maximum=40,
            label="version",
        )

        released = self._date(obj.get("released"), _path_key(path, "released"))
        if released is not None:
            latest = (self.now + _dt.timedelta(hours=24)).date()
            if released > latest:
                self.error(
                    "E_RELEASED",
                    _path_key(path, "released"),
                    "released date is more than 24 hours in the future",
                )

        min_fw_value = obj.get("min_fw")
        min_fw = self._firmware(min_fw_value, _path_key(path, "min_fw"))
        max_fw = None
        if "max_fw" in obj:
            max_fw = self._firmware(
                obj.get("max_fw"), _path_key(path, "max_fw")
            )
        if min_fw is not None and max_fw is not None:
            if max_fw[1] < min_fw[1]:
                self.error(
                    "E_FIRMWARE",
                    _path_key(path, "max_fw"),
                    "max_fw is older than min_fw",
                )

        models = self._validate_models(obj.get("models"), _path_key(path, "models"))
        arch = self._validate_arch(obj.get("arch"), _path_key(path, "arch"))
        compat = self._validate_compat(
            obj.get("compat"), _path_key(path, "compat"), arch
        )

        artifact_type = self._enum(
            obj.get("artifact_type"),
            _path_key(path, "artifact_type"),
            ARTIFACT_TYPES,
        )
        dependency_mode = self._enum(
            obj.get("dependency_mode"),
            _path_key(path, "dependency_mode"),
            DEPENDENCY_MODES,
        )
        extensions = {
            "bundle": (".tar.gz", ".tgz", ".tar.xz"),
            "ipk": (".ipk",),
        }.get(artifact_type or "", None)
        parsed_url = self._url(
            obj.get("url"),
            _path_key(path, "url"),
            allowed_hosts=self.allowed_hosts,
            artifact_extensions=extensions,
            dotfiles=True,
        )
        if parsed_url is not None:
            self._check_url_line(
                parsed_url[0], parsed_url[1], _path_key(path, "url")
            )

        sha256 = self._hash(obj.get("sha256"), _path_key(path, "sha256"))
        size = self._int(
            obj.get("size"),
            _path_key(path, "size"),
            1,
            MAX_ARTIFACT_BYTES,
        )
        del size

        permissions = self._validate_permissions(
            obj.get("permissions"),
            _path_key(path, "permissions"),
            addon_id=addon_id,
        )
        root_permission = any(item.id == "root" for item in permissions)
        if root_permission and trust_level is not None and trust_level != "verified":
            self.error(
                "E_TRUST_ROOT",
                _path_key(path, "permissions"),
                "root permissions require a 'verified' add-on",
            )

        self._artifact_signature(
            sha256,
            obj.get("signature"),
            obj.get("key_id"),
            path,
            trust_level=trust_level,
        )

        dependencies = self._validate_direct_dependencies(
            obj.get("dependencies"),
            _path_key(path, "dependencies"),
            addon_id=addon_id,
        )
        lock = obj.get("dependency_lock")
        if dependencies and lock is None:
            self.error(
                "E_REQUIRED",
                _path_key(path, "dependency_lock"),
                "dependency_lock is required when dependencies are present",
            )
        if lock is not None:
            self._validate_dependency_lock(
                lock,
                _path_key(path, "dependency_lock"),
                dependencies=dependencies,
                arch=arch,
                artifact_type=artifact_type,
                dependency_mode=dependency_mode,
                trust_level=trust_level,
                addon_id=addon_id,
            )

        self._validate_conflicts(
            obj.get("conflicts"),
            _path_key(path, "conflicts"),
            addon_id=addon_id,
            label="conflict",
        )
        self._validate_conflicts(
            obj.get("provides"),
            _path_key(path, "provides"),
            addon_id=addon_id,
            label="provide",
            self_ok=True,
        )

        service = self._validate_service(
            obj.get("service"),
            _path_key(path, "service"),
            permissions=permissions,
            artifact_type=artifact_type,
            trust_level=trust_level,
        )
        del service

        self._validate_config_schema(
            obj.get("config_schema"), _path_key(path, "config_schema")
        )

        rules = self._validate_firewall(
            obj.get("firewall"),
            _path_key(path, "firewall"),
            permissions=permissions,
            root_permission=root_permission,
        )
        self._check_firewall_permissions(
            rules,
            permissions,
            _path_key(path, "firewall"),
        )

        dns_claims = self._validate_dns(
            obj.get("dns"),
            _path_key(path, "dns"),
            permissions=permissions,
        )

        self._validate_hooks(
            obj.get("hooks"),
            _path_key(path, "hooks"),
            artifact_type=artifact_type,
            root_permission=root_permission,
            trust_level=trust_level,
            permissions=permissions,
        )
        self._validate_backup_paths(
            obj.get("backup_paths"),
            _path_key(path, "backup_paths"),
            addon_id=addon_id,
        )

        policy = self._enum(
            obj.get("update_policy"),
            _path_key(path, "update_policy"),
            UPDATE_POLICIES,
        )
        del policy
        breaking = self._bool(obj.get("breaking"), _path_key(path, "breaking"))
        manual_update = self._bool(
            obj.get("manual_update"), _path_key(path, "manual_update")
        )
        self._bool(obj.get("security"), _path_key(path, "security"))
        if breaking is True and manual_update is False:
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "manual_update"),
                "breaking:true implies manual_update:true",
            )

        changelog = self._plain(
            obj.get("changelog"),
            _path_key(path, "changelog"),
            1,
            8192,
            newline=True,
            tab=True,
        )
        self._validate_locale_map(
            obj.get("locales"),
            _path_key(path, "locales"),
            canonical_fields={"changelog": changelog},
            lengths={"changelog": (1, 8192)},
            allow_newline={"changelog"},
            allow_tab={"changelog"},
        )

        if dependency_mode == "private-bundle" and artifact_type not in (
            None,
            "bundle",
        ):
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "dependency_mode"),
                "private-bundle requires artifact_type 'bundle'",
            )
        if (
            artifact_type == "ipk"
            and isinstance(obj.get("service"), Mapping)
            and isinstance(obj["service"].get("exec"), str)
            and obj["service"]["exec"].startswith("files/")
        ):
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "service"),
                "ipk artifacts cannot reference bundle 'files/' paths",
            )
        if (
            root_permission
            and models is not None
            and "*" in models
        ):
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "models"),
                "root add-ons cannot use the '*' model wildcard",
            )

        return VersionResult(path, version_string, sha256, dns_claims)

    def _firmware(
        self, value: Any, path: str
    ) -> tuple[str, tuple[int, int, int]] | None:
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a firmware version string")
            return None
        parsed = _parse_firmware(value)
        if parsed is None:
            self.error(
                "E_FORMAT",
                path,
                "expected a full firmware version such as "
                "3006.102.9_1-gnuton1",
            )
            return None
        if parsed[0] != self.line:
            self.error(
                "E_LINE",
                path,
                f"firmware line {parsed[0]!r} does not match index line "
                f"{self.line!r}",
            )
        return parsed

    def _validate_models(self, value: Any, path: str) -> list[str] | None:
        models = self._array(value, path, 1, MAX_MODELS)
        if models is None:
            return None
        result: list[str] = []
        seen: set[str] = set()
        for index, model in enumerate(models):
            item_path = f"{path}[{index}]"
            if not isinstance(model, str):
                self.error("E_TYPE", item_path, "model must be a string")
                continue
            if model == "*":
                if self.channel == "stable":
                    self.error(
                        "E_TRUST_STABLE",
                        item_path,
                        "the '*' model wildcard is forbidden in stable",
                    )
                result.append(model)
                continue
            if MODEL_RE.fullmatch(model) is None or model.endswith(("-", "_")):
                self.error(
                    "E_FORMAT",
                    item_path,
                    "model must be an uppercase ASUS productid",
                )
                continue
            if model in seen:
                self.error("E_DUPLICATE", item_path, f"duplicate model {model!r}")
            seen.add(model)
            result.append(model)
        return result

    def _validate_arch(self, value: Any, path: str) -> str | None:
        arches = self._array(value, path, 1, 1)
        if arches is None:
            return None
        if len(arches) != 1:
            self.error(
                "E_ARCH", path, "schema 1 requires exactly one architecture"
            )
            return None
        return self._enum(arches[0], f"{path}[0]", ARCHES)

    def _validate_compat(
        self, value: Any, path: str, arch: str | None
    ) -> Mapping[str, Any] | None:
        obj = self._object(
            value,
            path,
            {"kernel", "libc", "entware_arch", "addon_api"},
            {"kernel", "libc", "entware_arch", "addon_api"},
        )
        if obj is None:
            return None

        kernel = self._object(
            obj.get("kernel"),
            _path_key(path, "kernel"),
            {"min", "max"},
            {"min"},
        )
        if kernel is not None:
            minimum = self._version_component(
                kernel.get("min"), _path_key(path, "kernel.min"), 3
            )
            maximum = None
            if "max" in kernel:
                maximum = self._version_component(
                    kernel.get("max"), _path_key(path, "kernel.max"), 3
                )
            if minimum is not None and maximum is not None and maximum < minimum:
                self.error(
                    "E_FIRMWARE",
                    _path_key(path, "kernel.max"),
                    "kernel max is older than min",
                )

        libc = self._object(
            obj.get("libc"),
            _path_key(path, "libc"),
            {"family", "min", "max"},
            {"family", "min"},
        )
        if libc is not None:
            self._enum(
                libc.get("family"),
                _path_key(path, "libc.family"),
                ("glibc", "musl"),
            )
            minimum = self._version_component(
                libc.get("min"), _path_key(path, "libc.min"), (2, 3)
            )
            maximum = None
            if "max" in libc:
                maximum = self._version_component(
                    libc.get("max"), _path_key(path, "libc.max"), (2, 3)
                )
            if minimum is not None and maximum is not None:
                width = max(len(minimum), len(maximum))
                if maximum + (0,) * (width - len(maximum)) < minimum + (
                    0,
                ) * (width - len(minimum)):
                    self.error(
                        "E_CROSS_FIELD",
                        _path_key(path, "libc.max"),
                        "libc max is older than min",
                    )

        entware_arch = self._pattern(
            obj.get("entware_arch"),
            _path_key(path, "entware_arch"),
            ENTWARE_ARCH_RE,
            maximum=64,
            label="Entware architecture",
        )
        if (
            entware_arch is not None
            and arch is not None
            and not _entware_arch_matches(arch, entware_arch)
        ):
            self.error(
                "E_ARCH",
                _path_key(path, "entware_arch"),
                f"Entware architecture {entware_arch!r} does not match "
                f"version arch {arch!r}",
            )

        api = self._object(
            obj.get("addon_api"),
            _path_key(path, "addon_api"),
            {"min", "max"},
            {"min", "max"},
        )
        if api is not None:
            minimum = self._int(
                api.get("min"), _path_key(path, "addon_api.min"), 0, (1 << 31) - 1
            )
            maximum = self._int(
                api.get("max"), _path_key(path, "addon_api.max"), 0, (1 << 31) - 1
            )
            if minimum is not None and maximum is not None:
                if minimum > maximum:
                    self.error(
                        "E_CROSS_FIELD",
                        _path_key(path, "addon_api.max"),
                        "addon_api max is smaller than min",
                    )
                elif (
                    self.manager_addon_api is not None
                    and not (minimum <= self.manager_addon_api <= maximum)
                ):
                    self.error(
                        "E_INCOMPATIBLE",
                        _path_key(path, "addon_api"),
                        f"manager addon API {self.manager_addon_api} is outside "
                        f"{minimum}..{maximum}",
                    )
        return obj

    def _version_component(
        self, value: Any, path: str, components: int | tuple[int, ...]
    ) -> tuple[int, ...] | None:
        if not isinstance(value, str):
            self.error("E_TYPE", path, "expected a version string")
            return None
        parts = value.split(".")
        if len(parts) not in ((components,) if isinstance(components, int) else components):
            self.error("E_FORMAT", path, "invalid version component count")
            return None
        if any(not part.isdigit() or len(part) > 4 for part in parts):
            self.error("E_FORMAT", path, "invalid version component")
            return None
        return tuple(int(part) for part in parts)

    # -- dependencies --------------------------------------------------
    def _package_name(self, value: Any, path: str) -> str | None:
        return self._pattern(
            value, path, PACKAGE_NAME_RE, maximum=64, label="package name"
        )

    def _validate_direct_dependencies(
        self, value: Any, path: str, *, addon_id: str | None
    ) -> list[Mapping[str, Any]]:
        if value is None:
            return []
        entries = self._array(value, path, 0, MAX_DIRECT_DEPENDENCIES)
        if entries is None:
            return []
        result: list[Mapping[str, Any]] = []
        seen: set[str] = set()
        for index, entry in enumerate(entries):
            entry_path = f"{path}[{index}]"
            obj = self._object(
                entry,
                entry_path,
                {"name", "version", "sha256"},
                {"name", "version", "sha256"},
            )
            if obj is None:
                continue
            name = self._package_name(
                obj.get("name"), _path_key(entry_path, "name")
            )
            self._pattern(
                obj.get("version"),
                _path_key(entry_path, "version"),
                VERSION_RE,
                maximum=40,
                label="dependency version",
            )
            self._hash(obj.get("sha256"), _path_key(entry_path, "sha256"))
            if name is not None:
                if addon_id is not None and name == addon_id:
                    self.error(
                        "E_DEPENDENCY",
                        _path_key(entry_path, "name"),
                        "self-dependency is not allowed",
                    )
                if name in seen:
                    self.error(
                        "E_DUPLICATE",
                        _path_key(entry_path, "name"),
                        f"duplicate dependency {name!r}",
                    )
                seen.add(name)
                result.append(obj)
        return result

    def _safe_relative_path(
        self,
        value: Any,
        path: str,
        *,
        maximum: int = 255,
        prefix: str | None = None,
        dotfiles: bool = True,
    ) -> str | None:
        text = self._string(value, path, 1, maximum)
        if text is None:
            return None
        if text.startswith("/") or text.endswith("/") or "\\" in text:
            self.error("E_PATH", path, "expected a normalized relative path")
            return None
        if "//" in text or "\x00" in text:
            self.error("E_PATH", path, "invalid path")
            return None
        if len(text.encode("utf-8")) > maximum:
            self.error("E_PATH", path, f"path exceeds {maximum} bytes")
            return None
        segments = text.split("/")
        if any(segment in ("", ".", "..") for segment in segments):
            self.error("E_PATH", path, "path traversal segment is not allowed")
            return None
        if dotfiles and any(segment.startswith(".") for segment in segments):
            self.error("E_PATH", path, "dotfile segments are not allowed")
            return None
        if prefix is not None and not (
            text == prefix.rstrip("/") or text.startswith(prefix)
        ):
            self.error("E_PATH", path, f"path must be under {prefix!r}")
            return None
        return text

    def _validate_dependency_lock(
        self,
        value: Any,
        path: str,
        *,
        dependencies: Sequence[Mapping[str, Any]],
        arch: str | None,
        artifact_type: str | None,
        dependency_mode: str | None,
        trust_level: str | None,
        addon_id: str | None,
    ) -> None:
        obj = self._object(
            value,
            path,
            {
                "lock_version",
                "generated",
                "arch",
                "install_mode",
                "mirrors",
                "closure",
            },
            {
                "lock_version",
                "generated",
                "arch",
                "install_mode",
                "closure",
            },
        )
        if obj is None:
            return
        self._int(
            obj.get("lock_version"),
            _path_key(path, "lock_version"),
            1,
            1,
        )
        self._timestamp(obj.get("generated"), _path_key(path, "generated"))
        lock_arch = obj.get("arch")
        if not isinstance(lock_arch, str):
            self.error("E_TYPE", _path_key(path, "arch"), "arch must be a string")
        elif arch is not None and lock_arch != arch:
            self.error(
                "E_ARCH",
                _path_key(path, "arch"),
                f"dependency_lock arch {lock_arch!r} does not match version "
                f"arch {arch!r}",
            )
        install_mode = self._enum(
            obj.get("install_mode"),
            _path_key(path, "install_mode"),
            ("embedded-in-bundle", "local-ipk-only"),
        )
        if dependency_mode == "private-bundle" and install_mode not in (
            None,
            "embedded-in-bundle",
        ):
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "install_mode"),
                "private-bundle requires install_mode 'embedded-in-bundle'",
            )
        if dependency_mode == "shared-opkg" and install_mode not in (
            None,
            "local-ipk-only",
        ):
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "install_mode"),
                "shared-opkg requires install_mode 'local-ipk-only'",
            )
        if dependency_mode == "private-bundle" and artifact_type not in (
            None,
            "bundle",
        ):
            self.error(
                "E_CROSS_FIELD",
                path,
                "private-bundle dependencies require a bundle artifact",
            )

        mirrors = obj.get("mirrors")
        mirror_list = self._array(
            mirrors, _path_key(path, "mirrors"), 0, 16
        ) if mirrors is not None else []
        mirror_seen: set[str] = set()
        if mirror_list:
            for index, mirror in enumerate(mirror_list):
                mirror_path = f"{_path_key(path, 'mirrors')}[{index}]"
                if self._url(
                    mirror,
                    mirror_path,
                    allowed_hosts=self.allowed_hosts,
                    dotfiles=True,
                ) is not None:
                    if mirror in mirror_seen:
                        self.error(
                            "E_DUPLICATE",
                            mirror_path,
                            "duplicate mirror URL",
                        )
                    mirror_seen.add(mirror)

        closure = self._array(
            obj.get("closure"), _path_key(path, "closure"), 0, MAX_CLOSURE_ENTRIES
        )
        if closure is None:
            return
        if dependencies and not closure:
            self.error(
                "E_DEPENDENCY",
                _path_key(path, "closure"),
                "closure must not be empty when dependencies exist",
            )

        entries: list[Mapping[str, Any]] = []
        entry_keys: dict[tuple[str, str, str], Mapping[str, Any]] = {}
        total_size = 0
        for index, entry in enumerate(closure):
            entry_path = f"{_path_key(path, 'closure')}[{index}]"
            entry_obj = self._validate_closure_entry(
                entry,
                entry_path,
                arch=arch,
                install_mode=install_mode,
                dependency_mode=dependency_mode,
                trust_level=trust_level,
                addon_id=addon_id,
            )
            if entry_obj is None:
                continue
            name = entry_obj.get("name")
            version = entry_obj.get("version")
            entry_arch = entry_obj.get("arch")
            key = (
                name if isinstance(name, str) else "",
                version if isinstance(version, str) else "",
                entry_arch if isinstance(entry_arch, str) else "",
            )
            if key in entry_keys:
                self.error(
                    "E_DUPLICATE",
                    entry_path,
                    "duplicate closure (name, version, arch) entry",
                )
            else:
                entry_keys[key] = entry_obj
            size = entry_obj.get("size")
            if _is_int(size):
                total_size += size
            entries.append(entry_obj)
        if total_size > MAX_CLOSURE_BYTES:
            self.error(
                "E_DEPENDENCY",
                _path_key(path, "closure"),
                f"closure total size {total_size} exceeds {MAX_CLOSURE_BYTES}",
            )

        # Resolve every depends edge to exactly one exact (name, version, arch).
        edges: dict[tuple[str, str, str], list[tuple[str, str, str]]] = {
            key: [] for key in entry_keys
        }
        for index, entry in enumerate(entries):
            entry_path = f"{_path_key(path, 'closure')}[{index}]"
            depends = entry.get("depends")
            if not isinstance(depends, list):
                continue
            key = (
                entry.get("name", "") if isinstance(entry.get("name"), str) else "",
                entry.get("version", "") if isinstance(entry.get("version"), str) else "",
                entry.get("arch", "") if isinstance(entry.get("arch"), str) else "",
            )
            for dep_index, dep in enumerate(depends):
                dep_path = f"{entry_path}.depends[{dep_index}]"
                if not isinstance(dep, Mapping):
                    continue
                target = (
                    dep.get("name", ""),
                    dep.get("version", ""),
                    dep.get("arch", ""),
                )
                if all(isinstance(part, str) and part for part in target):
                    if target not in entry_keys:
                        self.error(
                            "E_DEPENDENCY",
                            dep_path,
                            f"unresolved dependency edge "
                            f"{target[0]}={target[1]}/{target[2]}",
                        )
                    else:
                        edges.setdefault(key, []).append(target)

        self._detect_dependency_cycles(
            edges, _path_key(path, "closure")
        )

        # Direct dependencies must appear exactly in the closure.
        for index, dep in enumerate(dependencies):
            dep_path = f"{_path_key(path, 'closure')}"
            name = dep.get("name")
            version = dep.get("version")
            sha256 = dep.get("sha256")
            if not all(isinstance(part, str) for part in (name, version, sha256)):
                continue
            matches = [
                entry
                for entry in entries
                if entry.get("name") == name
                and entry.get("version") == version
            ]
            if not matches:
                self.error(
                    "E_DEPENDENCY",
                    dep_path,
                    f"direct dependency {name}={version} is not in the closure",
                )
            elif not any(entry.get("sha256") == sha256 for entry in matches):
                self.error(
                    "E_DEPENDENCY",
                    dep_path,
                    f"direct dependency {name}={version} SHA-256 does not "
                    "match the closure",
                )

    def _validate_closure_entry(
        self,
        value: Any,
        path: str,
        *,
        arch: str | None,
        install_mode: str | None,
        dependency_mode: str | None,
        trust_level: str | None,
        addon_id: str | None,
    ) -> Mapping[str, Any] | None:
        allowed = {
            "name",
            "version",
            "arch",
            "kind",
            "size",
            "sha256",
            "bundle_dir",
            "files",
            "depends",
            "url",
            "signature",
            "key_id",
            "script_paths",
        }
        required = {"name", "version", "arch", "kind", "size", "sha256"}
        obj = self._object(value, path, allowed, required)
        if obj is None:
            return None
        name = self._package_name(obj.get("name"), _path_key(path, "name"))
        self._pattern(
            obj.get("version"),
            _path_key(path, "version"),
            VERSION_RE,
            maximum=40,
            label="closure version",
        )
        entry_arch = obj.get("arch")
        if not isinstance(entry_arch, str):
            self.error("E_TYPE", _path_key(path, "arch"), "arch must be a string")
        elif arch is not None and entry_arch != arch:
            self.error(
                "E_ARCH",
                _path_key(path, "arch"),
                f"closure arch {entry_arch!r} does not match {arch!r}",
            )
        self._enum(obj.get("kind"), _path_key(path, "kind"), ("ipk",))
        self._int(
            obj.get("size"), _path_key(path, "size"), 1, MAX_ARTIFACT_BYTES
        )
        self._hash(obj.get("sha256"), _path_key(path, "sha256"))

        depends = self._array(
            obj.get("depends", []),
            _path_key(path, "depends"),
            0,
            MAX_DIRECT_DEPENDENCIES,
        )
        if depends is not None:
            seen_edges: set[tuple[str, str, str]] = set()
            for index, dep in enumerate(depends):
                dep_path = f"{_path_key(path, 'depends')}[{index}]"
                dep_obj = self._object(
                    dep,
                    dep_path,
                    {"name", "version", "arch"},
                    {"name", "version", "arch"},
                )
                if dep_obj is None:
                    continue
                dep_name = self._package_name(
                    dep_obj.get("name"), _path_key(dep_path, "name")
                )
                self._pattern(
                    dep_obj.get("version"),
                    _path_key(dep_path, "version"),
                    VERSION_RE,
                    maximum=40,
                    label="dependency version",
                )
                dep_arch = dep_obj.get("arch")
                if not isinstance(dep_arch, str):
                    self.error(
                        "E_TYPE", _path_key(dep_path, "arch"), "arch must be a string"
                    )
                elif arch is not None and dep_arch != arch:
                    self.error(
                        "E_ARCH",
                        _path_key(dep_path, "arch"),
                        f"edge arch {dep_arch!r} does not match {arch!r}",
                    )
                edge = (
                    dep_name or "",
                    dep_obj.get("version", "")
                    if isinstance(dep_obj.get("version"), str)
                    else "",
                    dep_arch if isinstance(dep_arch, str) else "",
                )
                if dep_name is not None and name is not None and dep_name == name:
                    self.error(
                        "E_DEPENDENCY",
                        _path_key(dep_path, "name"),
                        "self-dependency edge is not allowed",
                    )
                if edge in seen_edges:
                    self.error(
                        "E_DUPLICATE",
                        dep_path,
                        "duplicate dependency edge",
                    )
                seen_edges.add(edge)

        has_bundle_shape = "bundle_dir" in obj or "files" in obj
        has_opkg_shape = (
            "url" in obj or "signature" in obj or "key_id" in obj or "script_paths" in obj
        )
        if has_bundle_shape and has_opkg_shape:
            self.error(
                "E_DEPENDENCY",
                path,
                "closure entry mixes private-bundle and shared-opkg shapes",
            )
        if dependency_mode == "private-bundle" and has_opkg_shape:
            self.error(
                "E_DEPENDENCY",
                path,
                "private-bundle closure entry cannot carry shared-opkg fields",
            )
        if dependency_mode == "shared-opkg" and has_bundle_shape:
            self.error(
                "E_DEPENDENCY",
                path,
                "shared-opkg closure entry cannot carry bundle_dir/files",
            )
        if install_mode == "embedded-in-bundle" and not has_bundle_shape:
            self.error(
                "E_DEPENDENCY",
                path,
                "embedded-in-bundle closure entries require bundle_dir and files",
            )
        if install_mode == "local-ipk-only" and not has_opkg_shape:
            self.error(
                "E_DEPENDENCY",
                path,
                "local-ipk-only closure entries require url and signature",
            )

        if has_bundle_shape:
            self._safe_relative_path(
                obj.get("bundle_dir"),
                _path_key(path, "bundle_dir"),
                maximum=255,
                prefix="files/deps/",
            )
            files = self._array(
                obj.get("files"), _path_key(path, "files"), 1, 2048
            )
            if files is not None:
                seen_files: set[str] = set()
                for index, file_entry in enumerate(files):
                    file_path = f"{_path_key(path, 'files')}[{index}]"
                    file_obj = self._object(
                        file_entry,
                        file_path,
                        {"path", "size", "sha256"},
                        {"path", "size", "sha256"},
                    )
                    if file_obj is None:
                        continue
                    relative = self._safe_relative_path(
                        file_obj.get("path"),
                        _path_key(file_path, "path"),
                        maximum=255,
                    )
                    if relative is not None:
                        folded = relative.casefold()
                        if folded in seen_files:
                            self.error(
                                "E_DUPLICATE",
                                _path_key(file_path, "path"),
                                "duplicate (case-insensitive) bundle file path",
                            )
                        seen_files.add(folded)
                    self._int(
                        file_obj.get("size"),
                        _path_key(file_path, "size"),
                        0,
                        MAX_DEPENDENCY_FILE_BYTES,
                    )
                    self._hash(
                        file_obj.get("sha256"), _path_key(file_path, "sha256")
                    )

        if has_opkg_shape:
            self._url(
                obj.get("url"),
                _path_key(path, "url"),
                allowed_hosts=self.allowed_hosts,
                artifact_extensions=(".ipk",),
                dotfiles=True,
            )
            signature = obj.get("signature")
            key_id = obj.get("key_id")
            required_signature = trust_level in ("verified", "community")
            if signature is None and required_signature:
                self.error(
                    "E_SIGNATURE_REQUIRED",
                    _path_key(path, "signature"),
                    f"dependency signatures are mandatory for {trust_level!r}",
                )
            elif signature is not None:
                if not isinstance(signature, str):
                    self.error(
                        "E_SIGNATURE_FORMAT",
                        _path_key(path, "signature"),
                        "signature must be a base64 string",
                    )
                else:
                    try:
                        _decode_signature(signature)
                    except ValueError as exc:
                        self.error(
                            "E_SIGNATURE_FORMAT",
                            _path_key(path, "signature"),
                            str(exc),
                        )
                if not isinstance(key_id, str) or not KEY_ID_RE.fullmatch(key_id):
                    self.error(
                        "E_SIGNATURE_KEY_REQUIRED",
                        _path_key(path, "key_id"),
                        "dependency signature requires a key_id",
                    )
                elif (
                    self.trusted_keys is not None
                    and self.verify_signature
                    and isinstance(obj.get("sha256"), str)
                    and SHA256_RE.fullmatch(obj["sha256"])
                ):
                    for error in verify_artifact_signature(
                        obj["sha256"],
                        signature,  # type: ignore[arg-type]
                        key_id,
                        trusted_keys=self.trusted_keys,
                        now=self.now,
                    ):
                        self.errors.append(
                            ValidationError(
                                error.code,
                                _path_key(path, "signature"),
                                error.message,
                            )
                        )
            if "script_paths" in obj:
                script_paths = self._array(
                    obj.get("script_paths"),
                    _path_key(path, "script_paths"),
                    0,
                    MAX_SCRIPT_PATHS,
                )
                if script_paths is not None:
                    seen_paths: set[str] = set()
                    for index, script_path in enumerate(script_paths):
                        item_path = f"{_path_key(path, 'script_paths')}[{index}]"
                        text = self._string(script_path, item_path, 1, 512)
                        if text is None:
                            continue
                        if (
                            not text.startswith("/opt/")
                            or not text.startswith("/")
                            or ".." in text.split("/")
                            or "." in text.split("/")
                            or "//" in text
                            or text.endswith("/")
                            or "\\" in text
                        ):
                            self.error(
                                "E_PATH",
                                item_path,
                                "script_paths must be normalized absolute paths "
                                "under /opt",
                            )
                            continue
                        if text.startswith("/opt/addons/") or text.startswith(
                            "/jffs/addons/.manager"
                        ):
                            self.error(
                                "E_PATH",
                                item_path,
                                "script_paths cannot overwrite manager state or "
                                "add-on data",
                            )
                        if text in seen_paths:
                            self.error(
                                "E_DUPLICATE", item_path, "duplicate script path"
                            )
                        seen_paths.add(text)
        return obj

    def _detect_dependency_cycles(
        self,
        edges: Mapping[tuple[str, str, str], Sequence[tuple[str, str, str]]],
        path: str,
    ) -> None:
        visiting: set[tuple[str, str, str]] = set()
        visited: set[tuple[str, str, str]] = set()

        def visit(node: tuple[str, str, str]) -> bool:
            if node in visiting:
                return True
            if node in visited:
                return False
            visiting.add(node)
            for target in edges.get(node, ()):
                if visit(target):
                    return True
            visiting.remove(node)
            visited.add(node)
            return False

        for node in edges:
            if visit(node):
                self.error(
                    "E_DEPENDENCY",
                    path,
                    f"dependency cycle involving {node[0]}={node[1]}",
                )
                return

    # -- conflicts/provides --------------------------------------------
    def _validate_conflicts(
        self,
        value: Any,
        path: str,
        *,
        addon_id: str | None,
        label: str,
        self_ok: bool = False,
    ) -> None:
        if value is None:
            return
        entries = self._array(value, path, 0, 32)
        if entries is None:
            return
        seen: set[str] = set()
        for index, entry in enumerate(entries):
            item_path = f"{path}[{index}]"
            if not isinstance(entry, str):
                self.error("E_TYPE", item_path, "expected a package or add-on name")
                continue
            if (
                PACKAGE_NAME_RE.fullmatch(entry) is None
                and ADDON_ID_RE.fullmatch(entry) is None
            ):
                self.error(
                    "E_FORMAT",
                    item_path,
                    "expected an exact package or add-on name",
                )
                continue
            if not self_ok and addon_id is not None and entry == addon_id:
                self.error(
                    "E_CROSS_FIELD",
                    item_path,
                    f"self-{label} is not allowed",
                )
            if entry in seen:
                self.error(
                    "E_DUPLICATE", item_path, f"duplicate {label} {entry!r}"
                )
            seen.add(entry)

    # -- permissions ---------------------------------------------------
    def _validate_permissions(
        self, value: Any, path: str, *, addon_id: str | None
    ) -> list[PermissionInfo]:
        entries = self._array(value, path, 0, MAX_PERMISSIONS)
        if entries is None:
            return []
        result: list[PermissionInfo] = []
        seen: set[tuple[str, str]] = set()
        seen_singletons: set[str] = set()
        for index, entry in enumerate(entries):
            entry_path = f"{path}[{index}]"
            obj = self._object(
                entry,
                entry_path,
                {"id", "risk", "consent", "i18n", "purpose", "params"},
                {"id", "risk", "consent", "i18n", "params"},
            )
            if obj is None:
                continue
            permission_id = self._enum(
                obj.get("id"), _path_key(entry_path, "id"), PERMISSION_IDS
            )
            risk = self._enum(
                obj.get("risk"), _path_key(entry_path, "risk"), RISK_LEVELS
            )
            consent = self._enum(
                obj.get("consent"),
                _path_key(entry_path, "consent"),
                CONSENT_LEVELS,
            )
            self._pattern(
                obj.get("i18n"),
                _path_key(entry_path, "i18n"),
                I18N_RE,
                maximum=71,
                label="i18n key",
            )
            if "purpose" in obj:
                self._plain(
                    obj.get("purpose"),
                    _path_key(entry_path, "purpose"),
                    1,
                    160,
                )
            params = obj.get("params")
            if permission_id is not None:
                if permission_id in SINGLETON_PERMISSIONS:
                    if permission_id in seen_singletons:
                        self.error(
                            "E_DUPLICATE",
                            _path_key(entry_path, "id"),
                            f"permission {permission_id!r} is a singleton",
                        )
                    seen_singletons.add(permission_id)
                if isinstance(params, Mapping):
                    try:
                        key = (
                            permission_id,
                            canonical.dumps(params),
                        )
                    except canonical.CanonicalJSONError:
                        key = (permission_id, repr(params))
                    if key in seen:
                        self.error(
                            "E_DUPLICATE",
                            entry_path,
                            "duplicate permission (id, params)",
                        )
                    seen.add(key)
                self._validate_permission_params(
                    permission_id,
                    params,
                    _path_key(entry_path, "params"),
                    addon_id=addon_id,
                )
                risk_floor = RISK_FLOORS[permission_id]
                consent_floor = CONSENT_FLOORS[permission_id]
                if (
                    permission_id == "service.background"
                    and isinstance(params, Mapping)
                    and params.get("run_as") == "root"
                ):
                    risk_floor, consent_floor = "high", "step_up"
                elif (
                    permission_id == "network.open_port"
                    and isinstance(params, Mapping)
                    and params.get("scope") == "wan"
                ):
                    risk_floor, consent_floor = "high", "step_up"
                elif (
                    permission_id == "network.outbound"
                    and isinstance(params, Mapping)
                    and params.get("telemetry") is True
                ):
                    risk_floor, consent_floor = "high", "opt_in"
                if risk is not None and RISK_ORDER[risk] < RISK_ORDER[risk_floor]:
                    self.error(
                        "E_PERMISSION",
                        _path_key(entry_path, "risk"),
                        f"risk {risk!r} is below the {risk_floor!r} floor",
                    )
                if (
                    consent is not None
                    and CONSENT_ORDER[consent] < CONSENT_ORDER[consent_floor]
                ):
                    self.error(
                        "E_PERMISSION",
                        _path_key(entry_path, "consent"),
                        f"consent {consent!r} is weaker than the "
                        f"{consent_floor!r} floor",
                    )
                result.append(
                    PermissionInfo(
                        permission_id,
                        risk,
                        consent,
                        params,
                        entry_path,
                    )
                )
        if not any(item.id == "root" for item in result):
            for item in result:
                if not isinstance(item.params, Mapping):
                    continue
                if item.id == "network.open_port":
                    port = item.params.get("port")
                    if _is_int(port) and port < 1024:
                        self.error(
                            "E_PERMISSION",
                            f"{item.path}.params.port",
                            "ports below 1024 require the root permission",
                        )
                elif item.id == "firewall.forward":
                    for field_name in ("wan_port", "lan_port"):
                        port = item.params.get(field_name)
                        if _is_int(port) and port < 1024:
                            self.error(
                                "E_PERMISSION",
                                f"{item.path}.params.{field_name}",
                                "ports below 1024 require the root permission",
                            )
        return result

    def _validate_permission_params(
        self,
        permission_id: str,
        value: Any,
        path: str,
        *,
        addon_id: str | None,
    ) -> None:
        if not isinstance(value, Mapping):
            self.error("E_TYPE", path, "permission params must be an object")
            return
        if permission_id == "service.background":
            obj = self._object(
                value, path, {"service", "run_as", "autostart"},
                {"service", "run_as", "autostart"},
            )
            if obj is None:
                return
            self._pattern(
                obj.get("service"),
                _path_key(path, "service"),
                re.compile(r"^[a-z0-9][a-z0-9._-]{0,63}$"),
                maximum=64,
                label="service name",
            )
            self._enum(
                obj.get("run_as"), _path_key(path, "run_as"), ("addon", "root")
            )
            self._bool(obj.get("autostart"), _path_key(path, "autostart"))

        elif permission_id == "network.open_port":
            obj = self._object(
                value, path, {"protocol", "port", "scope"},
                {"protocol", "port", "scope"},
            )
            if obj is None:
                return
            self._enum(
                obj.get("protocol"), _path_key(path, "protocol"), ("tcp", "udp")
            )
            self._int(obj.get("port"), _path_key(path, "port"), 1, 65535)
            self._enum(
                obj.get("scope"), _path_key(path, "scope"), ("lan", "wan")
            )

        elif permission_id == "network.outbound":
            obj = self._object(
                value,
                path,
                {"host", "port", "protocol", "purpose", "telemetry"},
                {"host", "port", "protocol"},
            )
            if obj is None:
                return
            self._dns_name(
                obj.get("host"),
                _path_key(path, "host"),
                require_private=False,
                public=True,
            )
            host_value = obj.get("host")
            if isinstance(host_value, str):
                try:
                    ipaddress.ip_address(host_value)
                except ValueError:
                    pass
                else:
                    self.error(
                        "E_DNS",
                        _path_key(path, "host"),
                        "network.outbound host must be a DNS name, not an IP "
                        "address",
                    )
            self._int(obj.get("port"), _path_key(path, "port"), 1, 65535)
            self._enum(
                obj.get("protocol"),
                _path_key(path, "protocol"),
                ("tcp", "udp", "tls"),
            )
            if "purpose" in obj:
                self._plain(
                    obj.get("purpose"), _path_key(path, "purpose"), 1, 160
                )
            if "telemetry" in obj:
                self._bool(
                    obj.get("telemetry"), _path_key(path, "telemetry")
                )

        elif permission_id == "firewall.forward":
            obj = self._object(
                value,
                path,
                {"protocol", "wan_port", "lan_port", "lan_host", "family"},
                {"protocol", "wan_port", "lan_port", "lan_host", "family"},
            )
            if obj is None:
                return
            self._enum(
                obj.get("protocol"), _path_key(path, "protocol"), ("tcp", "udp")
            )
            self._int(
                obj.get("wan_port"), _path_key(path, "wan_port"), 1, 65535
            )
            self._int(
                obj.get("lan_port"), _path_key(path, "lan_port"), 1, 65535
            )
            address = self._ip_address(
                obj.get("lan_host"),
                _path_key(path, "lan_host"),
                allow_router_placeholder=True,
            )
            family = self._enum(
                obj.get("family"),
                _path_key(path, "family"),
                ("ipv4", "ipv6", "both"),
            )
            self._check_ip_family(
                address, family, _path_key(path, "lan_host")
            )

        elif permission_id == "dns.record":
            obj = self._object(
                value, path, {"name", "type", "value", "ttl"},
                {"name", "type", "value", "ttl"},
            )
            if obj is None:
                return
            self._dns_name(
                obj.get("name"), _path_key(path, "name"), require_private=True
            )
            record_type = self._enum(
                obj.get("type"), _path_key(path, "type"), ("A", "AAAA", "CNAME")
            )
            if record_type == "CNAME":
                self._dns_name(
                    obj.get("value"), _path_key(path, "value"),
                    require_private=False,
                )
            else:
                version = 4 if record_type == "A" else 6 if record_type == "AAAA" else None
                self._ip_address(
                    obj.get("value"),
                    _path_key(path, "value"),
                    version=version,
                    allow_router_placeholder=True,
                )
            self._int(obj.get("ttl"), _path_key(path, "ttl"), 60, 86400)

        elif permission_id == "dns.upstream":
            obj = self._object(
                value, path, {"domain", "address", "port", "protocol"},
                {"domain", "address", "port", "protocol"},
            )
            if obj is None:
                return
            self._dns_name(
                obj.get("domain"),
                _path_key(path, "domain"),
                require_private=True,
            )
            self._ip_address(
                obj.get("address"), _path_key(path, "address")
            )
            protocol = self._enum(
                obj.get("protocol"),
                _path_key(path, "protocol"),
                ("udp", "tcp", "tls"),
            )
            port = self._int(
                obj.get("port"), _path_key(path, "port"), 1, 65535
            )
            if protocol is not None and port is not None:
                expected_port = 853 if protocol == "tls" else 53
                if port != expected_port:
                    self.error(
                        "E_DNS",
                        _path_key(path, "port"),
                        f"{protocol} DNS upstream uses port {expected_port}",
                    )

        elif permission_id == "storage.write":
            obj = self._object(
                value, path, {"path", "persistent", "estimate_bytes"},
                {"path", "persistent", "estimate_bytes"},
            )
            if obj is None:
                return
            self._logical_data_path(
                obj.get("path"), _path_key(path, "path"), addon_id=addon_id
            )
            self._bool(obj.get("persistent"), _path_key(path, "persistent"))
            self._int(
                obj.get("estimate_bytes"),
                _path_key(path, "estimate_bytes"),
                0,
                1 << 40,
            )

        elif permission_id == "usb":
            obj = self._object(
                value, path, {"min_free_mb", "filesystems"},
                {"min_free_mb", "filesystems"},
            )
            if obj is None:
                return
            self._int(
                obj.get("min_free_mb"),
                _path_key(path, "min_free_mb"),
                0,
                1 << 40,
            )
            filesystems = self._array(
                obj.get("filesystems"), _path_key(path, "filesystems"), 1, 2
            )
            if filesystems is not None:
                seen: set[str] = set()
                for index, filesystem in enumerate(filesystems):
                    item_path = f"{_path_key(path, 'filesystems')}[{index}]"
                    parsed = self._enum(filesystem, item_path, ("ext4", "ext3"))
                    if parsed is not None and parsed in seen:
                        self.error("E_DUPLICATE", item_path, "duplicate filesystem")
                    seen.add(parsed or "")

        elif permission_id == "root":
            obj = self._object(
                value, path, {"reason", "review_id"}, {"reason", "review_id"}
            )
            if obj is None:
                return
            self._plain(obj.get("reason"), _path_key(path, "reason"), 1, 512)
            self._pattern(
                obj.get("review_id"),
                _path_key(path, "review_id"),
                re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"),
                maximum=128,
                label="review id",
            )

    def _logical_data_path(
        self, value: Any, path: str, *, addon_id: str | None
    ) -> str | None:
        text = self._safe_relative_path(
            value, path, maximum=255, prefix=None, dotfiles=False
        )
        if text is None:
            return None
        if addon_id is not None and not (
            text == f"data/{addon_id}" or text.startswith(f"data/{addon_id}/")
        ):
            self.error(
                "E_PATH",
                path,
                f"logical path must be under data/{addon_id}/",
            )
            return None
        if not text.startswith("data/"):
            self.error("E_PATH", path, "logical path must start with 'data/'")
            return None
        return text

    # -- services ------------------------------------------------------
    def _validate_service(
        self,
        value: Any,
        path: str,
        *,
        permissions: Sequence[PermissionInfo],
        artifact_type: str | None,
        trust_level: str | None,
    ) -> Mapping[str, Any] | None:
        background = [
            item for item in permissions if item.id == "service.background"
        ]
        if value is None:
            if background:
                self.error(
                    "E_REQUIRED",
                    path,
                    "service.background permission requires a service object",
                )
            return None
        obj = self._object(
            value,
            path,
            {
                "type",
                "exec",
                "args",
                "env",
                "user",
                "autostart",
                "health",
                "restart",
            },
            {"type", "exec", "user", "autostart"},
        )
        if obj is None:
            return None
        service_type = self._enum(
            obj.get("type"), _path_key(path, "type"), ("supervised", "init")
        )
        exec_path = self._service_exec(obj.get("exec"), _path_key(path, "exec"))
        if (
            artifact_type == "ipk"
            and isinstance(exec_path, str)
            and exec_path.startswith("files/")
        ):
            self.error(
                "E_CROSS_FIELD",
                _path_key(path, "exec"),
                "ipk artifacts cannot execute bundle 'files/' paths",
            )
        user = self._enum(
            obj.get("user"), _path_key(path, "user"), ("addon", "root")
        )
        autostart = self._bool(
            obj.get("autostart"), _path_key(path, "autostart")
        )
        if service_type == "init" and not any(
            item.id == "root" for item in permissions
        ):
            self.error(
                "E_PERMISSION",
                _path_key(path, "type"),
                "service.type 'init' requires the root permission",
            )
        if user == "root" and not any(
            item.id == "root" for item in permissions
        ):
            self.error(
                "E_PERMISSION",
                _path_key(path, "user"),
                "service.user 'root' requires the root permission",
            )
        if not background:
            self.error(
                "E_CROSS_FIELD",
                path,
                "a service object requires the service.background permission",
            )
        else:
            info = background[0]
            params = info.params if isinstance(info.params, Mapping) else {}
            if user is not None and params.get("run_as") != user:
                self.error(
                    "E_CROSS_FIELD",
                    _path_key(path, "user"),
                    "service.user must equal service.background run_as",
                )
            if autostart is not None and params.get("autostart") != autostart:
                self.error(
                    "E_CROSS_FIELD",
                    _path_key(path, "autostart"),
                    "service.autostart must equal service.background autostart",
                )

        if "args" in obj:
            args = self._array(
                obj.get("args"), _path_key(path, "args"), 0, 64
            )
            if args is not None:
                for index, argument in enumerate(args):
                    item_path = f"{_path_key(path, 'args')}[{index}]"
                    if self._string(argument, item_path, 0, 1024) is None:
                        continue
                    if len(argument.encode("utf-8")) > 1024:
                        self.error("E_LIMIT", item_path, "argument exceeds 1024 bytes")
                        continue
                    if any(
                        ord(character) < 0x20 for character in argument
                    ):
                        self.error(
                            "E_TEXT", item_path, "control characters in argument"
                        )
                        continue
                    self._check_placeholders(argument, item_path)
        if "env" in obj:
            env = obj.get("env")
            if not isinstance(env, Mapping):
                self.error("E_TYPE", _path_key(path, "env"), "env must be an object")
            elif len(env) > 16:
                self.error(
                    "E_LIMIT", _path_key(path, "env"), "env has more than 16 entries"
                )
            else:
                for key, env_value in env.items():
                    key_path = _path_key(_path_key(path, "env"), str(key))
                    if not isinstance(key, str) or ENV_KEY_RE.fullmatch(key) is None:
                        self.error("E_FORMAT", key_path, "invalid environment key")
                        continue
                    if not isinstance(env_value, str):
                        self.error("E_TYPE", key_path, "environment value must be a string")
                        continue
                    if len(env_value) > 1024:
                        self.error("E_LIMIT", key_path, "environment value too long")
                        continue
                    if len(env_value.encode("utf-8")) > 1024:
                        self.error(
                            "E_LIMIT",
                            key_path,
                            "environment value exceeds 1024 bytes",
                        )
                        continue
                    self._check_placeholders(env_value, key_path)
        if "health" in obj:
            self._validate_health(
                obj.get("health"), _path_key(path, "health")
            )
        if "restart" in obj:
            self._validate_restart(
                obj.get("restart"), _path_key(path, "restart")
            )
        del trust_level
        return obj

    def _service_exec(self, value: Any, path: str) -> str | None:
        text = self._string(value, path, 1, 255)
        if text is None:
            return None
        if len(text.encode("utf-8")) > 255:
            self.error("E_PATH", path, "exec path exceeds 255 bytes")
            return None
        if text.startswith("/") or text.endswith("/") or "\\" in text:
            self.error("E_PATH", path, "exec must be a bundle-relative file")
            return None
        if "//" in text or ".." in text.split("/") or "." in text.split("/"):
            self.error("E_PATH", path, "exec path traversal is not allowed")
            return None
        if SHELL_PATH_RE.fullmatch(text) is None:
            self.error(
                "E_PATH",
                path,
                "exec path contains shell metacharacters",
            )
            return None
        if "/opt/etc/init.d/" in "/" + text or text.startswith("etc/init.d/S"):
            self.error(
                "E_PATH",
                path,
                "curated services must not use /opt/etc/init.d/S* scripts",
            )
            return None
        return text

    def _check_placeholders(self, text: str, path: str) -> None:
        index = 0
        allowed = {"data", "config", "release"}
        while True:
            start = text.find("{{", index)
            if start < 0:
                break
            end = text.find("}}", start + 2)
            if end < 0:
                self.error("E_PLACEHOLDER", path, "unterminated placeholder")
                return
            token = text[start + 2 : end]
            if token not in allowed:
                match = PORT_PLACEHOLDER_RE.fullmatch(token)
                if match is None:
                    self.error(
                        "E_PLACEHOLDER",
                        path,
                        f"placeholder {{{{{token}}}}} is not allowed",
                    )
                    return
            index = end + 2
        remainder = text[index:]
        if "{{" in remainder or "}}" in remainder or "{" in remainder or "}" in remainder:
            self.error("E_PLACEHOLDER", path, "unbalanced placeholder braces")

    def _validate_health(self, value: Any, path: str) -> None:
        obj = self._object(
            value,
            path,
            {"type", "host", "port", "timeout_ms", "path"},
            {"type", "timeout_ms"},
        )
        if obj is None:
            return
        health_type = self._enum(
            obj.get("type"),
            _path_key(path, "type"),
            ("process", "tcp", "http"),
        )
        self._int(
            obj.get("timeout_ms"), _path_key(path, "timeout_ms"), 100, 30000
        )
        if health_type == "process":
            extra = set(obj) - {"type", "timeout_ms"}
            if extra:
                self.error(
                    "E_UNKNOWN_FIELD",
                    path,
                    f"process health does not allow {sorted(extra)}",
                )
            return
        if health_type in ("tcp", "http"):
            host = obj.get("host")
            if not isinstance(host, str) or host not in (
                "127.0.0.1",
                "::1",
                "localhost",
            ):
                self.error(
                    "E_SERVICE",
                    _path_key(path, "host"),
                    "health host must be localhost",
                )
            self._int(obj.get("port"), _path_key(path, "port"), 1, 65535)
            if health_type == "http":
                if "path" in obj:
                    request_path = self._string(
                        obj.get("path"), _path_key(path, "path"), 1, 512
                    )
                    if request_path is not None and not request_path.startswith("/"):
                        self.error(
                            "E_SERVICE",
                            _path_key(path, "path"),
                            "health path must start with '/'",
                        )
            else:
                if "path" in obj:
                    self.error(
                        "E_UNKNOWN_FIELD",
                        _path_key(path, "path"),
                        "tcp health does not allow a path",
                    )

    def _validate_restart(self, value: Any, path: str) -> None:
        obj = self._object(
            value,
            path,
            {"policy", "max_retries", "backoff_ms"},
            {"policy", "max_retries", "backoff_ms"},
        )
        if obj is None:
            return
        self._enum(
            obj.get("policy"),
            _path_key(path, "policy"),
            ("always", "on-failure", "never"),
        )
        self._int(
            obj.get("max_retries"), _path_key(path, "max_retries"), 0, 10
        )
        self._int(
            obj.get("backoff_ms"), _path_key(path, "backoff_ms"), 100, 60000
        )

    # -- config schema -------------------------------------------------
    def _validate_config_schema(self, value: Any, path: str) -> None:
        if value is None:
            return
        entries = self._array(value, path, 0, MAX_CONFIG_FIELDS)
        if entries is None:
            return
        seen: set[str] = set()
        for index, entry in enumerate(entries):
            entry_path = f"{path}[{index}]"
            common = {"key", "type", "label_i18n", "required", "restart"}
            type_fields = {
                "bool": {"default"},
                "int": {"default", "min", "max"},
                "port": {"default", "min", "max"},
                "string": {"default", "max_len"},
                "enum": {"default", "values"},
                "path": {"default", "scope", "writable"},
                # "default" is rejected explicitly below; include it here so
                # the error is E_CROSS_FIELD rather than E_UNKNOWN_FIELD.
                "secret": {"default", "max_len"},
            }
            if not isinstance(entry, Mapping):
                self.error("E_TYPE", entry_path, "config entry must be an object")
                continue
            field_type = entry.get("type")
            allowed = common | (
                type_fields.get(field_type, set())
                if isinstance(field_type, str)
                else set()
            )
            obj = self._object(
                entry, entry_path, allowed, {"key", "type", "label_i18n"}
            )
            if obj is None:
                continue
            key = self._pattern(
                obj.get("key"),
                _path_key(entry_path, "key"),
                CONFIG_KEY_RE,
                maximum=64,
                label="config key",
            )
            if key is not None:
                if key in seen:
                    self.error(
                        "E_DUPLICATE",
                        _path_key(entry_path, "key"),
                        f"duplicate config key {key!r}",
                    )
                seen.add(key)
            self._pattern(
                obj.get("label_i18n"),
                _path_key(entry_path, "label_i18n"),
                I18N_RE,
                maximum=71,
                label="i18n key",
            )
            if "required" in obj:
                self._bool(obj.get("required"), _path_key(entry_path, "required"))
            if "restart" in obj:
                self._bool(obj.get("restart"), _path_key(entry_path, "restart"))
            if not isinstance(field_type, str) or field_type not in type_fields:
                self.error(
                    "E_ENUM",
                    _path_key(entry_path, "type"),
                    "type must be bool, int, port, string, enum, path or secret",
                )
                continue

            if field_type == "bool":
                if "default" in obj:
                    self._bool(obj.get("default"), _path_key(entry_path, "default"))
            elif field_type == "int":
                minimum = maximum = None
                if "min" in obj:
                    minimum = self._int(
                        obj.get("min"), _path_key(entry_path, "min"),
                        -(1 << 63), (1 << 63) - 1,
                    )
                if "max" in obj:
                    maximum = self._int(
                        obj.get("max"), _path_key(entry_path, "max"),
                        -(1 << 63), (1 << 63) - 1,
                    )
                if minimum is not None and maximum is not None and minimum > maximum:
                    self.error(
                        "E_CROSS_FIELD",
                        _path_key(entry_path, "max"),
                        "max is smaller than min",
                    )
                if "default" in obj:
                    default = self._int(
                        obj.get("default"), _path_key(entry_path, "default"),
                        -(1 << 63), (1 << 63) - 1,
                    )
                    if (
                        default is not None
                        and minimum is not None
                        and default < minimum
                    ):
                        self.error(
                            "E_CROSS_FIELD",
                            _path_key(entry_path, "default"),
                            "default is below min",
                        )
                    if (
                        default is not None
                        and maximum is not None
                        and default > maximum
                    ):
                        self.error(
                            "E_CROSS_FIELD",
                            _path_key(entry_path, "default"),
                            "default is above max",
                        )
            elif field_type == "port":
                minimum = maximum = None
                if "min" in obj:
                    minimum = self._int(
                        obj.get("min"), _path_key(entry_path, "min"), 1, 65535
                    )
                if "max" in obj:
                    maximum = self._int(
                        obj.get("max"), _path_key(entry_path, "max"), 1, 65535
                    )
                if minimum is not None and maximum is not None and minimum > maximum:
                    self.error(
                        "E_CROSS_FIELD",
                        _path_key(entry_path, "max"),
                        "max is smaller than min",
                    )
                if "default" in obj:
                    default = self._int(
                        obj.get("default"),
                        _path_key(entry_path, "default"),
                        minimum or 1,
                        maximum or 65535,
                    )
                    del default
            elif field_type == "string":
                max_len = None
                if "max_len" in obj:
                    max_len = self._int(
                        obj.get("max_len"),
                        _path_key(entry_path, "max_len"),
                        1,
                        4096,
                    )
                if "default" in obj:
                    default = self._string(
                        obj.get("default"),
                        _path_key(entry_path, "default"),
                        0,
                        4096,
                    )
                    if default is not None and (
                        any(ord(c) < 0x20 or ord(c) == 0x7F for c in default)
                    ):
                        self.error(
                            "E_TEXT",
                            _path_key(entry_path, "default"),
                            "string default cannot contain control characters or tabs",
                        )
                    if (
                        default is not None
                        and max_len is not None
                        and len(default) > max_len
                    ):
                        self.error(
                            "E_CROSS_FIELD",
                            _path_key(entry_path, "default"),
                            "string default exceeds max_len",
                        )
            elif field_type == "enum":
                values = self._array(
                    obj.get("values"), _path_key(entry_path, "values"), 1, 64
                )
                if values is not None:
                    seen_values: set[str] = set()
                    parsed_values: list[str] = []
                    for value_index, option in enumerate(values):
                        option_path = f"{_path_key(entry_path, 'values')}[{value_index}]"
                        parsed = self._plain(
                            option, option_path, 1, 64,
                            html=False, markdown=False,
                        )
                        if parsed is not None:
                            if parsed in seen_values:
                                self.error(
                                    "E_DUPLICATE", option_path, "duplicate enum value"
                                )
                            seen_values.add(parsed)
                            parsed_values.append(parsed)
                    if "default" in obj:
                        default = obj.get("default")
                        if not isinstance(default, str) or default not in parsed_values:
                            self.error(
                                "E_CROSS_FIELD",
                                _path_key(entry_path, "default"),
                                "default must be one of values",
                            )
            elif field_type == "path":
                if "default" in obj:
                    default = self._string(
                        obj.get("default"),
                        _path_key(entry_path, "default"),
                        1,
                        128,
                    )
                    if default is not None and (
                        "/" in default
                        or "\\" in default
                        or default in (".", "..")
                        or default.startswith(".")
                        or re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", default)
                        is None
                    ):
                        self.error(
                            "E_PATH",
                            _path_key(entry_path, "default"),
                            "path default must be a single relative component",
                        )
                if "scope" in obj:
                    self._enum(
                        obj.get("scope"),
                        _path_key(entry_path, "scope"),
                        ("data", "config"),
                    )
                if "writable" in obj:
                    self._bool(
                        obj.get("writable"), _path_key(entry_path, "writable")
                    )
            elif field_type == "secret":
                if "default" in obj:
                    self.error(
                        "E_CROSS_FIELD",
                        _path_key(entry_path, "default"),
                        "secret fields cannot have a default",
                    )
                if "max_len" in obj:
                    self._int(
                        obj.get("max_len"),
                        _path_key(entry_path, "max_len"),
                        1,
                        4096,
                    )

    # -- firewall ------------------------------------------------------
    def _validate_firewall(
        self,
        value: Any,
        path: str,
        *,
        permissions: Sequence[PermissionInfo],
        root_permission: bool,
    ) -> list[tuple[Mapping[str, Any], str]]:
        if value is None:
            return []
        obj = self._object(
            value, path, {"wan_exposure", "rules"}, {"wan_exposure", "rules"}
        )
        if obj is None:
            return []
        wan_exposure = self._bool(
            obj.get("wan_exposure"), _path_key(path, "wan_exposure")
        )
        rules = self._array(
            obj.get("rules"), _path_key(path, "rules"), 0, MAX_FIREWALL_RULES
        )
        if rules is None:
            return []
        result: list[tuple[Mapping[str, Any], str]] = []
        seen: set[tuple[Any, ...]] = set()
        for index, rule in enumerate(rules):
            rule_path = f"{_path_key(path, 'rules')}[{index}]"
            if not isinstance(rule, Mapping):
                self.error("E_TYPE", rule_path, "firewall rule must be an object")
                continue
            op = rule.get("op")
            if op == "open_lan_port":
                allowed = {"op", "protocol", "port", "family", "purpose"}
                required = {"op", "protocol", "port", "family"}
            elif op == "open_wan_port":
                allowed = {"op", "protocol", "port", "family", "purpose", "consent"}
                required = {
                    "op", "protocol", "port", "family", "consent"
                }
            elif op == "forward_port":
                allowed = {
                    "op", "protocol", "wan_port", "lan_port", "family",
                    "lan_host", "purpose",
                }
                required = {
                    "op", "protocol", "wan_port", "lan_port", "family", "lan_host"
                }
            elif op == "join_chain":
                allowed = {"op", "chain"}
                required = {"op", "chain"}
            else:
                self.error(
                    "E_ENUM",
                    _path_key(rule_path, "op"),
                    "unknown firewall operation",
                )
                continue
            rule_obj = self._object(rule, rule_path, allowed, required)
            if rule_obj is None:
                continue
            if "purpose" in rule_obj:
                self._plain(
                    rule_obj.get("purpose"), _path_key(rule_path, "purpose"), 1, 160
                )
            if op == "join_chain":
                chain = self._enum(
                    rule_obj.get("chain"),
                    _path_key(rule_path, "chain"),
                    ("ADDONS_INPUT", "ADDONS_FORWARD"),
                )
                key = (op, chain if chain is not None else "")
            else:
                protocol = self._enum(
                    rule_obj.get("protocol"),
                    _path_key(rule_path, "protocol"),
                    ("tcp", "udp"),
                )
                family = self._enum(
                    rule_obj.get("family"),
                    _path_key(rule_path, "family"),
                    ("ipv4", "ipv6", "both"),
                )
                if op == "forward_port":
                    wan_port = self._int(
                        rule_obj.get("wan_port"),
                        _path_key(rule_path, "wan_port"),
                        1,
                        65535,
                    )
                    lan_port = self._int(
                        rule_obj.get("lan_port"),
                        _path_key(rule_path, "lan_port"),
                        1,
                        65535,
                    )
                    address = self._ip_address(
                        rule_obj.get("lan_host"),
                        _path_key(rule_path, "lan_host"),
                        allow_router_placeholder=True,
                    )
                    self._check_ip_family(
                        address, family, _path_key(rule_path, "lan_host")
                    )
                    key = (op, protocol, wan_port, family)
                    if not root_permission and any(
                        port is not None and port < 1024
                        for port in (wan_port, lan_port)
                    ):
                        self.error(
                            "E_PERMISSION",
                            rule_path,
                            "ports below 1024 require the root permission",
                        )
                else:
                    port = self._int(
                        rule_obj.get("port"),
                        _path_key(rule_path, "port"),
                        1,
                        65535,
                    )
                    key = (op, protocol, port, family)
                    if not root_permission and port is not None and port < 1024:
                        self.error(
                            "E_PERMISSION",
                            rule_path,
                            "ports below 1024 require the root permission",
                        )
                if op == "open_wan_port":
                    if rule_obj.get("consent") != "step_up":
                        self.error(
                            "E_PERMISSION",
                            _path_key(rule_path, "consent"),
                            "open_wan_port requires consent 'step_up'",
                        )
                    if wan_exposure is not True:
                        self.error(
                            "E_PERMISSION",
                            rule_path,
                            "WAN rules require wan_exposure:true",
                        )
                if op == "forward_port" and wan_exposure is not True:
                    self.error(
                        "E_PERMISSION",
                        rule_path,
                        "forward_port requires wan_exposure:true",
                    )
            if key in seen:
                self.error(
                    "E_DUPLICATE", rule_path, "duplicate firewall tuple"
                )
            seen.add(key)
            result.append((rule_obj, rule_path))
        return result

    def _check_firewall_permissions(
        self,
        rules: Sequence[tuple[Mapping[str, Any], str]],
        permissions: Sequence[PermissionInfo],
        path: str,
    ) -> None:
        wan_permissions = [
            item
            for item in permissions
            if item.id == "network.open_port"
            and isinstance(item.params, Mapping)
            and item.params.get("scope") == "wan"
        ]
        forward_permissions = [
            item for item in permissions if item.id == "firewall.forward"
        ]

        wan_rules = [
            (rule, rule_path)
            for rule, rule_path in rules
            if rule.get("op") == "open_wan_port"
        ]
        forward_rules = [
            (rule, rule_path)
            for rule, rule_path in rules
            if rule.get("op") == "forward_port"
        ]

        for info in wan_permissions:
            params = info.params
            assert isinstance(params, Mapping)
            if not all(
                key in params for key in ("protocol", "port")
            ):
                continue
            match = any(
                rule.get("protocol") == params.get("protocol")
                and rule.get("port") == params.get("port")
                for rule, _ in wan_rules
            )
            if not match:
                self.error(
                    "E_PERMISSION",
                    info.path,
                    "WAN open_port permission requires a matching "
                    "open_wan_port firewall rule",
                )
        for rule, rule_path in wan_rules:
            match = any(
                isinstance(info.params, Mapping)
                and info.params.get("protocol") == rule.get("protocol")
                and info.params.get("port") == rule.get("port")
                for info in wan_permissions
            )
            if not match:
                self.error(
                    "E_PERMISSION",
                    rule_path,
                    "open_wan_port rule requires a matching WAN "
                    "network.open_port permission",
                )

        for info in forward_permissions:
            params = info.params
            if not isinstance(params, Mapping):
                continue
            required = ("protocol", "wan_port", "lan_port", "lan_host", "family")
            if not all(key in params for key in required):
                continue
            match = any(
                all(rule.get(key) == params.get(key) for key in required)
                for rule, _ in forward_rules
            )
            if not match:
                self.error(
                    "E_PERMISSION",
                    info.path,
                    "firewall.forward permission requires a matching "
                    "forward_port rule",
                )
        for rule, rule_path in forward_rules:
            match = any(
                isinstance(info.params, Mapping)
                and all(info.params.get(key) == rule.get(key) for key in (
                    "protocol", "wan_port", "lan_port", "lan_host", "family"
                ))
                for info in forward_permissions
            )
            if not match:
                self.error(
                    "E_PERMISSION",
                    rule_path,
                    "forward_port rule requires a matching firewall.forward "
                    "permission",
                )
        del path

    # -- DNS -----------------------------------------------------------
    def _validate_dns(
        self,
        value: Any,
        path: str,
        *,
        permissions: Sequence[PermissionInfo],
    ) -> list[tuple[str, str]]:
        if value is None:
            return []
        obj = self._object(
            value,
            path,
            {"ownership", "records", "forwarders"},
            {"ownership"},
        )
        if obj is None:
            return []
        ownership = self._array(
            obj.get("ownership"),
            _path_key(path, "ownership"),
            1,
            MAX_DNS_OWNERSHIP,
        )
        ownership_names: list[str] = []
        if ownership is not None:
            seen_owner: set[str] = set()
            for index, name in enumerate(ownership):
                item_path = f"{_path_key(path, 'ownership')}[{index}]"
                parsed = self._dns_name(
                    name, item_path, require_private=True
                )
                if parsed is None:
                    continue
                if parsed in seen_owner:
                    self.error("E_DUPLICATE", item_path, "duplicate ownership name")
                seen_owner.add(parsed)
                ownership_names.append(parsed)

        records_value = obj.get("records", [])
        records = self._array(
            records_value, _path_key(path, "records"), 0, MAX_DNS_RECORDS
        )
        record_names: set[str] = set()
        record_claims: list[tuple[str, str]] = []
        if records is not None:
            for index, record in enumerate(records):
                record_path = f"{_path_key(path, 'records')}[{index}]"
                record_obj = self._object(
                    record,
                    record_path,
                    {"op", "name", "type", "value", "ttl"},
                    {"op", "name", "type", "value", "ttl"},
                )
                if record_obj is None:
                    continue
                op = self._enum(
                    record_obj.get("op"),
                    _path_key(record_path, "op"),
                    ("host_record", "cname"),
                )
                record_type = self._enum(
                    record_obj.get("type"),
                    _path_key(record_path, "type"),
                    ("A", "AAAA", "CNAME"),
                )
                if op == "host_record" and record_type == "CNAME":
                    self.error(
                        "E_DNS",
                        _path_key(record_path, "type"),
                        "host_record requires type A or AAAA",
                    )
                if op == "cname" and record_type not in (None, "CNAME"):
                    self.error(
                        "E_DNS",
                        _path_key(record_path, "type"),
                        "cname requires type CNAME",
                    )
                name = self._dns_name(
                    record_obj.get("name"),
                    _path_key(record_path, "name"),
                    require_private=True,
                )
                if name is not None:
                    if name in record_names:
                        self.error(
                            "E_DUPLICATE",
                            _path_key(record_path, "name"),
                            "duplicate DNS record name",
                        )
                    record_names.add(name)
                    record_claims.append((name, _path_key(record_path, "name")))
                    if ownership_names and not any(
                        name == owner or name.endswith("." + owner)
                        for owner in ownership_names
                    ):
                        self.error(
                            "E_DNS",
                            _path_key(record_path, "name"),
                            "DNS record name is not covered by ownership",
                        )
                if record_type == "CNAME":
                    self._dns_name(
                        record_obj.get("value"),
                        _path_key(record_path, "value"),
                        require_private=False,
                    )
                elif record_type in ("A", "AAAA"):
                    self._ip_address(
                        record_obj.get("value"),
                        _path_key(record_path, "value"),
                        version=4 if record_type == "A" else 6,
                        allow_router_placeholder=True,
                    )
                self._int(
                    record_obj.get("ttl"), _path_key(record_path, "ttl"), 60, 86400
                )

        forwarders_value = obj.get("forwarders", [])
        forwarders = self._array(
            forwarders_value,
            _path_key(path, "forwarders"),
            0,
            MAX_DNS_FORWARDERS,
        )
        forwarder_domains: dict[str, list[tuple[str, str]]] = {}
        forward_claims: list[tuple[str, str]] = []
        if forwarders is not None:
            for index, forwarder in enumerate(forwarders):
                forwarder_path = f"{_path_key(path, 'forwarders')}[{index}]"
                forward_obj = self._object(
                    forwarder,
                    forwarder_path,
                    {"op", "domain", "upstreams"},
                    {"op", "domain", "upstreams"},
                )
                if forward_obj is None:
                    continue
                self._enum(
                    forward_obj.get("op"),
                    _path_key(forwarder_path, "op"),
                    ("forward_domain",),
                )
                domain = self._dns_name(
                    forward_obj.get("domain"),
                    _path_key(forwarder_path, "domain"),
                    require_private=True,
                )
                if domain is not None:
                    if domain in forwarder_domains:
                        self.error(
                            "E_DUPLICATE",
                            _path_key(forwarder_path, "domain"),
                            "duplicate forward domain",
                        )
                    forwarder_domains.setdefault(domain, []).append(
                        (forwarder_path, domain)
                    )
                    forward_claims.append(
                        (domain, _path_key(forwarder_path, "domain"))
                    )
                upstreams = self._array(
                    forward_obj.get("upstreams"),
                    _path_key(forwarder_path, "upstreams"),
                    1,
                    4,
                )
                if upstreams is None:
                    continue
                seen_upstreams: set[tuple[str, int, str]] = set()
                for upstream_index, upstream in enumerate(upstreams):
                    upstream_path = (
                        f"{_path_key(forwarder_path, 'upstreams')}"
                        f"[{upstream_index}]"
                    )
                    upstream_obj = self._object(
                        upstream,
                        upstream_path,
                        {"address", "port", "protocol"},
                        {"address", "port", "protocol"},
                    )
                    if upstream_obj is None:
                        continue
                    address = self._ip_address(
                        upstream_obj.get("address"),
                        _path_key(upstream_path, "address"),
                    )
                    protocol = self._enum(
                        upstream_obj.get("protocol"),
                        _path_key(upstream_path, "protocol"),
                        ("udp", "tcp", "tls"),
                    )
                    port = self._int(
                        upstream_obj.get("port"),
                        _path_key(upstream_path, "port"),
                        1,
                        65535,
                    )
                    if protocol is not None and port is not None:
                        expected = 853 if protocol == "tls" else 53
                        if port != expected:
                            self.error(
                                "E_DNS",
                                _path_key(upstream_path, "port"),
                                f"{protocol} DNS upstream uses port {expected}",
                            )
                    marker = (
                        str(address) if address is not None else "",
                        port or 0,
                        protocol or "",
                    )
                    if marker in seen_upstreams:
                        self.error(
                            "E_DUPLICATE",
                            upstream_path,
                            "duplicate DNS upstream",
                        )
                    seen_upstreams.add(marker)

        self._check_dns_permissions(
            permissions,
            record_names,
            forwarder_domains,
            records if records is not None else [],
            forwarders if forwarders is not None else [],
            path,
        )
        ownership_claims = [
            (name, f"{_path_key(path, 'ownership')}[{index}]")
            for index, name in enumerate(ownership_names)
        ]
        return ownership_claims + record_claims + forward_claims

    def _check_dns_permissions(
        self,
        permissions: Sequence[PermissionInfo],
        record_names: set[str],
        forwarder_domains: Mapping[str, Any],
        records: Sequence[Any],
        forwarders: Sequence[Any],
        path: str,
    ) -> None:
        record_permissions = [
            item for item in permissions if item.id == "dns.record"
        ]
        upstream_permissions = [
            item for item in permissions if item.id == "dns.upstream"
        ]

        record_objects = [
            record for record in records
            if isinstance(record, Mapping)
        ]
        for info in record_permissions:
            params = info.params
            if not isinstance(params, Mapping):
                continue
            required = ("name", "type", "value", "ttl")
            if not all(key in params for key in required):
                continue
            matches = [
                record
                for record in record_objects
                if all(record.get(key) == params.get(key) for key in required)
            ]
            if not matches:
                self.error(
                    "E_DNS",
                    info.path,
                    "dns.record permission must match a DNS record's exact "
                    "name, type, value and TTL",
                )
        for record in record_objects:
            if not all(
                key in record for key in ("name", "type", "value", "ttl")
            ):
                continue
            matches = [
                info
                for info in record_permissions
                if isinstance(info.params, Mapping)
                and all(
                    info.params.get(key) == record.get(key)
                    for key in ("name", "type", "value", "ttl")
                )
            ]
            if not matches:
                self.error(
                    "E_DNS",
                    path,
                    f"DNS record {record.get('name')!r} has no matching "
                    "dns.record permission",
                )

        forwarder_objects = [
            forwarder for forwarder in forwarders
            if isinstance(forwarder, Mapping)
        ]
        for info in upstream_permissions:
            params = info.params
            if not isinstance(params, Mapping):
                continue
            domain = params.get("domain")
            if not isinstance(domain, str):
                continue
            if domain not in forwarder_domains:
                self.error(
                    "E_DNS",
                    info.path,
                    "dns.upstream permission requires a matching forwarder "
                    "for its exact domain",
                )
                continue
            required = ("address", "port", "protocol")
            if not all(key in params for key in required):
                continue
            matches_upstream = False
            for forwarder in forwarder_objects:
                if forwarder.get("domain") != domain:
                    continue
                upstreams = forwarder.get("upstreams")
                if not isinstance(upstreams, list):
                    continue
                for upstream in upstreams:
                    if isinstance(upstream, Mapping) and all(
                        upstream.get(key) == params.get(key)
                        for key in required
                    ):
                        matches_upstream = True
                        break
                if matches_upstream:
                    break
            if not matches_upstream:
                self.error(
                    "E_DNS",
                    info.path,
                    "dns.upstream permission address/port/protocol must match "
                    "a forwarder upstream",
                )
        for forwarder in forwarder_objects:
            domain = forwarder.get("domain")
            if not isinstance(domain, str):
                continue
            matches = [
                info
                for info in upstream_permissions
                if isinstance(info.params, Mapping)
                and info.params.get("domain") == domain
            ]
            if not matches:
                self.error(
                    "E_DNS",
                    path,
                    f"DNS forwarder {domain!r} has no matching dns.upstream "
                    "permission",
                )

    def _register_dns_claim(
        self, name: str, addon_id: str | None, path: str
    ) -> None:
        for existing, owner, _ in self._dns_claims:
            if owner == addon_id:
                continue
            if (
                name == existing
                or name.endswith("." + existing)
                or existing.endswith("." + name)
            ):
                self.error(
                    "E_DNS",
                    path,
                    f"DNS name {name!r} conflicts with {existing!r} owned by "
                    f"add-on {owner!r}",
                )
        self._dns_claims.append((name, addon_id, path))

    # -- hooks / backup ------------------------------------------------
    def _validate_hooks(
        self,
        value: Any,
        path: str,
        *,
        artifact_type: str | None,
        root_permission: bool,
        trust_level: str | None,
        permissions: Sequence[PermissionInfo],
    ) -> None:
        if value is None:
            return
        if artifact_type == "ipk":
            self.error(
                "E_CROSS_FIELD",
                path,
                "ipk artifacts cannot carry bundle lifecycle hooks",
            )
            return
        obj = self._object(value, path, set(HOOK_NAMES), set())
        if obj is None:
            return
        for hook_name, hook in obj.items():
            hook_path = _path_key(path, str(hook_name))
            hook_obj = self._object(
                hook,
                hook_path,
                {"path", "timeout"},
                {"path", "timeout"},
            )
            if hook_obj is None:
                continue
            self._safe_relative_path(
                hook_obj.get("path"),
                _path_key(hook_path, "path"),
                maximum=255,
                dotfiles=False,
            )
            self._int(
                hook_obj.get("timeout"),
                _path_key(hook_path, "timeout"),
                1,
                120,
            )
        if any(
            item.id == "root" for item in permissions
        ):
            if trust_level not in (None, "verified"):
                self.error(
                    "E_TRUST_ROOT",
                    path,
                    "root hooks require a verified add-on",
                )
        del root_permission

    def _validate_backup_paths(
        self, value: Any, path: str, *, addon_id: str | None
    ) -> None:
        if value is None:
            return
        entries = self._array(value, path, 0, MAX_BACKUP_PATHS)
        if entries is None:
            return
        seen: set[str] = set()
        for index, entry in enumerate(entries):
            item_path = f"{path}[{index}]"
            parsed = self._safe_relative_path(
                entry, item_path, maximum=255, dotfiles=False
            )
            if parsed is None:
                continue
            if addon_id is not None and not (
                parsed == f"data/{addon_id}"
                or parsed.startswith(f"data/{addon_id}/")
            ):
                self.error(
                    "E_PATH",
                    item_path,
                    f"backup path must be under data/{addon_id}/",
                )
            if parsed in seen:
                self.error("E_DUPLICATE", item_path, "duplicate backup path")
            seen.add(parsed)

    # -- revocations ---------------------------------------------------
    def _validate_revocation(
        self,
        value: Any,
        path: str,
        coverage: dict[str, set[str] | None],
    ) -> None:
        obj = self._object(
            value,
            path,
            {
                "id",
                "publisher",
                "versions",
                "severity",
                "reason",
                "summary",
                "cve",
                "fixed_in",
                "action",
                "issued",
                "url",
            },
            {
                "id",
                "publisher",
                "versions",
                "severity",
                "reason",
                "summary",
                "action",
                "issued",
            },
        )
        if obj is None:
            return
        addon_id = self._pattern(
            obj.get("id"),
            _path_key(path, "id"),
            ADDON_ID_RE,
            maximum=64,
            label="add-on id",
        )
        if isinstance(obj.get("id"), str) and ADDON_ID_RE.fullmatch(obj.get("id")):
            labels = obj["id"].split(".")
            if len(labels) < 2 or len(labels) > 3:
                self.error(
                    "E_FORMAT",
                    _path_key(path, "id"),
                    "add-on id needs 2..3 labels",
                )
                addon_id = None
            else:
                for label in labels:
                    if len(label) > 32 or label.startswith("-") or label.endswith("-"):
                        self.error(
                            "E_FORMAT",
                            _path_key(path, "id"),
                            "invalid add-on id label",
                        )
                        addon_id = None
                        break
        publisher = self._plain(
            obj.get("publisher"), _path_key(path, "publisher"), 1, 64
        )

        versions = self._array(
            obj.get("versions"), _path_key(path, "versions"), 1, 40
        )
        parsed_versions: list[str] = []
        if versions is not None:
            seen_versions: set[str] = set()
            for index, version in enumerate(versions):
                item_path = f"{_path_key(path, 'versions')}[{index}]"
                if version == "*":
                    parsed_versions.append("*")
                    continue
                parsed = self._pattern(
                    version,
                    item_path,
                    VERSION_RE,
                    maximum=40,
                    label="version",
                )
                if parsed is not None:
                    if parsed in seen_versions:
                        self.error(
                            "E_DUPLICATE", item_path, "duplicate version"
                        )
                    seen_versions.add(parsed)
                    parsed_versions.append(parsed)
            if "*" in parsed_versions and len(parsed_versions) > 1:
                self.error(
                    "E_ENUM",
                    _path_key(path, "versions"),
                    "'*' must be the only entry in versions",
                )

        severity = self._enum(
            obj.get("severity"),
            _path_key(path, "severity"),
            SEVERITIES,
        )
        self._enum(obj.get("reason"), _path_key(path, "reason"), REASONS)
        self._plain(
            obj.get("summary"), _path_key(path, "summary"), 1, 512
        )
        if "cve" in obj:
            self._pattern(
                obj.get("cve"), _path_key(path, "cve"), CVE_RE, label="CVE id"
            )
        fixed_in = None
        if "fixed_in" in obj:
            fixed_in = self._pattern(
                obj.get("fixed_in"),
                _path_key(path, "fixed_in"),
                VERSION_RE,
                maximum=40,
                label="fixed_in version",
            )
        action = self._enum(
            obj.get("action"),
            _path_key(path, "action"),
            REVOCATION_ACTIONS,
        )
        if severity is not None and action is not None:
            default = SEVERITY_DEFAULT_ACTION[severity]
            if ACTION_ORDER[action] < ACTION_ORDER[default]:
                self.error(
                    "E_REVOCATION",
                    _path_key(path, "action"),
                    f"action {action!r} is weaker than the {default!r} default "
                    f"for severity {severity!r}",
                )
        issued = self._timestamp(
            obj.get("issued"), _path_key(path, "issued")
        )
        del issued
        if "url" in obj:
            self._url(
                obj.get("url"),
                _path_key(path, "url"),
                allowed_hosts=None,
                dotfiles=False,
                fragment=True,
            )

        if addon_id is not None:
            expected_publisher = None
            if self.catalog is not None:
                catalog_addon = self.catalog.get(addon_id)
                if isinstance(catalog_addon, Mapping):
                    expected_publisher = catalog_addon.get("publisher")
                    catalog_versions = catalog_addon.get("versions", [])
                    if not isinstance(catalog_versions, list):
                        catalog_versions = []
                    versions_in_catalog = {
                        item.get("version")
                        for item in catalog_versions
                        if isinstance(item, Mapping)
                        and isinstance(item.get("version"), str)
                    }
                    if fixed_in is not None:
                        revoked = [
                            version
                            for version in parsed_versions
                            if version != "*"
                        ]
                        if "*" in parsed_versions:
                            revoked = [
                                item.get("version")
                                for item in catalog_versions
                                if isinstance(item, Mapping)
                                and isinstance(item.get("version"), str)
                            ]
                        exists = fixed_in in versions_in_catalog
                        newer = bool(revoked) and all(
                            _version_at_least(fixed_in, version)
                            and fixed_in != version
                            for version in revoked
                        )
                        if not exists and not newer:
                            self.error(
                                "E_REVOCATION",
                                _path_key(path, "fixed_in"),
                                "fixed_in must exist in the index or be newer "
                                "than the revoked versions",
                            )
            if (
                expected_publisher is not None
                and publisher is not None
                and publisher != expected_publisher
            ):
                self.error(
                    "E_REVOCATION",
                    _path_key(path, "publisher"),
                    f"publisher {publisher!r} does not match the catalog "
                    f"entry {expected_publisher!r}",
                )
            existing = coverage.get(addon_id)
            if "*" in parsed_versions:
                if addon_id in coverage:
                    self.error(
                        "E_DUPLICATE",
                        _path_key(path, "versions"),
                        "a wildcard revocation overlaps another entry",
                    )
                coverage[addon_id] = None
            else:
                if addon_id not in coverage:
                    coverage[addon_id] = set()
                current = coverage[addon_id]
                if current is None:
                    self.error(
                        "E_DUPLICATE",
                        _path_key(path, "versions"),
                        "revocation overlaps an earlier wildcard entry",
                    )
                else:
                    for version in parsed_versions:
                        if version in current:
                            self.error(
                                "E_DUPLICATE",
                                _path_key(path, "versions"),
                                f"duplicate revocation for version {version!r}",
                            )
                        current.add(version)


# ---------------------------------------------------------------------------
# Convenience API
# ---------------------------------------------------------------------------


def validate_index(
    document: Any,
    *,
    expected_line: str = "3006",
    expected_channel: str | None = None,
    **kwargs: Any,
) -> list[ValidationError]:
    validator = CatalogValidator(
        kind="index",
        expected_line=expected_line,
        expected_channel=expected_channel,
        **kwargs,
    )
    return validator.validate_index(document)


def validate_revocations(
    document: Any,
    *,
    expected_line: str = "3006",
    expected_channel: str | None = None,
    **kwargs: Any,
) -> list[ValidationError]:
    validator = CatalogValidator(
        kind="revocations",
        expected_line=expected_line,
        expected_channel=expected_channel,
        **kwargs,
    )
    return validator.validate_revocations(document)


def load_document(
    path: str | os.PathLike[str],
    *,
    kind: str = "index",
    max_bytes: int | None = None,
) -> Any:
    blob = Path(path).read_bytes()
    limit = max_bytes
    if limit is None:
        limit = MAX_INDEX_BYTES if kind == "index" else MAX_REVOCATION_BYTES
    return canonical.loads(blob, max_bytes=limit)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _load_trusted_key_argument(value: str) -> tuple[str, str | bytes]:
    if "=" not in value:
        raise argparse.ArgumentTypeError(
            "expected KEY_ID=BASE64 or KEY_ID=@FILE"
        )
    key_id, key_value = value.split("=", 1)
    if not KEY_ID_RE.fullmatch(key_id):
        raise argparse.ArgumentTypeError(f"invalid key_id {key_id!r}")
    if key_value.startswith("@"):
        try:
            raw = Path(key_value[1:]).read_bytes()
        except OSError as exc:
            raise argparse.ArgumentTypeError(
                f"cannot read public key {key_value[1:]}: {exc}"
            )
        if len(raw) == 32:
            return key_id, raw
        key_value = raw.decode("ascii").strip()
    return key_id, key_value


def _build_trust_store(
    args: argparse.Namespace,
) -> dict[str, Any] | None:
    store: dict[str, Any] = {}
    if args.trusted_keys:
        try:
            payload = json.loads(Path(args.trusted_keys).read_text("utf-8"))
        except (OSError, ValueError) as exc:
            raise SystemExit(f"cannot read trusted keys: {exc}")
        normalized = normalize_trusted_keys(payload)
        assert normalized is not None
        store.update(normalized)
    for key_id, key_value in args.trusted_key or []:
        if isinstance(key_value, (bytes, bytearray)):
            store[key_id] = bytes(key_value)
        else:
            store[key_id] = key_value
    return store or None


def _parse_now(value: str | None) -> _dt.datetime | None:
    if value is None:
        return None
    try:
        return parse_rfc3339(value)
    except ValueError as exc:
        raise SystemExit(f"invalid --now: {exc}")


def _sidecar_for(path: str, explicit: str | None, disabled: bool) -> Any:
    if disabled:
        return None
    candidate = explicit or (path + ".sig")
    if not os.path.exists(candidate):
        if explicit:
            raise SystemExit(f"sidecar {candidate} does not exist")
        return None
    try:
        return Path(candidate).read_bytes()
    except OSError as exc:
        raise SystemExit(f"cannot read sidecar {candidate}: {exc}")


def _emit_errors(
    errors: Sequence[ValidationError], *, as_json: bool, kind: str
) -> None:
    if as_json:
        print(
            json.dumps(
                {
                    "valid": not errors,
                    "kind": kind,
                    "errors": [error.as_dict() for error in errors],
                },
                indent=2,
                sort_keys=True,
            )
        )
    else:
        for error in errors:
            print(f"ERROR {error.code} {error.path}: {error.message}", file=sys.stderr)
        if errors:
            print(f"{len(errors)} error(s)", file=sys.stderr)


def _run_document_command(args: argparse.Namespace, kind: str) -> int:
    try:
        document = load_document(args.path, kind=kind)
    except OSError as exc:
        print(f"cannot read {args.path}: {exc}", file=sys.stderr)
        return 2
    except canonical.CanonicalJSONError as exc:
        error = ValidationError("E_JSON", exc.path, exc.message)
        _emit_errors([error], as_json=args.json, kind=kind)
        return 1

    try:
        trust = _build_trust_store(args)
    except (SystemExit, ValueError) as exc:
        print(f"invalid trust store: {exc}", file=sys.stderr)
        return 2
    if trust is None and not args.skip_signature:
        print(
            "no trusted keys supplied; use --trusted-keys/--trusted-key or "
            "--skip-signature for structural validation only",
            file=sys.stderr,
        )
    sidecar = None
    try:
        sidecar = _sidecar_for(args.path, args.sig, args.no_sidecar)
    except SystemExit as exc:
        print(str(exc), file=sys.stderr)
        return 2
    catalog = None
    if kind == "revocations" and args.catalog_index:
        try:
            catalog_document = load_document(args.catalog_index, kind="index")
        except OSError as exc:
            print(f"cannot read {args.catalog_index}: {exc}", file=sys.stderr)
            return 2
        except canonical.CanonicalJSONError as exc:
            print(f"invalid catalog index: {exc}", file=sys.stderr)
            return 2
        addons = catalog_document.get("addons") if isinstance(catalog_document, Mapping) else None
        if isinstance(addons, list):
            catalog = {
                addon.get("id"): addon
                for addon in addons
                if isinstance(addon, Mapping) and isinstance(addon.get("id"), str)
            }
    try:
        now_value = _parse_now(args.now)
    except SystemExit as exc:
        print(str(exc), file=sys.stderr)
        return 2
    try:
        validator = CatalogValidator(
            kind=kind,
            expected_line=args.line,
            expected_channel=args.channel,
            now=now_value,
            manager_version=args.manager_version,
            manager_addon_api=args.addon_api,
            allowed_hosts=(
                tuple(DEFAULT_ALLOWED_HOSTS) + tuple(args.allow_host)
                if args.allow_host
                else DEFAULT_ALLOWED_HOSTS
            ),
            trusted_keys=trust,
            verify_signature=not args.skip_signature,
            require_trusted_keys=not args.skip_signature,
            sidecar=sidecar,
            stored_serial=args.stored_serial,
            stored_sha256=args.stored_sha256,
            stored_generated=args.stored_generated,
            min_serial=args.min_serial,
            catalog=catalog,
        )
    except ValueError as exc:
        print(f"invalid validator options: {exc}", file=sys.stderr)
        return 2

    if kind == "index":
        errors = validator.validate_index(document)
    else:
        errors = validator.validate_revocations(document)
    _emit_errors(errors, as_json=args.json, kind=kind)
    return 0 if not errors else 1


def _run_verify_artifact(args: argparse.Namespace) -> int:
    if args.sha256 is not None:
        sha256: str | bytes = args.sha256
    else:
        try:
            import hashlib

            sha256 = hashlib.sha256(Path(args.file).read_bytes()).hexdigest()
        except OSError as exc:
            print(f"cannot read {args.file}: {exc}", file=sys.stderr)
            return 2
    signature = args.signature
    if signature is None:
        try:
            signature = Path(args.signature_file).read_text("ascii").strip()
        except OSError as exc:
            print(f"cannot read {args.signature_file}: {exc}", file=sys.stderr)
            return 2
    try:
        trust = _build_trust_store(args)
    except (SystemExit, ValueError) as exc:
        print(f"invalid trust store: {exc}", file=sys.stderr)
        return 2
    if trust is None:
        print(
            "no trusted keys supplied; artifact verification requires "
            "--trusted-keys/--trusted-key",
            file=sys.stderr,
        )
        return 2
    errors = verify_artifact_signature(
        sha256,
        signature,
        args.key_id,
        trusted_keys=trust,
        now=_parse_now(args.now),
    )
    _emit_errors(errors, as_json=args.json, kind="artifact")
    return 0 if not errors else 1


def _add_common_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--line", default="3006", choices=LINES, help="firmware line (default 3006)"
    )
    parser.add_argument(
        "--channel", choices=CHANNELS, default=None, help="expected channel"
    )
    parser.add_argument(
        "--now",
        default=None,
        help="evaluate expiry at this RFC 3339 UTC time instead of wall clock",
    )
    parser.add_argument(
        "--manager-version", default=None, help="manager semver for min_manager"
    )
    parser.add_argument(
        "--addon-api", type=int, default=1, help="manager addon API (default 1)"
    )
    parser.add_argument(
        "--allow-host",
        action="append",
        default=[],
        help="additional allowed host for artifact/icon URLs (repeatable)",
    )
    parser.add_argument(
        "--trusted-keys", default=None, help="JSON trusted key store"
    )
    parser.add_argument(
        "--trusted-key",
        action="append",
        type=_load_trusted_key_argument,
        default=[],
        metavar="ID=BASE64",
        help="trusted public key, base64 or @FILE (repeatable)",
    )
    parser.add_argument(
        "--sig",
        default=None,
        help="detached signature sidecar (default: <document>.sig if present)",
    )
    parser.add_argument(
        "--no-sidecar",
        action="store_true",
        help="do not auto-load <document>.sig",
    )
    parser.add_argument(
        "--skip-signature",
        action="store_true",
        help="structural validation only; do not require trusted keys",
    )
    parser.add_argument(
        "--stored-serial", type=int, default=None, help="stored anti-rollback serial"
    )
    parser.add_argument(
        "--catalog-index",
        default=None,
        help="catalog index for revocation publisher/fixed_in cross-checks",
    )
    parser.add_argument(
        "--stored-sha256",
        default=None,
        help="canonical SHA-256 stored for the current serial",
    )
    parser.add_argument(
        "--stored-generated",
        default=None,
        help="stored generated timestamp for the namespace",
    )
    parser.add_argument(
        "--min-serial", type=int, default=None, help="minimum acceptable serial"
    )
    parser.add_argument(
        "--json", action="store_true", help="emit machine-readable JSON errors"
    )


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="catalog_validate.py",
        description=(
            "Validate a signed AsusWrt-Merlin add-on catalog index or "
            "revocation feed. All errors are reported with JSON paths."
        ),
        epilog=(
            "Signing keys are offline. This validator never invents or repairs "
            "metadata; use --skip-signature only for structural review."
        ),
    )
    subparsers = parser.add_subparsers(dest="mode", required=True)

    index_parser = subparsers.add_parser(
        "index", help="validate and verify a catalog index"
    )
    index_parser.add_argument("path", help="index.json")
    _add_common_arguments(index_parser)

    revocations_parser = subparsers.add_parser(
        "revocations", help="validate and verify a revocation feed"
    )
    revocations_parser.add_argument("path", help="revocations.json")
    _add_common_arguments(revocations_parser)

    artifact_parser = subparsers.add_parser(
        "verify-artifact", help="verify an artifact signature over raw SHA-256"
    )
    source = artifact_parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--sha256", help="artifact SHA-256 (lowercase 64-hex)")
    source.add_argument("--file", help="artifact file to hash and verify")
    signature = artifact_parser.add_mutually_exclusive_group(required=True)
    signature.add_argument("--signature", help="base64 artifact signature")
    signature.add_argument("--signature-file", help="file containing base64 signature")
    artifact_parser.add_argument("--key-id", required=True)
    artifact_parser.add_argument("--trusted-keys", default=None)
    artifact_parser.add_argument(
        "--trusted-key",
        action="append",
        type=_load_trusted_key_argument,
        default=[],
        metavar="ID=BASE64",
    )
    artifact_parser.add_argument("--now", default=None)
    artifact_parser.add_argument("--json", action="store_true")

    args = parser.parse_args(argv)
    if args.mode == "index":
        return _run_document_command(args, "index")
    if args.mode == "revocations":
        return _run_document_command(args, "revocations")
    return _run_verify_artifact(args)


if __name__ == "__main__":
    raise SystemExit(main())
