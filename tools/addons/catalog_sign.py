#!/usr/bin/env python3
"""Test/development signing helper for the add-on catalog.

WARNING
=======
This tool exists to exercise the catalog schema, canonicalization and Ed25519
verification in tests and code review.  **Production catalog signing is an
offline operation performed with a key that is never stored in this repository,
in CI, or on a build runner.**  Do not wire this tool into production CI with a
real signing key.  Never commit a private key.  The test fixture key in
``catalog_fixture.py`` is public and is not suitable for anything except tests.

Commands:
  keygen            generate an Ed25519 test key
  canonicalize      print/write the exact bytes that are signed
  sign-index        sign a catalog index
  sign-revocations  sign a revocation feed
  sign-artifact     sign a raw 32-byte SHA-256
  verify-index      verify inline and detached index signatures
  verify-revocations verify a revocation feed signature
  verify-artifact   verify an artifact signature
  digest            print the canonical anti-rollback digest
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import os
import sys
from pathlib import Path
from typing import Any, Mapping, Sequence

try:  # support both imports and direct script execution
    from . import catalog_canonical as canonical
    from . import catalog_validate as validate
except ImportError:  # pragma: no cover
    import catalog_canonical as canonical  # type: ignore[no-redef]
    import catalog_validate as validate  # type: ignore[no-redef]

from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import (
    Ed25519PrivateKey,
    Ed25519PublicKey,
)

WARNING = (
    "TEST/DEVELOPMENT TOOL ONLY. Production catalog signing is offline and "
    "uses a key that must never be committed or placed in CI. Do not wire "
    "this tool into production CI with a real signing key."
)


# ---------------------------------------------------------------------------
# Key handling
# ---------------------------------------------------------------------------


def generate_private_key() -> Ed25519PrivateKey:
    return Ed25519PrivateKey.generate()


def load_private_key(path: str | os.PathLike[str]) -> Ed25519PrivateKey:
    data = Path(path).read_bytes()
    if len(data) == 32:
        return Ed25519PrivateKey.from_private_bytes(data)
    try:
        key = serialization.load_pem_private_key(data, password=None)
    except (ValueError, TypeError) as exc:
        raise SystemExit(f"cannot load private key {path}: {exc}")
    if not isinstance(key, Ed25519PrivateKey):
        raise SystemExit(f"private key {path} is not Ed25519")
    return key


def public_key_bytes(key: Ed25519PrivateKey) -> bytes:
    return key.public_key().public_bytes(
        encoding=serialization.Encoding.Raw,
        format=serialization.PublicFormat.Raw,
    )


def write_private_key(path: str | os.PathLike[str], key: Ed25519PrivateKey) -> None:
    data = key.private_bytes(
        encoding=serialization.Encoding.PEM,
        format=serialization.PrivateFormat.PKCS8,
        encryption_algorithm=serialization.NoEncryption(),
    )
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    fd = os.open(destination, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    try:
        os.write(fd, data)
    finally:
        os.close(fd)
    os.chmod(destination, 0o600)


def write_public_key(path: str | os.PathLike[str], key: Ed25519PrivateKey) -> None:
    data = base64.b64encode(public_key_bytes(key)) + b"\n"
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(data)
    os.chmod(destination, 0o644)


def load_public_key_b64(value: str) -> bytes:
    raw = value.strip()
    if not raw:
        raise SystemExit("empty public key")
    try:
        return validate._decode_public_key(raw)
    except ValueError as exc:
        raise SystemExit(f"invalid public key: {exc}")


def load_public_key_file(path: str | os.PathLike[str]) -> bytes:
    data = Path(path).read_bytes()
    if len(data) == 32:
        return data
    try:
        return load_public_key_b64(data.decode("ascii"))
    except UnicodeDecodeError:
        pass
    try:
        key = serialization.load_pem_public_key(data)
    except (ValueError, TypeError) as exc:
        raise SystemExit(f"cannot load public key {path}: {exc}")
    if not isinstance(key, Ed25519PublicKey):
        raise SystemExit(f"public key {path} is not Ed25519")
    return key.public_bytes(
        encoding=serialization.Encoding.Raw,
        format=serialization.PublicFormat.Raw,
    )


# ---------------------------------------------------------------------------
# Signing helpers
# ---------------------------------------------------------------------------


def canonical_payload(document: Mapping[str, Any], domain: str) -> bytes:
    return canonical.signature_input_bytes(document, domain)


def signed_document(
    document: Mapping[str, Any],
    *,
    key: Ed25519PrivateKey,
    key_id: str,
    domain: str,
) -> tuple[dict[str, Any], str]:
    if not validate.KEY_ID_RE.fullmatch(key_id):
        raise SystemExit(f"invalid key_id {key_id!r}")
    payload = canonical.strip_signatures(document)
    payload["key_id"] = key_id
    message = canonical.signature_input_bytes(payload, domain)
    signature = base64.b64encode(key.sign(message)).decode("ascii")
    signed = dict(payload)
    signed["signature"] = signature
    return signed, signature


def artifact_signature(
    digest: bytes, key: Ed25519PrivateKey
) -> str:
    return base64.b64encode(
        key.sign(canonical.artifact_signature_input_bytes(digest))
    ).decode("ascii")


def read_document(path: str | os.PathLike[str]) -> Any:
    blob = Path(path).read_bytes()
    return canonical.loads(blob, max_bytes=validate.MAX_INDEX_BYTES)


def write_document(path: str | os.PathLike[str], document: Mapping[str, Any]) -> None:
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_bytes(canonical.dumpb(document) + b"\n")
    os.chmod(destination, 0o644)


def write_signature(path: str | os.PathLike[str], signature: str) -> None:
    destination = Path(path)
    destination.parent.mkdir(parents=True, exist_ok=True)
    destination.write_text(signature + "\n", encoding="ascii")
    os.chmod(destination, 0o644)


# ---------------------------------------------------------------------------
# Verification helpers
# ---------------------------------------------------------------------------


def _trust_store(args: argparse.Namespace) -> dict[str, Any]:
    store: dict[str, Any] = {}
    if getattr(args, "trusted_keys", None):
        try:
            payload = json.loads(Path(args.trusted_keys).read_text("utf-8"))
        except (OSError, ValueError) as exc:
            raise SystemExit(f"cannot read trusted keys: {exc}")
        try:
            normalized = validate.normalize_trusted_keys(payload)
        except ValueError as exc:
            raise SystemExit(f"invalid trusted keys: {exc}")
        assert normalized is not None
        store.update(normalized)
    if getattr(args, "public_key", None):
        key_id = getattr(args, "key_id", None)
        if not key_id:
            raise SystemExit("--public-key requires --key-id")
        store[key_id] = load_public_key_file(args.public_key)
    return store


def _emit(errors: Sequence[validate.ValidationError], as_json: bool, kind: str) -> int:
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
    return 0 if not errors else 1


def _digest_from_args(args: argparse.Namespace) -> bytes:
    if args.sha256 is not None:
        if not validate.SHA256_RE.fullmatch(args.sha256):
            raise SystemExit("--sha256 must be lowercase 64-hex")
        try:
            return bytes.fromhex(args.sha256)
        except ValueError as exc:
            raise SystemExit(f"invalid --sha256: {exc}")
    assert args.file is not None
    return hashlib.sha256(Path(args.file).read_bytes()).digest()


def _parse_now(value: str | None) -> Any:
    if value is None:
        return None
    try:
        return validate.parse_rfc3339(value)
    except ValueError as exc:
        raise SystemExit(f"invalid --now: {exc}")


# ---------------------------------------------------------------------------
# Commands
# ---------------------------------------------------------------------------


def command_keygen(args: argparse.Namespace) -> int:
    if Path(args.out).exists() and not args.force:
        print(
            f"refusing to overwrite {args.out} without --force",
            file=sys.stderr,
        )
        return 2
    key = generate_private_key()
    write_private_key(args.out, key)
    if args.public_out:
        write_public_key(args.public_out, key)
    print(WARNING, file=sys.stderr)
    print(f"private key written to {args.out} (mode 0600)", file=sys.stderr)
    if args.public_out:
        print(f"public key written to {args.public_out}", file=sys.stderr)
    return 0


def command_canonicalize(args: argparse.Namespace) -> int:
    if args.domain == "artifact":
        if args.sha256 is None:
            raise SystemExit("artifact canonicalization requires --sha256")
        if not validate.SHA256_RE.fullmatch(args.sha256):
            raise SystemExit("--sha256 must be lowercase 64-hex")
        try:
            digest = bytes.fromhex(args.sha256)
        except ValueError as exc:
            raise SystemExit(f"invalid --sha256: {exc}")
        output = canonical.artifact_signature_input_bytes(digest)
    else:
        if not args.input:
            raise SystemExit("--in is required unless --domain artifact is used")
        document = read_document(args.input)
        if args.domain == "raw":
            output = canonical.dumpb(document)
        else:
            domain = (
                canonical.DOMAIN_REVOCATIONS
                if args.domain == "revocations"
                else canonical.DOMAIN_INDEX
            )
            output = canonical.signature_input_bytes(document, domain)
    if args.out:
        Path(args.out).write_bytes(output)
    else:
        sys.stdout.buffer.write(output)
        if not output.endswith(b"\n"):
            sys.stdout.buffer.write(b"\n")
    return 0


def _sign_document(args: argparse.Namespace, domain: str) -> int:
    document = read_document(args.input)
    if not isinstance(document, Mapping):
        raise SystemExit("input document must be a JSON object")
    key = load_private_key(args.key)
    signed, signature = signed_document(
        document, key=key, key_id=args.key_id, domain=domain
    )
    write_document(args.out, signed)
    if args.sidecar:
        write_signature(args.sidecar, signature)
    print(WARNING, file=sys.stderr)
    print(f"signed {args.input} -> {args.out}", file=sys.stderr)
    return 0


def command_sign_index(args: argparse.Namespace) -> int:
    return _sign_document(args, canonical.DOMAIN_INDEX)


def command_sign_revocations(args: argparse.Namespace) -> int:
    return _sign_document(args, canonical.DOMAIN_REVOCATIONS)


def command_sign_artifact(args: argparse.Namespace) -> int:
    digest = _digest_from_args(args)
    key = load_private_key(args.key)
    signature = artifact_signature(digest, key)
    if args.out:
        write_signature(args.out, signature)
    else:
        print(signature)
    print(WARNING, file=sys.stderr)
    return 0


def _verify_document(args: argparse.Namespace, domain: str, role: str, kind: str) -> int:
    document = read_document(args.input)
    sidecar = None
    if args.sig:
        sidecar = Path(args.sig).read_bytes()
    else:
        sibling = Path(args.input + ".sig")
        if sibling.exists():
            sidecar = sibling.read_bytes()
    trust = _trust_store(args)
    if not trust:
        raise SystemExit("supply --public-key/--key-id or --trusted-keys")
    errors = validate.verify_document_signatures(
        document,
        domain=domain,
        role=role,
        trusted_keys=trust,
        sidecar=sidecar,
        now=_parse_now(args.now),
    )
    return _emit(errors, args.json, kind)


def command_verify_index(args: argparse.Namespace) -> int:
    return _verify_document(
        args, canonical.DOMAIN_INDEX, "index", "index-signature"
    )


def command_verify_revocations(args: argparse.Namespace) -> int:
    return _verify_document(
        args,
        canonical.DOMAIN_REVOCATIONS,
        "revocations",
        "revocations-signature",
    )


def command_verify_artifact(args: argparse.Namespace) -> int:
    digest = _digest_from_args(args)
    signature = args.signature
    if signature is None:
        signature = Path(args.signature_file).read_text("ascii").strip()
    trust = _trust_store(args)
    if not trust:
        raise SystemExit("supply --public-key/--key-id or --trusted-keys")
    errors = validate.verify_artifact_signature(
        digest,
        signature,
        args.key_id,
        trusted_keys=trust,
        now=_parse_now(args.now),
    )
    return _emit(errors, args.json, "artifact-signature")


def command_digest(args: argparse.Namespace) -> int:
    document = read_document(args.input)
    print(canonical.digest_hex(document))
    return 0


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------


def _add_key_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--key", required=True, help="Ed25519 private key (PEM or 32 raw bytes)")
    parser.add_argument("--key-id", required=True, help="signature key_id")


def _add_verify_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--public-key", default=None, help="public key (base64, raw 32 bytes or PEM)")
    parser.add_argument("--key-id", default=None, help="key_id for --public-key")
    parser.add_argument("--trusted-keys", default=None, help="JSON trusted key store")
    parser.add_argument("--sig", default=None, help="detached signature sidecar")
    parser.add_argument("--now", default=None, help="RFC 3339 UTC verification time")
    parser.add_argument("--json", action="store_true", help="machine-readable result")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="catalog_sign.py",
        description=(
            "Generate test Ed25519 keys, canonicalize, sign and verify catalog "
            "indexes/revocations/artifacts. " + WARNING
        ),
        epilog=(
            "SECURITY: production signing is offline and separate from CI. "
            "Never commit private keys and never provide a real signing key to "
            "this test tool or to an automated build. " + WARNING
        ),
    )
    subparsers = parser.add_subparsers(dest="command", required=True)

    keygen = subparsers.add_parser(
        "keygen", help="generate an Ed25519 test key (never use in production)"
    )
    keygen.add_argument("--out", required=True, help="private key output (PEM, mode 0600)")
    keygen.add_argument("--public-out", default=None, help="public key output (base64)")
    keygen.add_argument("--force", action="store_true", help="overwrite existing private key")
    keygen.set_defaults(func=command_keygen)

    canonicalize = subparsers.add_parser(
        "canonicalize", help="write the exact domain-separated signed bytes"
    )
    canonicalize.add_argument("--in", dest="input", default=None)
    canonicalize.add_argument("--out", default=None)
    canonicalize.add_argument(
        "--domain",
        default="index",
        choices=("index", "revocations", "artifact", "raw"),
    )
    canonicalize.add_argument("--sha256", default=None, help="artifact digest for --domain artifact")
    canonicalize.set_defaults(func=command_canonicalize)

    sign_index = subparsers.add_parser("sign-index", help="sign a catalog index")
    sign_index.add_argument("--in", dest="input", required=True)
    sign_index.add_argument("--out", required=True)
    sign_index.add_argument("--sidecar", default=None, help="write base64 detached signature")
    _add_key_arguments(sign_index)
    sign_index.set_defaults(func=command_sign_index)

    sign_revocations = subparsers.add_parser(
        "sign-revocations", help="sign a revocation feed"
    )
    sign_revocations.add_argument("--in", dest="input", required=True)
    sign_revocations.add_argument("--out", required=True)
    sign_revocations.add_argument("--sidecar", default=None)
    _add_key_arguments(sign_revocations)
    sign_revocations.set_defaults(func=command_sign_revocations)

    sign_artifact = subparsers.add_parser(
        "sign-artifact", help="sign a raw 32-byte SHA-256"
    )
    source = sign_artifact.add_mutually_exclusive_group(required=True)
    source.add_argument("--sha256", help="lowercase 64-hex digest")
    source.add_argument("--file", help="hash this file")
    sign_artifact.add_argument("--out", default=None)
    sign_artifact.add_argument("--key", required=True, help="Ed25519 private key (PEM or 32 raw bytes)")
    sign_artifact.set_defaults(func=command_sign_artifact)

    verify_index = subparsers.add_parser(
        "verify-index", help="verify inline and detached index signatures"
    )
    verify_index.add_argument("--in", dest="input", required=True)
    _add_verify_arguments(verify_index)
    verify_index.set_defaults(func=command_verify_index)

    verify_revocations = subparsers.add_parser(
        "verify-revocations", help="verify a revocation feed signature"
    )
    verify_revocations.add_argument("--in", dest="input", required=True)
    _add_verify_arguments(verify_revocations)
    verify_revocations.set_defaults(func=command_verify_revocations)

    verify_artifact = subparsers.add_parser(
        "verify-artifact", help="verify a raw SHA-256 artifact signature"
    )
    source = verify_artifact.add_mutually_exclusive_group(required=True)
    source.add_argument("--sha256", help="lowercase 64-hex digest")
    source.add_argument("--file", help="hash this file")
    signature = verify_artifact.add_mutually_exclusive_group(required=True)
    signature.add_argument("--signature", help="base64 signature")
    signature.add_argument("--signature-file", help="file with base64 signature")
    verify_artifact.add_argument("--public-key", default=None)
    verify_artifact.add_argument("--key-id", default=None)
    verify_artifact.add_argument("--trusted-keys", default=None)
    verify_artifact.add_argument("--now", default=None)
    verify_artifact.add_argument("--json", action="store_true")
    verify_artifact.set_defaults(func=command_verify_artifact)

    digest = subparsers.add_parser(
        "digest", help="print the canonical anti-rollback digest"
    )
    digest.add_argument("--in", dest="input", required=True)
    digest.set_defaults(func=command_digest)
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return args.func(args)
    except canonical.CanonicalJSONError as exc:
        print(f"invalid JSON: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"I/O error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
