#!/usr/bin/env python3
"""Restricted canonical JSON profile for the AsusWrt-Merlin add-on catalog.

This is *not* RFC 8785 JCS.  It implements the profile in
``docs/addons/catalog-schema.md`` section 3.2:

* UTF-8 without BOM; lone surrogates and Unicode non-characters rejected.
* Signed object keys are ASCII ``^[A-Za-z0-9_.-]+$`` and sort by byte value.
* No insignificant whitespace: ``,`` and ``:`` only.
* Only ``"``, ``\\`` and code points below ``0x20`` are escaped, as lowercase
  ``\\u00xx``.  ``/`` is not escaped.
* Integers only (no floats, exponents, fractions or leading zeroes).
* ``true``, ``false`` and ``null`` are the only literals.
* Duplicate keys are rejected before canonicalization.

The module deliberately contains its own small JSON parser instead of using
``json.loads`` hooks so every error can carry an exact JSON path (for example
``$.addons[0].versions[1].sha256``).
"""

from __future__ import annotations

import codecs
import hashlib
import re
from typing import Any, Iterable, Mapping

MAX_DEPTH = 16
MAX_DOCUMENT_BYTES = 4 * 1024 * 1024

KEY_RE = re.compile(r"^[A-Za-z0-9_.-]+$")

# Domain separation prefixes from catalog-schema.md section 3.3.
DOMAIN_INDEX = "index"
DOMAIN_ARTIFACT = "artifact"
DOMAIN_REVOCATIONS = "revocations"
DOMAIN_KEY_ROTATION = "key-rotation"

DOMAIN_PREFIXES = {
    DOMAIN_INDEX: b"ASUSWRT-MERLIN-ADDONS/INDEX/V1\n",
    DOMAIN_ARTIFACT: b"ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n",
    DOMAIN_REVOCATIONS: b"ASUSWRT-MERLIN-ADDONS/REVOCATIONS/V1\n",
    DOMAIN_KEY_ROTATION: b"ASUSWRT-MERLIN-ADDONS/KEY-ROTATION/V1\n",
}

SIGNATURE_MEMBERS = ("signature", "signatures")

_ESCAPE_MAP = {
    '"': '\\"',
    "\\": "\\\\",
    "\b": "\\u0008",
    "\f": "\\u000c",
    "\n": "\\u000a",
    "\r": "\\u000d",
    "\t": "\\u0009",
}


class CanonicalJSONError(ValueError):
    """Raised when a document is outside the restricted canonical profile."""

    def __init__(self, message: str, path: str = "$", offset: int | None = None):
        self.message = message
        self.path = path
        self.offset = offset
        suffix = f" (at byte {offset})" if offset is not None else ""
        super().__init__(f"{path}: {message}{suffix}")


def _format_path(parent: str, key: str) -> str:
    if KEY_RE.match(key):
        return f"{parent}.{key}"
    return f"{parent}[{key!r}]"


def _is_noncharacter(codepoint: int) -> bool:
    if 0xFDD0 <= codepoint <= 0xFDEF:
        return True
    return (codepoint & 0xFFFF) in (0xFFFE, 0xFFFF)


def check_codepoint(codepoint: int, path: str = "$") -> None:
    """Reject code points the catalog profile forbids in strings.

    NUL is rejected globally because catalog documents never need it and the
    schema says "no NUL".  Non-characters and lone surrogates are rejected;
    U+FEFF (BOM / zero-width no-break space) is rejected as well.
    """

    if codepoint == 0:
        raise CanonicalJSONError("NUL is not allowed in strings", path)
    if 0xD800 <= codepoint <= 0xDFFF:
        raise CanonicalJSONError("lone surrogate is not allowed", path)
    if _is_noncharacter(codepoint):
        raise CanonicalJSONError("Unicode non-character is not allowed", path)
    if codepoint == 0xFEFF:
        raise CanonicalJSONError("U+FEFF is not allowed", path)


def check_string(value: str, path: str = "$") -> None:
    if not isinstance(value, str):
        raise CanonicalJSONError("expected a string", path)
    for character in value:
        check_codepoint(ord(character), path)


def _escape_string(value: str, path: str) -> str:
    check_string(value, path)
    parts = ['"']
    for character in value:
        mapped = _ESCAPE_MAP.get(character)
        if mapped is not None:
            parts.append(mapped)
        elif ord(character) < 0x20:
            parts.append(f"\\u{ord(character):04x}")
        else:
            parts.append(character)
    parts.append('"')
    return "".join(parts)


