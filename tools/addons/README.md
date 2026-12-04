# Add-on catalog tooling

Validation, canonicalization and signature tooling for the Secure Software
Center catalog described in:

- [`docs/addons/catalog-schema.md`](../../docs/addons/catalog-schema.md)
- [`docs/addons/implementation-plan.md`](../../docs/addons/implementation-plan.md)
- [`docs/addons/secure-software-center.md`](../../docs/addons/secure-software-center.md)

This directory is **review/test tooling**, not a production signer.

> ## Security warning
>
> **Production catalog signing is an offline operation performed with a key
> that is never stored in this repository, in CI, or on a build runner.**
> Private signing keys **must not be committed** and must not be provided to an
> automated build. Do not wire `catalog_sign.py` into production CI with a real
> signing key. The key in `catalog_fixture.py` is a public test seed and is
> only suitable for tests. A production key compromise is an incident, not a
> build failure to work around.

## Files

| File | Purpose |
|---|---|
| `catalog_canonical.py` | Restricted canonical JSON profile, strict parser, domain prefixes and digests |
| `catalog_validate.py` | Schema validator, Ed25519 verifier, anti-rollback checks and CLI |
| `catalog_sign.py` | Test/development CLI for key generation, canonicalization, signing and verification |
| `catalog_fixture.py` | Deterministic valid index/feed and invalid variants used by tests |

The validator covers both the signed index and the signed revocation feed. It
reports every error it can with a JSON path rather than stopping at the first
failure.

## Requirements