class _Parser:
    def __init__(
        self,
        text: str,
        *,
        max_depth: int,
        require_ascii_keys: bool,
    ) -> None:
        self.text = text
        self.length = len(text)
        self.index = 0
        self.max_depth = max_depth
        self.require_ascii_keys = require_ascii_keys

    # -- low level -----------------------------------------------------
    def _peek(self) -> str:
        if self.index >= self.length:
            return ""
        return self.text[self.index]

    def _error(self, message: str, path: str) -> CanonicalJSONError:
        return CanonicalJSONError(message, path, self.index)

    def _skip_ws(self) -> None:
        while self.index < self.length and self.text[self.index] in " \t\r\n":
            self.index += 1

    def _expect(self, character: str, path: str) -> None:
        if self._peek() != character:
            raise self._error(f"expected {character!r}", path)
        self.index += 1

    # -- grammar -------------------------------------------------------
    def parse(self) -> Any:
        self._skip_ws()
        value = self._parse_value("$", 1)
        self._skip_ws()
        if self.index != self.length:
            raise self._error("trailing data after the JSON value", "$")
        return value

    def _parse_value(self, path: str, depth: int) -> Any:
        character = self._peek()
        if character == "{":
            return self._parse_object(path, depth)
        if character == "[":
            return self._parse_array(path, depth)
        if character == '"':
            return self._parse_string(path)
        if character == "t":
            return self._parse_literal("true", True, path)
        if character == "f":
            return self._parse_literal("false", False, path)
        if character == "n":
            return self._parse_literal("null", None, path)
        if character == "-" or (character and character in "0123456789"):
            return self._parse_number(path)
        if not character:
            raise self._error("unexpected end of input", path)
        raise self._error(f"unexpected character {character!r}", path)

    def _parse_literal(self, literal: str, value: Any, path: str) -> Any:
        if not self.text.startswith(literal, self.index):
            raise self._error(f"invalid literal, expected {literal!r}", path)
        self.index += len(literal)
        return value

    def _parse_number(self, path: str) -> int:
        start = self.index
        if self._peek() == "-":
            self.index += 1
            if self._peek() == "0":
                raise self._error("negative zero is not canonical", path)
        if self._peek() == "0":
            self.index += 1
            if self._peek() and self._peek() in "0123456789":
                raise self._error("leading zeroes are not allowed", path)
        elif self._peek() and self._peek() in "123456789":
            while (
                self.index < self.length
                and self.text[self.index] in "0123456789"
            ):
                self.index += 1
        else:
            raise self._error("expected a digit", path)

        if self._peek() and self._peek() in ".eE":
            raise self._error(
                "floating point numbers are not allowed in signed documents",
                path,
            )

        token = self.text[start : self.index]
        try:
            return int(token, 10)
        except ValueError as exc:  # pragma: no cover - defensive
            raise self._error("invalid integer", path) from exc

    def _parse_object(self, path: str, depth: int) -> dict[str, Any]:
        if depth > self.max_depth:
            raise self._error(f"nesting depth exceeds {self.max_depth}", path)
        self._expect("{", path)
        result: dict[str, Any] = {}
        self._skip_ws()
        if self._peek() == "}":
            self.index += 1
            return result
        while True:
            self._skip_ws()
            if self._peek() != '"':
                raise self._error("expected a string object key", path)
            key = self._parse_string(path)
            if self.require_ascii_keys and not KEY_RE.match(key):
                raise self._error(
                    f"object key {key!r} is not ASCII [A-Za-z0-9_.-]+",
                    _format_path(path, key),
                )
            if key in result:
                raise self._error(
                    f"duplicate object key {key!r}", _format_path(path, key)
                )
            self._skip_ws()
            self._expect(":", path)
            self._skip_ws()
            child_path = _format_path(path, key)
            result[key] = self._parse_value(child_path, depth + 1)
            self._skip_ws()
            character = self._peek()
            if character == ",":
                self.index += 1
                continue
            if character == "}":
                self.index += 1
                return result
            raise self._error("expected ',' or '}'", path)

    def _parse_array(self, path: str, depth: int) -> list[Any]:
        if depth > self.max_depth:
            raise self._error(f"nesting depth exceeds {self.max_depth}", path)
        self._expect("[", path)
        result: list[Any] = []
        self._skip_ws()
        if self._peek() == "]":
            self.index += 1
            return result
        while True:
            self._skip_ws()
            child_path = f"{path}[{len(result)}]"
            result.append(self._parse_value(child_path, depth + 1))
            self._skip_ws()
            character = self._peek()
            if character == ",":
                self.index += 1
                continue
            if character == "]":
                self.index += 1
                return result
            raise self._error("expected ',' or ']'", path)

    def _parse_string(self, path: str) -> str:
        self._expect('"', path)
        parts: list[str] = []
        while True:
            if self.index >= self.length:
                raise self._error("unterminated string", path)
            character = self.text[self.index]
            self.index += 1
            if character == '"':
                break
            if character == "\\":
                parts.append(self._parse_escape(path))
                continue
            if ord(character) < 0x20:
                raise self._error("unescaped control character in string", path)
            check_codepoint(ord(character), path)
            parts.append(character)
        return "".join(parts)

    def _parse_escape(self, path: str) -> str:
        if self.index >= self.length:
            raise self._error("unterminated escape sequence", path)
        escaped = self.text[self.index]
        self.index += 1
        simple = {
            '"': '"',
            "\\": "\\",
            "/": "/",
            "b": "\b",
            "f": "\f",
            "n": "\n",
            "r": "\r",
            "t": "\t",
        }
        if escaped in simple:
            value = simple[escaped]
            check_codepoint(ord(value), path)
            return value
        if escaped != "u":
            raise self._error(f"invalid escape sequence \\{escaped}", path)
        codepoint = self._parse_hex4(path)
        if 0xD800 <= codepoint <= 0xDBFF:
            if not self.text.startswith("\\u", self.index):
                raise self._error("high surrogate without low surrogate", path)
            self.index += 2
            low = self._parse_hex4(path)
            if not 0xDC00 <= low <= 0xDFFF:
                raise self._error("invalid low surrogate", path)
            codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00)
        elif 0xDC00 <= codepoint <= 0xDFFF:
            raise self._error("lone low surrogate is not allowed", path)
        check_codepoint(codepoint, path)
        return chr(codepoint)

    def _parse_hex4(self, path: str) -> int:
        token = self.text[self.index : self.index + 4]
        if len(token) != 4 or any(c not in "0123456789abcdefABCDEF" for c in token):
            raise self._error("invalid \\u escape", path)
        self.index += 4
        return int(token, 16)


def loads(
    data: bytes | bytearray | memoryview | str,
    *,
    max_bytes: int | None = MAX_DOCUMENT_BYTES,
    max_depth: int = MAX_DEPTH,
    require_ascii_keys: bool = True,
) -> Any:
    """Parse JSON under the restricted profile.

    Raises :class:`CanonicalJSONError` with a JSON path for any violation.
    """

    if isinstance(data, str):
        text = data
        if text.startswith("\ufeff"):
            raise CanonicalJSONError("UTF-8 BOM is not allowed", "$", 0)
        raw_length = len(text.encode("utf-8"))
    elif isinstance(data, (bytes, bytearray, memoryview)):
        blob = bytes(data)
        raw_length = len(blob)
        if blob.startswith(codecs.BOM_UTF8):
            raise CanonicalJSONError("UTF-8 BOM is not allowed", "$", 0)
        try:
            text = blob.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise CanonicalJSONError(
                f"invalid UTF-8 at byte {exc.start}", "$", exc.start
            ) from exc
    else:
        raise CanonicalJSONError("expected bytes or str", "$")

    if max_bytes is not None and raw_length > max_bytes:
        raise CanonicalJSONError(
            f"document is {raw_length} bytes, limit is {max_bytes}", "$", 0
        )

    parser = _Parser(text, max_depth=max_depth, require_ascii_keys=require_ascii_keys)
    return parser.parse()