- Python 3.11+ (the repository currently uses Python 3.14 in this environment).
- [`cryptography`](https://cryptography.io/) for Ed25519. The validator can do
  structural-only validation without it, but real signature verification
  requires the package.
- No network access is used by the tools or tests.

## Quick start

From the repository root:

```sh
# Structural validation while drafting a catalog (no keys needed).
python3 tools/addons/catalog_validate.py index catalog/3006/stable/index.json \
  --channel stable --skip-signature --json

# Full validation with a trust store. The sidecar is auto-loaded from
# index.json.sig when present.
python3 tools/addons/catalog_validate.py index catalog/3006/stable/index.json \
  --channel stable --trusted-keys keys.json

# Revocation feed (1 MiB limit). Pass --catalog-index to cross-check the
# publisher and fixed_in against a catalog index.
python3 tools/addons/catalog_validate.py revocations \
  catalog/3006/stable/revocations.json --channel stable \
  --trusted-keys keys.json --catalog-index catalog/3006/stable/index.json

# Verify an artifact signature over the raw 32-byte SHA-256.
python3 tools/addons/catalog_validate.py verify-artifact \
  --file transmission-4.0.6.tar.gz --signature-file transmission-4.0.6.sig \
  --key-id merlin-3006-release-2026 --trusted-keys keys.json
```

Exit codes are `0` (valid), `1` (validation/signature failure) and `2` (I/O or
usage error). `--json` emits:

```json
{"valid": false, "kind": "index", "errors": [{"code": "...", "path": "$...", "message": "..."}]}
```

## Trusted keys

`--trusted-keys` accepts JSON in either form:

```json
{
  "merlin-3006-release-2026": "<base64 raw 32-byte Ed25519 public key>"
}
```

```json
{
  "keys": [
    {
      "key_id": "merlin-3006-release-2026",
      "public_key": "<base64 raw 32-byte Ed25519 public key>",
      "roles": ["index", "artifact", "revocations"],
      "not_before": "2026-01-01T00:00:00Z",
      "not_after": "2028-01-01T00:00:00Z",
      "status": "active"
    }
  ]
}
```

- Keys are raw 32-byte Ed25519 public keys, standard base64 with padding.
- `roles` are `index`, `artifact`, `revocations` and `root`. If omitted, the
  test-friendly default is all roles; production trust stores should always
  list roles explicitly.
- `status` must be `active`; `retired`, `revoked` or any other value fails
  verification.
- `--trusted-key ID=BASE64` and `--trusted-key ID=@public-key-file` are also
  accepted.

The device trust anchors are compiled into the firmware image, not loaded from
the catalog. This tool does not perform key-rotation record processing.

## Signatures and canonical bytes

Schema 1 uses a restricted canonical JSON profile, not RFC 8785 JCS:

- UTF-8 without BOM; NUL, lone surrogates and non-characters are rejected.
- Object keys are ASCII `^[A-Za-z0-9_.-]+$` and sort by byte value.
- Arrays preserve order; there is no insignificant whitespace.
- Only `"`, `\` and code points below `0x20` are escaped, using lowercase
  `\u00xx`; `/` is not escaped.
- Integers only. Floats, fractions, exponents, leading zeroes and `-0` reject
  the document.
- Duplicate object keys reject the document before canonicalization.

Domain-separated inputs:

| Document | Signed bytes |
|---|---|
| Index | `ASUSWRT-MERLIN-ADDONS/INDEX/V1\n` + canonical envelope without `signature`/`signatures` |
| Artifact | `ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n` + raw 32-byte SHA-256 |
| Revocations | `ASUSWRT-MERLIN-ADDONS/REVOCATIONS/V1\n` + canonical feed without `signature`/`signatures` |
| Key rotation | `ASUSWRT-MERLIN-ADDONS/KEY-ROTATION/V1\n` + canonical record (not implemented here) |

Inline `signature` is mandatory and uses the envelope `key_id`. Optional
`signatures` entries (`key_id`, `alg: "Ed25519"`, `value`) permit dual-signing
during rotation; at most four are allowed. At least one signature must verify
with a trusted, active key of the correct role. If the same key appears more
than once with different signature bytes, the document rejects.

An optional detached sidecar (`index.json.sig` or `revocations.json.sig`) is
accepted as raw base64 or as the inline JSON shape. The inline signature is
authoritative: a sidecar that names a key absent inline, or whose bytes disagree
with the inline signature, rejects the document.

Artifact signatures are over the raw SHA-256 digest, never its hex text. They
are mandatory for `verified` and `community` versions and optional only for
`unverified` beta artifacts; a present signature is always verified when a
trust store is supplied.

## Anti-rollback and expiry

The validator compares the document with externally stored state:

```sh
python3 tools/addons/catalog_validate.py index index.json \
  --stored-serial 1042 --stored-sha256 <canonical-digest> \
  --stored-generated 2026-12-04T10:00:00Z \
  --trusted-keys keys.json
```

- `serial < stored` fails with `E_ROLLBACK`.
- `serial == stored` is accepted only when the canonical signed-payload digest
  is identical; otherwise it fails with `E_EQUIVOCATION`.
- A higher serial whose `generated` moved backwards fails with
  `E_GENERATED_ROLLBACK`.
- `expires` is strict. Expired documents fail with `E_EXPIRED`; the manager may
  still display cached data with a stale badge.
- `min_manager` is checked when `--manager-version` is supplied.

The canonical digest covers the signed payload (the envelope without
`signature`/`signatures`) and is printed by:

```sh
python3 tools/addons/catalog_sign.py digest --in index.json
```

## Signing test indexes

```sh
# Generate a disposable test key. This is not a production key ceremony.
python3 tools/addons/catalog_sign.py keygen \
  --out /tmp/addons-test.pem --public-out /tmp/addons-test.pub

# Canonicalize the exact bytes that will be signed.
python3 tools/addons/catalog_sign.py canonicalize --in index.json \
  --domain index --out /tmp/index.signed-bytes

# Sign an index and write an optional detached sidecar.
python3 tools/addons/catalog_sign.py sign-index \
  --in index.json --out signed.json \
  --key /tmp/addons-test.pem --key-id test-release-2026 \
  --sidecar signed.json.sig

# Verify with the public key.
python3 tools/addons/catalog_sign.py verify-index \
  --in signed.json --public-key /tmp/addons-test.pub \
  --key-id test-release-2026 --sig signed.json.sig

# Artifact signature over a raw digest.
python3 tools/addons/catalog_sign.py sign-artifact \
  --sha256 2222... --key /tmp/addons-test.pem --out artifact.sig
```

`sign-index` and `sign-revocations` remove any existing top-level signature
members, set `key_id`, canonicalize, sign and write canonical JSON. They do not
preserve previous dual signatures; add those explicitly for rotation tests.

## Fixtures

`catalog_fixture.py` builds the complete stable index from
`catalog-schema.md` §18 with real deterministic Ed25519 signatures. It also
provides invalid variants used by the test suite:

- bad signature
- expired document
- serial rollback
- unstable/community trust in stable
- public-zone DNS
- duplicate JSON keys
- uppercase/bad hash
- oversized display fields
- permission/DNS and firewall mismatches
- dependency-closure shape errors
- URL/path traversal
- locale and plain-text violations

The fixture's private key is `TEST_SEED = bytes(range(32))`. It is public by
design and must never be used for a real catalog.

## Tests

No network, router or special test framework is required:

```sh
python3 -m unittest discover -s tests/addons/catalog -v
```

Individual files also run directly, for example:

```sh
python3 tests/addons/catalog/test_index.py
```

The suite covers canonicalization vectors, duplicate-key rejection, valid
index/feed fixtures, signature and sidecar verification, artifact raw-digest
signatures, domain separation, serial/expiry, stable trust, permission/DNS and
firewall cross-fields, dependency closure shapes, URL/path traversal, regex
bounds, locales and CLI smoke tests.

## Gaps / explicitly out of scope

- There is no production key ceremony, HSM/KMS integration, or signed
  key-rotation record processing.
- The tools do not fetch artifacts, verify a downloaded file's SHA-256, inspect
  PNG/IHDR bytes, or parse/extract tar/ipk payloads. They verify metadata and
  signatures over a supplied digest only.
- Bundle-manifest checks for executable hooks/service paths require the actual
  bundle and are not performed here.
- Firmware-reserved ports, DHCP/static-host name collisions and LAN subnet
  membership need router state. `reserved_dns_names`/`router_lan_ips` are
  optional API inputs; the CLI does not populate them.
- Markdown rejection is intentionally targeted (`](`, `![`, HTML entities,
  `<`/`>`) rather than a full Markdown parser.
- `source` and `support` URLs allow any HTTPS host; artifact/icon/mirror URLs
  use an allowlist that can be extended with `--allow-host`.
- Sidecar parsing accepts raw base64 and a small JSON shape. It does not
  implement a general detached-signature container.

## Catalog review checklist

Before signing, at minimum:

1. `catalog_validate.py index ... --channel <stable|beta> --trusted-keys ...`
   and the revocation feed validate with no errors.
2. Every version's artifact SHA-256 and signature were produced by the
   reviewed build.
3. Stable contains only `verified` add-ons; `community`/`unverified` are beta
   only.
4. Permissions, firewall, DNS and dependency closures match the reviewed
   bundle, not just the advisory `addon.json`.
5. The serial is higher than the stored serial and `generated` did not move
   backwards.
6. Production signing happens offline; the test key and this CLI are not part
   of that ceremony.