def _dump(value: Any, out: list[str], path: str, depth: int, max_depth: int) -> None:
    if value is None:
        out.append("null")
        return
    if value is True:
        out.append("true")
        return
    if value is False:
        out.append("false")
        return
    if isinstance(value, int):
        out.append(str(value))
        return
    if isinstance(value, float):
        raise CanonicalJSONError(
            "floating point numbers are not allowed in signed documents", path
        )
    if isinstance(value, str):
        out.append(_escape_string(value, path))
        return
    if isinstance(value, (list, tuple)):
        if depth > max_depth:
            raise CanonicalJSONError(f"nesting depth exceeds {max_depth}", path)
        out.append("[")
        for index, item in enumerate(value):
            if index:
                out.append(",")
            _dump(item, out, f"{path}[{index}]", depth + 1, max_depth)
        out.append("]")
        return
    if isinstance(value, Mapping):
        if depth > max_depth:
            raise CanonicalJSONError(f"nesting depth exceeds {max_depth}", path)
        keys: list[str] = []
        for key in value.keys():
            if not isinstance(key, str):
                raise CanonicalJSONError("object keys must be strings", path)
            if not KEY_RE.match(key):
                raise CanonicalJSONError(
                    f"object key {key!r} is not ASCII [A-Za-z0-9_.-]+",
                    _format_path(path, key),
                )
            keys.append(key)
        keys.sort(key=lambda item: item.encode("ascii"))
        out.append("{")
        for index, key in enumerate(keys):
            if index:
                out.append(",")
            out.append(_escape_string(key, _format_path(path, key)))
            out.append(":")
            _dump(value[key], out, _format_path(path, key), depth + 1, max_depth)
        out.append("}")
        return
    raise CanonicalJSONError(
        f"unsupported JSON value type {type(value).__name__}", path
    )


def dumps(value: Any, *, max_depth: int = MAX_DEPTH) -> str:
    """Serialize ``value`` canonically and return a ``str``."""

    out: list[str] = []
    _dump(value, out, "$", 1, max_depth)
    return "".join(out)


def dumpb(value: Any, *, max_depth: int = MAX_DEPTH) -> bytes:
    """Serialize ``value`` canonically and return UTF-8 bytes."""

    return dumps(value, max_depth=max_depth).encode("utf-8")


def strip_signatures(document: Mapping[str, Any]) -> dict[str, Any]:
    """Return a shallow copy without top-level signature members."""

    if not isinstance(document, Mapping):
        raise CanonicalJSONError("signed document must be an object", "$")
    return {
        key: value
        for key, value in document.items()
        if key not in SIGNATURE_MEMBERS
    }


def payload_bytes(document: Mapping[str, Any]) -> bytes:
    """Canonical signed payload (no domain prefix, no signature members)."""

    return dumpb(strip_signatures(document))


def digest_bytes(document: Mapping[str, Any]) -> bytes:
    """SHA-256 over the canonical signed payload."""

    return hashlib.sha256(payload_bytes(document)).digest()


def digest_hex(document: Mapping[str, Any]) -> str:
    return digest_bytes(document).hex()


def domain_prefix(domain: str) -> bytes:
    try:
        return DOMAIN_PREFIXES[domain]
    except KeyError as exc:
        raise CanonicalJSONError(f"unknown signature domain {domain!r}", "$") from exc


def signature_input_bytes(document: Mapping[str, Any], domain: str) -> bytes:
    """Domain-separated bytes signed for an index/revocation/key document."""

    return domain_prefix(domain) + payload_bytes(document)


def artifact_signature_input_bytes(digest: bytes | bytearray | memoryview) -> bytes:
    """Domain-separated bytes signed for an artifact SHA-256."""

    raw = bytes(digest)
    if len(raw) != 32:
        raise CanonicalJSONError("artifact digest must be exactly 32 bytes", "$")
    return domain_prefix(DOMAIN_ARTIFACT) + raw


def canonical_key(value: Any) -> str:
    """Stable representation used for duplicate ``(id, params)`` checks."""

    return dumps(value)


__all__ = [
    "CanonicalJSONError",
    "DOMAIN_ARTIFACT",
    "DOMAIN_INDEX",
    "DOMAIN_KEY_ROTATION",
    "DOMAIN_PREFIXES",
    "DOMAIN_REVOCATIONS",
    "MAX_DEPTH",
    "MAX_DOCUMENT_BYTES",
    "artifact_signature_input_bytes",
    "canonical_key",
    "check_codepoint",
    "check_string",
    "digest_bytes",
    "digest_hex",
    "domain_prefix",
    "dumpb",
    "dumps",
    "loads",
    "payload_bytes",
    "signature_input_bytes",
    "strip_signatures",
]
