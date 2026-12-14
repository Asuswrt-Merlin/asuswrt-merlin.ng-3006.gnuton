# Add-on Catalog Schema

| | |
|---|---|
| **Status** | Draft / proposed — not final, not implemented |
| **Firmware line** | 3006 primary; 3004 is a separate catalog channel and key domain |
| **Schema version** | `1` (draft; may change before first stable release) |
| **Owner** | TBD |
| **Last updated** | 2026-12-04 |
| **Parent design** | [Secure Software Center](secure-software-center.md) |

This document specifies the signed catalog index consumed by
`addon-managerd`: JSON shape, signed bytes, compatibility, typed permissions,
and validation. The schema is **not final**; **OPEN** items are unresolved.
For the wire format, this document wins over the parent design.

## 1. Scope and conformance

The catalog is data and is never executed. Only signed bundle hooks and
reviewed Entware package scripts can run code, and only after index, hash,
compatibility, and consent checks pass.

**MUST**/**MUST NOT**/**SHOULD**/**MAY** follow RFC 2119. A validator that cannot
prove a rule is satisfied rejects the document; it does not repair it. Out of
scope: on-disk state, the HTTP API, the Entware bootstrap archive, and the
catalog review workflow.

## 2. Design rules

1. **The signed index is authoritative.** Versions, URLs, hashes, permissions,
   and integration blocks come only from the index. A bundle `addon.json` is
   advisory and is cross-checked; the index wins or the install fails. No
   metadata is merged from HTTP redirects, opkg feeds, or the browser.
2. **Artifacts are hash-pinned.** Every artifact and dependency carries a
   SHA-256. A URL is only a locator; redirects and mirrors cannot change bytes.
3. **No active content in metadata.** Names, summaries, descriptions,
   changelogs, labels, and support text are plain text. HTML, SVG, Markdown,
   scripts, event handlers, and data URIs are forbidden. The UI escapes all
   catalog strings.
4. **Strict validation.** Unknown fields, duplicate keys, duplicate add-ons or
   versions, invalid UTF-8, and out-of-range values reject the whole index.
   There is no partial catalog and no forward-compatible guessing.
5. **English fallback is mandatory.** Canonical English `name`, `summary`,
   `description`, and per-version `changelog` are required. Locales are
   field-by-field overrides; missing translations fall back to English.
6. **Typed integration only.** Services, ports, firewall, DNS, storage, USB,
   and root access are typed objects with enums and bounded integers. No field
   accepts a shell fragment, an `iptables` argument string, or a `dnsmasq`
   directive.
7. **Line and channel are isolated.** A 3006 manager rejects a validly signed
   3004 index; stable and beta serials are independent.
8. **Fail closed.** Signature, expiry, serial, hash, compatibility, or consent
   failure blocks the operation; the previous good index and installed add-ons
   are preserved.

## 3. Trust model and signed bytes

### 3.1 Keys and algorithms

- Schema 1 is **Ed25519 only**. Signatures are standard base64 with padding,
  max 128 chars. Public keys are raw 32-byte Ed25519 keys, base64 encoded.
- The device trusts one or more **root** keys shipped read-only in the
  firmware image. The source path must be
  `release/src/router/rom/rom/addons/trusted-keys/` or an explicit install
  rule in the component/ROM Makefile. The ROM build archives `rom/` under
  `$(INSTALLDIR)/rom/`, so `rom/rom/addons/` lands at `/rom/addons/`;
  `rom/addons/` would land at `/addons/`, not the read-only `/rom/addons/`
  path. Root keys change only through a firmware update, never through a
  network document.
- Root keys sign key-rotation records. Release keys sign indexes, artifacts,
  and revocation feeds, and must have the role required by the document.
- Verification is in-process with libcrypto. The manager MUST NOT call
  `openssl`, and MUST NOT trust a browser- or CDN-verified signature.
- `key_id` is a stable ASCII identifier such as `merlin-3006-release-2026`, not
  a fingerprint. The UI may display the SHA-256 of the raw public key.

### 3.2 Canonical JSON profile

Schema 1 uses a restricted profile, not full RFC 8785 JCS:

1. UTF-8 without BOM; lone surrogates and non-characters rejected.
2. Signed object keys are ASCII `^[A-Za-z0-9_.-]+$`; sorting by byte value is
   deterministic. Schema keys are lowercase; locale keys may contain a region
   or script tag such as `de-AT` or `zh-Hans`.
3. Object keys sort by ascending byte value; arrays preserve order.
4. No insignificant whitespace: `,` and `:` only.
5. Strings are UTF-8; only `"`, `\`, and code points below `0x20` are escaped
   (`\u00xx`, lowercase). `/` is not escaped.
6. Integers only: base 10, no leading zero, `+`, exponent, or fraction. Floats
   anywhere in a signed document are rejected.
7. `true`, `false`, and `null` are the only literals. Duplicate keys are
   rejected before canonicalization.

**OPEN:** whether to adopt RFC 8785 JCS later. Until then this profile is
normative and needs shared test vectors between the signer and C verifier.

### 3.3 Exact signed bytes and domain separation

Each signature covers a versioned ASCII prefix plus a payload; a signature
from one domain MUST NOT verify in another.

| Document | Signature input |
|---|---|
| Index | `ASUSWRT-MERLIN-ADDONS/INDEX/V1\n` + canonical envelope |
| Artifact | `ASUSWRT-MERLIN-ADDONS/ARTIFACT/V1\n` + raw 32-byte SHA-256 |
| Revocations | `ASUSWRT-MERLIN-ADDONS/REVOCATIONS/V1\n` + canonical feed |
| Key rotation | `ASUSWRT-MERLIN-ADDONS/KEY-ROTATION/V1\n` + canonical record |

For the index, the top-level `signature` and `signatures` members are removed
before canonicalization; everything else, including `addons`, is signed. The
revocation feed and key-rotation record remove their top-level `signature` or
`signatures` the same way. Nested signatures, such as artifact signatures
inside a version, are ordinary signed data.

The index `signature` is mandatory. Optional `signatures` permits dual-signing
during rotation:

```json
{"signature":"base64...","signatures":[{"key_id":"merlin-3006-release-2026","alg":"Ed25519","value":"base64..."}]}
```

The verifier accepts the index if at least one signature verifies with a
trusted, active key of the correct role, and logs every signature checked. A
sidecar `index.json.sig` MAY exist for CDNs, but the inline signature is
authoritative; if both exist and disagree, reject. Artifact signatures are
mandatory for every official curated artifact (`trust.level: verified`) and
for every `community` version, both bundle and ipk. They are optional only for
`unverified` beta artifacts. When `signature` is
present `key_id` is required and must have
the `artifact` role; an invalid signature or wrong key rejects the artifact
even if its SHA-256 matches.

### 3.4 Key rotation record

Rotation records are signed by a currently trusted root key and stored in
`/jffs/addons/.manager/keys/` only after verification.

```json
{"schema":1,"line":"3006","serial":7,"issued":"2026-12-01T00:00:00Z","not_before":"2026-12-15T00:00:00Z","not_after":"2028-12-15T00:00:00Z",
 "new_keys":[{"key_id":"merlin-3006-release-2027","alg":"Ed25519","public_key":"base64...","roles":["index","artifact","revocations"],"not_before":"2026-12-15T00:00:00Z","not_after":"2028-12-15T00:00:00Z"}],
 "retired_keys":[{"key_id":"merlin-3006-release-2026","reason":"scheduled","effective":"2027-01-15T00:00:00Z"}],
 "signatures":[{"key_id":"merlin-root-2026","alg":"Ed25519","value":"base64..."}]}
```

- A rotation record MUST NOT add a new root key; that requires firmware.
- `serial` is monotonic in its own key-rotation namespace per line. Retired
  keys stop verifying new indexes after `effective`, but installed artifact
  hashes remain valid.
- A compromised key is retired through a root-signed key-rotation record with
  reason `compromise`; new installs signed by it are blocked and installed
  add-ons from that publisher are flagged.
- The rotation serial and stored records live on JFFS. After JFFS state loss,
  an old root-signed rotation record can be replayed; the manager must mark
  key state untrusted and require re-anchor, as with index serials. This is the
  same no-hardware-counter limitation.

## 4. Index envelope

| Field | Type | Req | Rule |
|---|---|---|---|
| `schema` | integer | yes | `1`; unsupported values reject the index. |
| `line` | string | yes | Exactly `"3006"` or `"3004"`; must equal firmware line. |
| `channel` | string | yes | `"stable"` or `"beta"`; must equal requested channel. |
| `serial` | integer | yes | `1..2^63-1`, monotonic per `(line, channel)`. |
| `generated` | string | yes | RFC 3339 UTC `YYYY-MM-DDTHH:MM:SSZ`. |
| `expires` | string | yes | RFC 3339 UTC, after `generated`, at most 90 days later. |
| `min_manager` | string | yes | Semver `MAJOR.MINOR.PATCH`; manager must be at least this. |
| `key_id` | string | yes | `^[A-Za-z0-9._-]{1,64}$`; trusted index key. |
| `signature` | string | yes | Base64 Ed25519 over the domain-separated canonical envelope. |
| `signatures` | array | no | Extra rotation signatures, max 4. |
| `addons` | array | yes | 0–512 add-on objects, unique ids. |

Limits: body ≤ 4 MiB, nesting depth ≤ 16, no trailing data after the JSON
value.

### 4.1 Channel and line semantics

- `(line, channel)` is the serial namespace. `3006/stable`, `3006/beta`,
  `3004/stable`, and `3004/beta` each keep an independent counter.
- A 3006 device requests only `3006`; 3004 requests only `3004`. Cross-line
  indexes are rejected before signature verification to avoid cross-protocol
  confusion, even when validly signed. 3004 has its own release key and
  revocation feed; never reuse a 3006 key.
- Changing the UI channel does not reset either serial. `generated` MUST NOT
  go backwards for the same namespace; a newer serial with an older timestamp
  is rejected as equivocation or clock corruption.

### 4.2 Anti-rollback

For each `(line, channel)` the manager stores `serial`, canonical SHA-256,
`generated`, and `key_id`:

1. `serial >` stored → candidate.
2. `serial ==` stored → accept only if the canonical SHA-256 is identical
   (idempotent refresh); otherwise reject as equivocation.
3. `serial <` stored → reject with `E_INDEX_ROLLBACK`.
4. An older catalog can only be restored by publishing a **new higher** serial
   with the older content. Serial reuse is forbidden.
5. The stored serial advances only after the whole index validates. Key
   rotation does not reset it. A disaster-recovery reset needs a new signed
   namespace or root-signed epoch record; see **OPEN** in §20.
6. A copy MAY be mirrored on the Entware USB volume for convenience, but USB is
   not a trust root. The USB copy is not a security anchor.
7. If JFFS state is lost, the device has no hardware monotonic counter in
   scope. The manager MUST mark anti-rollback state untrusted, require an
   explicit re-anchor, and warn that replay of an older but validly signed
   index/key/revocation record cannot be cryptographically prevented. It MUST
   NOT claim a firmware build-date floor or silently accept an old index.

If the clock is unsynchronized, the manager MAY display cached data but MUST
block new installs and updates. `expires` is strict: an expired index cannot
authorize installs, updates, firewall, or DNS changes; it remains viewable
with a `stale` badge.

### 4.3 Acceptance order

1. Enforce size/JSON limits; parse with duplicate-key rejection.
2. Check `schema`, `line`, `channel`, `min_manager`.
3. Resolve `key_id` to a trusted, active key with the `index` role.
4. Verify the signature over canonical bytes.
5. Validate `generated`/`expires` and the local clock.
6. Validate the serial against the stored namespace record.
7. Validate every add-on/version, limits, and cross-references.
8. Atomically store the index; only then update the serial record.

A failure at steps 1–6 leaves the previous index and serial untouched.

## 5. Add-on object

| Field | Type | Req | Rule |
|---|---|---|---|
| `id` | string | yes | `^[a-z][a-z0-9-]{0,31}(\.[a-z][a-z0-9-]{0,31}){1,2}$`, max 64, no leading/trailing hyphen per label. |
| `publisher` | string | yes | Display name, plain text, 1–64 chars. |
| `name` | string | yes | English display name, 1–64 chars. |
| `summary` | string | yes | English one-liner, 1–160 chars. |
| `description` | string | yes | English plain text, 1–8192 chars, newlines allowed. |
| `category` | string | yes | `media`, `network`, `storage`, `security`, `monitoring`, `utilities`, `development`, `system`. |
| `license` | string | yes | SPDX expression, max 128, e.g. `GPL-2.0-or-later`. |
| `source` | string | yes | HTTPS URL, max 2048; display only, never fetched by the manager. |
| `support` | object | yes | `{"url": HTTPS URL, "email": optional plain string}`. |
| `trust` | object | yes | `{"level":"verified"\|"community"\|"unverified","reviewer":string,"reviewed":"YYYY-MM-DD"}`. `reviewer`/`reviewed` are required for `verified` and `community`, optional for `unverified`. Mapping: `verified` -> Reviewed by Merlin; `community` -> Signed (v1 hidden); `unverified` -> Unverified Entware package. |
| `icon` | object | no | PNG reference; see §11. Missing/invalid → category fallback. |
| `ui` | object | no | External UI descriptor; see §12. |
| `locales` | object | no | Overrides for `name`, `summary`, `description`; see §13. |
| `versions` | array | yes | 1–40 version objects, unique `version` strings. |

- `id` is globally unique. `merlin.` is reserved for the official catalog.
- A `stable` index may contain only `verified` add-ons. `community` and
  `unverified` add-ons are beta-only until a separate signed community channel
  exists. `unverified` never gets a trust badge and never ships in stable.
- `verified` describes the add-on and its catalog admission, not a blanket
  promise for future releases. Every version's exact artifact is separately
  hash-pinned and reviewed; a new version does not become verified merely
  because an earlier one was.
- Root add-ons MUST be `verified` and MUST have an artifact signature.
- A version never inherits compatibility or permissions from another version.

## 6. Version object

| Field | Type | Req | Rule |
|---|---|---|---|
| `version` | string | yes | `^[0-9]+(\.[0-9]+){1,3}([-+~][0-9A-Za-z.+~-]{1,24})?$`, max 40; unique. |
| `released` | string | yes | `YYYY-MM-DD`, not >24 h in the future. |
| `min_fw` | string | yes | Inclusive firmware version; see §7.1. |
| `max_fw` | string | no | Inclusive; `>= min_fw`, same line. |
| `models` | array | yes | 1–64 ASUS `productid` values, uppercase. `["*"]` forbidden in stable. |
| `arch` | array | yes | Exactly 1 value in schema 1, from `aarch64`, `armv7`, `armv7l`, `mips`, `mipsle`. The array is reserved for future multi-arch artifacts. |
| `compat` | object | yes | Kernel/libc/Entware/API fingerprint; see §7.3. |
| `artifact_type` | string | yes | `bundle` or `ipk`. |
| `dependency_mode` | string | yes | `private-bundle` (dependencies embedded in the bundle) or `shared-opkg` (dependencies installed from the signed closure). The phase-0 model decision selects which is allowed; the UI displays the signed value. |
| `url` | string | yes | HTTPS, max 2048, allowlisted host, no userinfo. |
| `sha256` | string | yes | Lowercase 64-hex of the artifact. |
| `size` | integer | yes | 1–536870912 bytes (512 MiB); must match download. |
| `signature` | string | conditional | Base64 artifact signature. Required for every official curated artifact (`trust.level: verified`) and every `community` version, both bundle and ipk. Optional only for `unverified` beta artifacts; if present, must verify. |
| `key_id` | string | conditional | Required with `signature`; must have `artifact` role. |
| `dependencies` | array | no | Direct pinned deps, max 64; see §15. |
| `dependency_lock` | object | conditional | Required when deps exist; signed inline closure. |
| `conflicts` | array | no | Exact package/add-on names, max 32. |
| `provides` | array | no | Exact virtual names, max 32. |
| `permissions` | array | yes | 0–32 typed objects; see §8. |
| `service` | object | conditional | Required for `service.background`; see §6.1. |
| `config_schema` | array | no | 0–64 typed settings; see §6.2. |
| `firewall` | object | no | Typed firewall operations; see §9. |
| `dns` | object | no | Typed DNS operations; see §10. |
| `hooks` | object | no | Signed lifecycle hooks; see §6.3. |
| `backup_paths` | array | no | Logical paths under the manager data root, max 16. |
| `update_policy` | string | yes | `manual`, `security`, or `auto`. |
| `breaking` | boolean | yes | Blocks automatic update. |
| `manual_update` | boolean | yes | Forces user action even under `auto`. |
| `security` | boolean | yes | Marks a security update. |
| `changelog` | string | yes | English plain text, 1–8192 chars. |
| `locales` | object | no | `changelog` overrides; see §13. |

- `max_fw` omitted means no upper bound on this line, not compatibility with a
  future schema or another line.
- `models`/`arch` are intersected with the device; unmatched versions remain
  visible as incompatible.
- `breaking: true` implies `manual_update: true`.
- `security: true` never bypasses consent. A version that adds permissions
  requires fresh consent and is treated as breaking for update automation.

### 6.1 Service

```json
{"type":"supervised","exec":"files/bin/transmission-daemon","args":["-f","-g","{{data}}/config"],"user":"addon","autostart":true,"health":{"type":"tcp","host":"127.0.0.1","port":9091,"timeout_ms":2000},"restart":{"policy":"on-failure","max_retries":3,"backoff_ms":2000}}
```

`type` is `supervised` or `init` (fixed `start/stop/status` verbs on a signed
`S*` script inside the bundle). `exec` is relative to the bundle root, no `..`,
no absolute path, no `/opt/etc/init.d/`, no metacharacters; args are an argv
array, never a shell. Optional `env` is a map of at most 16 uppercase
environment keys to strings; values allow the same placeholders. Allowed
placeholders are `{{data}}`, `{{config}}`, `{{release}}`, `{{port:<name>}}`.
`user` is `addon` or `root`. `addon` means the manager-allocated **per-add-on
numeric UID** in the range 10000–59999, not a shared account; the supervisor
creates/resolves it and chowns the declared data paths. `root` requires the
permission. `type: "init"` always requires the `root` permission and two-person
review because `S*` scripts run as root, even if `user` says `addon`. Curated
bundles MUST NOT install `/opt/etc/init.d/S*`; those scripts are started by
Entware `rc.unslung`/user startup scripts or the ASUS app framework and are
outside manager supervision. Raw packages that declare
`/opt/etc/init.d/S*` in their file list are blocked in v1, but a maintainer
script can still create one; raw mode never claims a hard boundary.
`service.user` and `service.autostart` must equal the `service.background`
permission's `run_as` and `autostart`; a mismatch rejects the index. Health is
`process`, `tcp`, or `http` (localhost, 5 s, no redirects). Restart policy is `always`, `on-failure`, or `never`. Bounds:
`args` ≤64 entries, each ≤1024 bytes; `env` values ≤1024 bytes; `max_retries`
0–10; `backoff_ms` 100–60000; `health.timeout_ms` 100–30000. `exec` must be a
regular executable file listed in the bundle manifest.

### 6.2 Config schema

```json
[{"key":"rpc_port","type":"port","label_i18n":"addons_tx_rpc_port","default":9091,"min":1024,"max":65535,"restart":true},
 {"key":"download_dir","type":"path","label_i18n":"addons_tx_download_dir","default":"downloads","scope":"data","writable":true},
 {"key":"rpc_password","type":"secret","label_i18n":"addons_tx_rpc_password","required":true}]
```

`type` is `bool`, `int`, `port`, `string`, `enum`, `path`, or `secret`.
`key` matches `^[a-z][a-z0-9_]{0,63}$` and is unique per add-on.
`label_i18n` matches `^addons_[a-z0-9_]{1,64}$` and is resolved through
firmware `.dict`; a missing key falls back to a generic field label. Common
fields are `required` (boolean, default `false`) and `restart` (boolean,
default `false`; restart the service after the value changes). `default` is
optional but must match the field type when present.

| `type` | Type-specific fields | Rule |
|---|---|---|
| `bool` | `default` | Boolean. |
| `int` | `default`, `min`, `max` | Integers; `min` ≤ `default` ≤ `max`. |
| `port` | `default`, `min`, `max` | 1–65535; defaults to 1–65535 if omitted. |
| `string` | `default`, `max_len` | `max_len` 1–4096; no control characters or tabs. |
| `enum` | `default`, `values` | 1–64 unique non-empty strings, each ≤64 chars; `default` must be in `values`. |
| `path` | `default`, `scope`, `writable` | Relative, one component under the data root; absolute paths and `..` are rejected. |
| `secret` | `max_len` | Write-only; `max_len` 1–4096; no `default`. |

`default` must match the field type. Secrets are never returned to the browser
(`configured: true|false` only), never written to manager state or audit, and
never logged. The manager stores them in the add-on's config with mode 0600
and ownership matching the service user; an empty submitted value means
"unset", not "clear". Settings are validated by the manager, not the browser.

### 6.3 Hooks

```json
{"pre_install":{"path":"hooks/pre-install.sh","timeout":60},"post_install":{"path":"hooks/post-install.sh","timeout":60},"pre_start":{"path":"hooks/pre-start.sh","timeout":30}}
```

Allowed names: `pre_install`, `post_install`, `pre_start`, `post_stop`,
`pre_remove`, `post_remove`. Paths are relative, executable, regular, not
symlinks, inside the signed bundle. Clean environment, no arguments, timeout
1–120 s, service user. Install hooks may run as root only for verified
root-permission add-ons. Hooks are never accepted from a browser or unsigned
manifest.

## 7. Compatibility

### 7.1 Firmware version format

Real release format: `3006.102.9_1-gnuton1`.

```regex
^(3006|3004)\.([0-9]{1,3})\.([0-9]{1,3})_([0-9]{1,3})-([A-Za-z0-9][A-Za-z0-9._-]{0,31})$
```

`min_fw`/`max_fw` MUST be full versions, not prefixes. The line component must
equal the index `line`. Comparison is numeric on `(line, major, minor, build)`;
the suffix is informational but must be well formed. Both bounds are inclusive.
"Patch-level" means the same `line.major.minor`; a build/suffix change is
patch-level. A major/minor change or ABI mismatch puts installed add-ons into
`Needs review` after firmware upgrade.

### 7.2 Model and architecture

`models` holds ASUS `productid` values from `nvram get productid`, canonical
uppercase (e.g. `GT-BE98`). `["*"]` is beta-only and never valid for root
add-ons. `arch` must match both the firmware build and
`opkg print-architecture`; schema 1 is single-architecture per version.
Mismatch is `E_INCOMPATIBLE`.

### 7.3 ABI fingerprint

```json
{"kernel":{"min":"4.19.0","max":"4.19.999"},"libc":{"family":"glibc","min":"2.27"},"entware_arch":"aarch64-3.10","addon_api":{"min":1,"max":1}}
```

Kernel and libc ranges are inclusive; `libc.family` is `glibc` or `musl`;
`entware_arch` is the exact Entware architecture; `addon_api` is an integer
range that must overlap the manager's. At install the manager stores:

```json
{"firmware":"3006.102.9_1-gnuton1","line":"3006","major_minor":"102.9","productid":"GT-BE98","arch":"aarch64","kernel":"4.19.294","libc":"glibc 2.27","entware_arch":"aarch64-3.10","addon_api":1,"digest":"sha256 of canonical JSON of the preceding fields"}
```

On boot and after firmware upgrade the fingerprint is recomputed. The
compatibility gate compares `line`/`major_minor`, product, arch, kernel, libc,
Entware arch, and addon API. An exact build/suffix change alone is recorded for
diagnostics but is not a mismatch. A major/minor or ABI mismatch sets
`Needs review` and disables auto-start. `min_fw`/`max_fw` are enforced at
install/update time.

## 8. Permissions

Permissions are typed objects, not strings. Common fields plus `params`; the
`id` selects the params schema. Unknown ids or params reject the index.

```json
{"id":"network.open_port","risk":"medium","consent":"install","i18n":"addons_perm_open_lan_port","purpose":"Web UI and RPC","params":{"protocol":"tcp","port":9091,"scope":"lan"}}
```

| Common field | Rule |
|---|---|
| `id` | One of the ids below. `(id, params)` must be unique per version; `service.background`, `storage.write`, `usb`, and `root` are singletons, while network/firewall/DNS ids may repeat with different params. |
| `risk` | `low`, `medium`, `high`, `critical`; cannot be below the floor. |
| `consent` | `none`, `install`, `step_up`, `opt_in`; cannot be weaker than the floor. |
| `i18n` | `^addons_perm_[a-z0-9_]{1,64}$`; resolved through firmware `.dict`; a missing key uses the generic fallback. |
| `purpose` | Optional English plain text, 1–160 chars. |
| `params` | Type-specific, validated strictly. |

| `id` | `params` | Risk floor | Consent floor |
|---|---|---|---|
| `service.background` | `service`, `run_as` (`addon`\|`root`), `autostart` | medium; high if root | install; step_up if root |
| `network.open_port` | `protocol` (`tcp`\|`udp`), `port` 1–65535, `scope` (`lan`\|`wan`) | medium LAN; high WAN | install LAN; step_up WAN |
| `network.outbound` | `host` (DNS name), `port`, `protocol` (`tcp`\|`udp`\|`tls`), `purpose`, `telemetry` (bool) | medium; high if telemetry | install; opt_in if telemetry |
| `firewall.forward` | `protocol`, `wan_port`, `lan_port`, `lan_host`, `family` (`ipv4`\|`ipv6`\|`both`) | high | step_up |
| `dns.record` | `name`, `type` (`A`\|`AAAA`\|`CNAME`), `value`, `ttl` (60–86400) | high | step_up |
| `dns.upstream` | `domain`, `address`, `port`, `protocol` (`udp`\|`tcp`\|`tls`) | high | step_up |
| `storage.write` | `path`, `persistent` (bool), `estimate_bytes` | medium | install |
| `usb` | `min_free_mb`, `filesystems` (`ext4`, `ext3` only) | medium | install |
| `root` | `reason`, `review_id` | critical | step_up |

- A WAN `network.open_port` requires a matching `open_wan_port` firewall rule.
  `firewall.forward`, `dns.record`, and `dns.upstream` likewise require their
  matching typed objects. The permission and rule must agree on protocol,
  ports, family, and `lan_host`; a mismatch rejects the index. A
  `dns.record` permission must match the record's exact name, type, value, and
  TTL; a value or TTL change is a new permission and requires fresh consent.
- Ports below 1024 require `root`, except firmware-reserved ports. Port 0 and
  65536 are invalid.
- `network.outbound` names a destination host and port; no wildcards, CIDR, or
  port ranges. Telemetry is opt-in, off by default, and separable from core
  functionality. This permission is **disclosure only**; the manager does not
  enforce egress filtering. The UI must not imply outbound traffic is blocked
  or restricted.
- `network.open_port` with `scope:"lan"` is also **disclosed**, not an
  enforced bind restriction: the firmware firewall accepts LAN input. Only
  manager-owned WAN/firewall/DNS rules are enforced. The UI must distinguish
  enforced from declared permissions.
- `storage.write` persistent data paths are logical `data/<id>/` under the
  manager root; the root is resolved at runtime (current proposal
  `<mount>/.merlin-addons/`; `/opt/addons` may be a compatibility symlink).
  Small configuration may live under `/jffs/addons/<id>/` with a 256 KiB
  per-add-on quota; bulk data is rejected from JFFS. `estimate_bytes` is 0–2^40
  for USB paths and at most 262144 for JFFS paths.
- `usb` requires an external mount on a POSIX filesystem (`ext4` or `ext3`);
  vfat/exFAT/NTFS are rejected for managed add-ons because they cannot
  preserve ownership, permissions, and symlinks safely. The manager checks
  filesystem and free space but never formats or repartitions.
- `root` is verified-only with two-person review; `review_id` references that
  review and is not a secret.

Effective risk/consent is the maximum of the declared value and the floor,
ordered `none < install < opt_in < step_up`. Consent behaviour: `install` is
listed in the install confirmation, `step_up` requires admin re-auth, `opt_in`
is a separate unchecked box (telemetry), `none` is informational. On update,
any new permission, higher risk, or new WAN/DNS/root effect requires fresh
consent even under `auto`.

`i18n` keys resolve through the firmware `.dict` pipeline. If a key is
missing, the UI shows a generic localized sentence derived from the id and
logs a warning; it never shows the raw key. Catalog locales cannot add or
override `.dict` entries.

## 9. Firewall schema

```json
{"wan_exposure":true,"rules":[{"op":"open_lan_port","protocol":"tcp","port":9091,"family":"ipv4","purpose":"Web UI"},{"op":"open_wan_port","protocol":"udp","port":51413,"family":"ipv4","purpose":"Peer traffic","consent":"step_up"}]}
```

| `op` | Fields | Semantics |
|---|---|---|
| `open_lan_port` | `protocol`, `port`, `family` | Accept new LAN connections to the router. |
| `open_wan_port` | `protocol`, `port`, `family`, `consent` (`step_up` only) | Accept new WAN connections; requires `wan_exposure: true`, a WAN permission, global `allow_wan_exposure`, and `step_up`. |
| `forward_port` | `protocol`, `wan_port`, `lan_port`, `family`, `lan_host` | DNAT WAN to a literal LAN IP or `{{router.lan_ip}}`; no hostnames. |
| `join_chain` | `chain` | Join exactly `ADDONS_INPUT` or `ADDONS_FORWARD`. |

- Ports are bounded integers; protocol and family are enums. Strings such as
  `-A INPUT -j ACCEPT`, `any`, `0:65535`, or `*` are rejected. `purpose` is
  display-only and never passed to iptables.
- `lan_host` is a literal IPv4/IPv6 address inside the current LAN subnet, or
  the exact `{{router.lan_ip}}` placeholder. Loopback, link-local, multicast,
  unspecified, and out-of-subnet addresses are rejected.
- The manager creates one chain per add-on named
  `MERLIN_ADDON_<8-hex deterministic hash of the id>`, collision-checked and
  within the kernel chain-name limit, and jumps from a manager-owned chain
  only. The add-on cannot name its own chain.
- Apply is idempotent, after `firewall-start`/`nat-start`, and re-applied after
  firewall restarts, for IPv4 and IPv6 separately. v1 targets the primary WAN
  only; multi-WAN is a follow-up with an explicit target interface.
- Forwarding to the router's own LAN address is rejected on firmware-reserved
  ports; the reserved-port set is derived from firmware state, not from a
  static list in the catalog.
- **WAN default deny:** no WAN accept or forward rule is emitted unless all of
  these hold: catalog `wan_exposure: true`, matching WAN permission with
  `step_up`, local `allow_wan_exposure` enabled by the admin (default off), and
  successful re-auth for the job. Otherwise WAN rules are dropped and the job
  fails with `E_PERMISSION`, never silently downgraded.
- No add-on edits `/jffs/scripts/firewall-start`, `nat-start`, or
  `dnsmasq.postconf`; native manager hooks are used instead.

## 10. DNS schema

```json
{"ownership":["transmission.lan"],"records":[{"op":"host_record","name":"transmission.lan","type":"A","value":"{{router.lan_ip}}","ttl":300}],"forwarders":[]}
```

| Object | Fields | Semantics |
|---|---|---|
| `ownership` | 1–64 names | Every record name must be covered by an entry. |
| `records[].op` | `host_record` or `cname` | A/AAAA host record or CNAME. |
| `records[]` | `name`, `type` (`A`\|`AAAA`\|`CNAME`), `value`, `ttl` 60–86400 | A/AAAA value is an IP or `{{router.lan_ip}}`; CNAME value is a DNS name. |
| `forwarders[].op` | `forward_domain` | Forwards a domain to typed upstreams. |
| `forwarders[]` | `domain`, 1–4 upstreams `{address, port, protocol}` | `address` is a literal IP; protocol is `udp`, `tcp`, or `tls`. |

- Names are lowercase, trailing dot removed, IDNA A-labels, max 253 chars,
  labels 1–63; wildcards forbidden.
- `dns.upstream` permission must carry the exact `domain` and match the
  forwarder object; a broad permission cannot authorize an arbitrary domain.
- DNS record names and forward domains are restricted to private/internal
  zones (`.lan`, `.local`, `.home.arpa`). Public suffixes, public registrable
  domains (for example `com`, `bank.com`), and delegated public domains are
  rejected in v1 to prevent split-horizon hijacking. Public-domain delegation
  is a follow-up with its own admin setting and consent.
- `dns.record` permissions must match the record's exact name, type, value, and
  TTL. A value or TTL change requires fresh consent; a broad name-only
  permission is invalid.
- `records[].op` must agree with `type`: `host_record` uses `A` or `AAAA`;
  `cname` uses `CNAME`. A mismatch rejects the index.
- Upstream addresses must be literal IPs and must not be loopback, link-local,
  multicast, unspecified, or the router's own LAN address. Local-resolver
  upstreams are a follow-up; v1 does not allow the exception. DNS protocols
  are limited to UDP/TCP port 53 and TLS port 853; other ports are rejected.
- Reserved/platform names are rejected: `router.asus.com`, `asus.com`,
  `asuscomm.com`, `localhost`, `local`, `arpa`, plus names already used by
  firmware static hosts, DHCP hostnames, or another add-on.
- Duplicate name with a different value/type is a conflict; duplicate forward
  domain with different upstreams is a conflict. Overlapping suffix domains
  from different add-ons conflict unless the same add-on owns both.
- The manager writes only `/jffs/addons/.manager/dnsmasq.d/<id>.conf`. The
  firmware has no manager-owned `conf-dir`. The main generator may overwrite a
  pre-custom-config include via `use_custom_config()` and `run_postconf()`;
  append the include after those steps or add it to every generator path.
  `gen_apmode_dnsmasq()` and per-SDN configs are separate. v1 either supports
  all generator paths or restricts manager DNS to router mode. The manager
  never rewrites the main `dnsmasq.conf`.
- Apply is transactional: render to staging, run
  `dnsmasq --test --conf-file=<staged full config>`, atomically rename into
  place, trigger the firmware DNS reload, verify dnsmasq and local resolution.
  On any failure restore the previous include, re-test, reload, and report
  `E_DNS_APPLY`. Removal deletes the include, re-tests, and reloads.

## 11. Icon schema and delivery

```json
{"url":"https://catalog.asuswrt-merlin.net/addons/3006/icons/transmission-4.0.6.png","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","size":5120,"width":128,"height":128}
```

- **PNG only**, 1–65536 bytes, 16–512 px per side, IHDR must match `width` and
  `height`. The URL is HTTPS on an allowlisted host with no userinfo. Reject
  SVG, JPEG, GIF, WebP, APNG (`acTL`), and trailing data after `IEND`.
- The browser never loads `icon.url`. The manager downloads, verifies, and
  stores bytes at `/jffs/addons/.manager/cache/icons/<sha256>.png` (root,
  0644). The icon cache is small and quota/retention-controlled; if JFFS space
  is insufficient, fall back to category icons rather than evicting state.
- A dedicated `addons_icon.cgi?id=<id>&v=<version>` serves the verified cache
  entry. It accepts only id/version, never a URL, path, hash, or filename.
- Headers: `Content-Type: image/png`, `X-Content-Type-Options: nosniff`,
  `Content-Security-Policy: default-src 'none'`, immutable cache for the
  hash-addressed file.
- Missing/invalid icons use a firmware category icon
  (`/images/addons/category-<category>.png`); this never blocks install.
- No inline data URI, remote `<img>`, SVG, CSS `url()` from catalog data, or
  browser icon upload.

## 12. External UI schema

```json
{"type":"external","url_template":"http://{{router}}:9091/","label":"Open Transmission","new_tab":true,"warning_i18n":"addons_ui_external_warning"}
```

- `type` is `external` or `none`. `url_template` requires `http` or `https`,
  allows only the `{{router}}` placeholder, and rejects userinfo,
  `javascript:`, `data:`, `file:`, and protocol-relative URLs.
- `{{router}}` is replaced by the manager with a validated LAN address or
  hostname; the browser cannot supply it.
- Links open with `rel="noopener noreferrer"`, never in an iframe, never via
  injected HTML or attacker-controlled `window.open` features.
- The UI MUST warn that this is a separate origin not covered by the router
  session, that router cookies are not sent to it, and that it may require its
  own login.
- The UI URL is metadata; it does not grant firewall/DNS permission.

## 13. Localization

```json
{"locales":{"de":{"name":"Transmission","summary":"Leichter BitTorrent-Client","description":"Transmission ist ein schlanker BitTorrent-Client."},"fr":{"summary":"Client BitTorrent léger"}}}
```

Version objects use the same map shape with `changelog` only.

- Locale keys match `^[a-z]{2,3}(-[A-Za-z0-9]{2,8})*$`, max 30 per object.
- English is canonical in the top-level fields. An `en` locale is allowed only
  if byte-identical to the canonical value.
- Resolution: requested locale → base language (`de-AT` → `de`) → English,
  per field. Empty strings are invalid and do not count as translations.
- Localized text obeys the same plain-text, length, and control-character
  rules, and is escaped like English.
- UI chrome comes from the firmware `.dict` pipeline. Catalog locales cannot
  modify `.dict`; permission and config `i18n` keys are resolved there, with
  the generic fallback when a key is absent.

## 14. Update policy

| Value | Meaning |
|---|---|
| `manual` | Never automatic. |
| `security` | Automatic only for `security: true` versions that pass all checks. |
| `auto` | Automatic for compatible non-breaking versions, subject to consent and local settings. |
| `breaking: true` | Never automatic; explicit confirmation and compatibility review. |
| `manual_update: true` | Never automatic regardless of policy. |
| `security: true` | Marks a security fix; does not override consent. |

Effective automation is the minimum of catalog policy and the local setting
(`off`, `security only`, `all curated`), ordered `manual < security < auto`. Auto-update applies only to curated
add-ons installed by the manager; raw Entware and external packages are never
auto-updated. Every automatic update must pass signature, hash, expiry,
revocation, compatibility, closure, and model/arch checks. Any permission
addition or risk increase requires fresh consent and blocks the automatic
path; the UI shows a permission diff. `breaking` requires
`manual_update: true`. There is no raw package auto-update and no automatic
Entware feed refresh. The signed catalog index itself may be refreshed on the
configured schedule; that refresh never authorizes a package update by itself.
There is no silent major-version jump. Downgrades are manual, require a signed
older version still in the index, and must pass compatibility and revocation
checks.

## 15. Dependency lockfile

Every version with dependencies carries a signed inline closure; the closure
is part of the index signature. `dependency_mode` selects how it is installed.

```json
{"lock_version":1,"generated":"2026-11-20T09:00:00Z","arch":"aarch64","install_mode":"embedded-in-bundle","mirrors":[],
 "closure":[{"name":"libevent","version":"2.1.12-1","arch":"aarch64","kind":"ipk",
   "size":187334,"sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
   "bundle_dir":"files/deps/libevent-2.1.12-1",
   "files":[{"path":"lib/libevent-2.1.so.7","size":187334,"sha256":"1123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"},
            {"path":"lib/libevent_core-2.1.so.7","size":187334,"sha256":"1133456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"}],
   "depends":[]}]}
```

- `closure` is the full transitive set. Every `depends` edge resolves to
  exactly one entry with exact version and architecture. Version ranges,
  `>=`, wildcards, virtual-only providers, and alternatives are rejected.
  Cycles, >256 entries, or >512 MiB total are rejected.
- `private-bundle` requires `install_mode: "embedded-in-bundle"`; every entry
  has package `size`/`sha256`, plus `bundle_dir` and a non-empty `files` list
  of `{path,size,sha256}`. Each path is relative to `bundle_dir`, unique, and
  free of `..`; the manager verifies every file against the bundle manifest.
  No opkg mutation occurs. Embedded libraries live under
  `files/deps/<name>-<version>/lib`; the service manifest must set an explicit
  `LD_LIBRARY_PATH` (or use RPATH) and must not fall back to the shared
  `/opt/lib` copy. The add-on must not declare a same-name shared-opkg
  dependency.
- `shared-opkg` requires `install_mode: "local-ipk-only"`; every entry has
  package `size`/`sha256`, an exact `url`, and artifact `signature`/`key_id` for
  `verified` and `community` versions. `unverified` beta entries may omit the
  signature but are then hash-pinned only. Each entry MAY declare
  `script_paths` (≤32 paths) for files that reviewed maintainer scripts create
  or modify; any installed path outside the data.tar file list and
  `script_paths` blocks. The manager writes a temporary opkg config with no
  `src/gz` feeds and installs verified local files.
- Direct `dependencies` must appear in the closure with matching version and
  SHA-256, and `dependency_lock.arch` must equal the version's only `arch`.
  No "latest" resolution and no remote opkg feed during a curated install.
- Mirrors are HTTPS and allowlisted and must serve byte-identical files. The
  manager tries primary then mirrors, verifying size/hash every time.
  Redirects stay on the allowlist and never downgrade to HTTP. If pinned bytes
  are unavailable, fail with `E_DEPENDENCY`; never substitute a newer version.
- `shared-opkg` only: after opkg installs, the manager parses the `.ipk`
  `data.tar` file list and hashes before install, then compares the list and
  hashes with the installed files. It rejects extra paths not declared in
  `script_paths` and symlinks escaping `/opt`, and records `installed_digest`
  per package. The comparison excludes the opkg database, lock, and
  `info/*.list` metadata, which opkg owns; it also parses `conffiles` so an
  unchanged conffile is not mistaken for a mismatch. This comparison is
  best-effort because reviewed maintainer scripts may legitimately create
  files; the signed `script_paths` list is the review boundary. `opkg status`
  is parsed as the package database, not scraped from logs. Control scripts
  still run as root; the hash pins bytes but does not make an unreviewed script
  safe.

## 16. Revocation feed

```json
{"schema":1,"line":"3006","channel":"stable","serial":88,"generated":"2026-12-03T12:00:00Z","expires":"2027-01-02T12:00:00Z","key_id":"merlin-3006-release-2026",
 "revocations":[{"id":"merlin.transmission","publisher":"Merlin","versions":["4.0.6"],"severity":"critical","reason":"security","summary":"Remote code execution in the RPC endpoint.","cve":"CVE-2026-00000","fixed_in":"4.0.7","action":"stop_and_block","issued":"2026-12-03T12:00:00Z","url":"https://catalog.asuswrt-merlin.net/advisories/TX-2026-01"}],
 "signature":"base64..."}
```

| Field | Rule |
|---|---|
| `id` / `publisher` | Must match the catalog entry when one exists; prevents cross-publisher revocation. |
| `serial` / `expires` | Monotonic per `(line, channel)`; expiry follows the index rules and is at most 90 days ahead. |
| `versions` | 1–40 exact versions, or `["*"]` for all from that publisher. |
| `severity` | `low`, `medium`, `high`, `critical`. |
| `reason` | `security`, `malware`, `policy`, `broken`, `legal`. |
| `summary` / `cve` | Plain text 1–512; optional `CVE-\d{4}-\d{4,}`. |
| `fixed_in` | Optional fixing version; must exist in the index or be newer. |
| `action` | `warn`, `block_update`, `block_install`, `stop_and_block`. |
| `url` | Optional HTTPS advisory. |

- The feed has its own `(line, channel)` serial namespace and anti-rollback
  rules; the last accepted revocation serial is stored separately. After JFFS
  state loss, an old signed feed can be replayed; mark revocation state
  untrusted, require re-anchor, and warn. This is a documented limitation.
- `signature` covers the domain-separated canonical feed with `signature`
  removed; `key_id` needs the `revocations` role.
- Severity policy is one table:

  | Severity | New install | Existing use | Updates | Default action |
  |---|---|---|---|---|
  | `low` | Block affected version | Allow with warning | Allow fixed version | `warn` |
  | `medium` | Block affected version | Allow with warning | Allow fixed version | `warn` |
  | `high` | Block affected version | Allow with strong warning | Block affected version; fixed version allowed | `block_update` |
  | `critical` | Block affected version | Stop service | Block affected version; fixed version allowed | `stop_and_block` |

- `action` must be at least the default action for its severity. Regardless of
  `action`, every listed affected version is blocked for new installs; `action`
  controls existing use and update behavior. A fixed version is always allowed
  after signature, hash, compatibility, and consent checks.
- Installed add-ons show `Revoked`; user data is never deleted. An expired
  feed may still enforce cached known-bad versions with a stale warning.
  Revoking an unknown id/version is stored and applied if it later appears.

## 17. Validation rules

- UTF-8 without BOM, no NUL, no duplicate keys, max depth 16. Unknown fields
  reject the document; extensions need a schema bump, not an `x-` escape.
- Arrays are sets where uniqueness is required: add-on ids, versions,
  permission `(id, params)`, dependency names, DNS names, firewall tuples,
  locale keys.
- Empty required strings and whitespace-only display strings are invalid.
  Leading/trailing whitespace is trimmed for comparison, preserved for display.
- Timestamps are UTC `Z`; `released`/`reviewed` are dates. Hashes are lowercase
  hex; uppercase is rejected, not normalized.

```regex
addon_id        ^[a-z][a-z0-9-]{0,31}(\.[a-z][a-z0-9-]{0,31}){1,2}$
package_name    ^[a-z0-9][a-z0-9+.-]{0,63}$
version         ^[0-9]+(\.[0-9]+){1,3}([-+~][0-9A-Za-z.+~-]{1,24})?$
firmware        ^(3006|3004)\.[0-9]{1,3}\.[0-9]{1,3}_[0-9]{1,3}-[A-Za-z0-9][A-Za-z0-9._-]{0,31}$
sha256          ^[0-9a-f]{64}$
key_id          ^[A-Za-z0-9._-]{1,64}$
semver          ^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$
locale          ^[a-z]{2,3}(-[A-Za-z0-9]{2,8})*$
dns_label       ^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?$
i18n_key        ^addons_[a-z0-9_]{1,64}$
config_key      ^[a-z][a-z0-9_]{0,63}$
env_key         ^[A-Z][A-Z0-9_]{0,63}$
```

Add-on id labels must not start/end with `-`. `package_name` is for Entware
packages, separate from add-on ids. `version` is permissive for Entware
revisions but rejects spaces, slashes, and shell metacharacters. `config_key`
and `env_key` are unique per object.

The regexes are necessary but not sufficient. After matching, enforce:

- `addon_id`: total length ≤64; 2–3 dot-separated labels; each label 1–32
  characters and starts/ends alphanumeric.
- `version`: total length ≤40.
- `package_name`: total length ≤64.
- `firmware`: each numeric component and suffix respect the stated bounds.
- `key_id`, `locale`, `i18n_key`, `config_key`, and `env_key`: total length
  within their field limits.

A validator that trims, normalizes, or repairs an identifier instead of
rejecting it is non-conformant.

Additional cross-document rules:

- A `stable` index rejects `community` and `unverified` add-ons.
- A `verified` or `community` version requires a valid artifact `signature`
  and `key_id`; an `unverified` stable version is impossible. `community` is
  hidden in v1 but still validates.
- `service.type: "init"` requires a bundle-relative script, not
  `/opt/etc/init.d/S*`; any bundle path mapping to `/opt/etc/init.d/S*`
  rejects.
- `service.autostart` matches the `service.background` permission.
- A `dns.record` permission matches name, type, value, and TTL; a mismatch or
  missing value/TTL rejects.
- Both closure shapes carry package `size`/`sha256`; `private-bundle` adds
  `bundle_dir` plus `files`, while `shared-opkg` adds `url` plus signature/key
  for verified/community and optional `script_paths`. Mixing the two shapes
  rejects.
- Config entries allow `key`, `type`, `label_i18n`, `required`, `restart`, and
  the type-specific fields in §6.2; any other field rejects.
- `script_paths` paths are relative, normalized, unique, and under `/opt`;
  they do not grant permission to overwrite manager state or another add-on's
  data.
- `storage.write` and `backup_paths` are logical paths under the manager data
  root; normalize them, reject absolute paths and `..`, and resolve them only
  after the storage root is validated. A storage-identity change invalidates
  the resolved path until re-adoption.

| Item | Limit |
|---|---|
| Index / revocation feed | 4 MiB / 1 MiB |
| Add-ons per index / versions per add-on | 512 / 40 |
| Name / summary / description / changelog | 64 / 160 / 8192 / 8192 chars |
| Locales per object / URL length | 30 / 2048 chars |
| Permissions / firewall rules | 32 each |
| DNS records / ownership names | 128 / 64 |
| Direct deps / closure entries | 64 / 256 |
| Config fields / hooks / backup paths | 64 / 6 / 16 |
| `script_paths` per shared-opkg dependency | 32 |
| Icon / artifact | 64 KiB, 512×512 / 512 MiB |

**Plain text:** reject `<` and `>` anywhere in display text (blocks HTML, SVG,
CDATA without a parser). Reject C0/C1 controls except `\n`/`\t` in description
and changelog; no tabs in names/summaries/labels. Reject bidi overrides
(`U+202A`–`U+202E`, `U+2066`–`U+2069`) and zero-width joiners in identifiers.
No Markdown, HTML entities, or inline links; the UI creates links only from
validated URL fields. Descriptions support paragraphs via `\n` only.

**Duplicates/conflicts:** duplicate add-on id, version, permission
`(id, params)`, dependency name, or identical firewall tuple `(op, protocol, port, family)`
rejects. Two DNS names normalizing to the same FQDN with different values or
owners reject. Self-dependency or self-conflict rejects. Two versions sharing
`(url, sha256)` with different version strings are flagged for review, not
automatically rejected.

**Path traversal and paths:** cache paths derive from signed `id`, `version`,
and `sha256`, never the URL filename. URL paths reject `..`, `.` segments,
encoded separators (`%2f`, `%5c`), NUL, and dotfiles. The final segment matches
`^[A-Za-z0-9][A-Za-z0-9._+-]{0,127}$` and ends in `.tar.gz`, `.tgz`,
`.tar.xz`, or `.ipk` consistent with `artifact_type`. Extraction rejects
absolute paths, `..`, hardlinks, device nodes, setuid/setgid, symlinks
escaping the add-on root, and duplicate normalized paths (including
case-insensitive collisions on FAT). Bundle top-level entries are limited to
`addon.json`, `files/`, `hooks/`, and `migrations/`; internal components are
`/`-separated, relative, ≤255 bytes.

**Cross-field:** `line` matches firmware, URL namespace, and both firmware
bounds; `models`/`arch` match the artifact and `compat.entware_arch`;
`service` exists iff `service.background` is present and its `run_as` matches
`service.user`; `type:"init"` implies the `root` permission; WAN
open/forward has the permission and `wan_exposure`; DNS objects have matching
permissions; hash and size match downloads/icons; `private-bundle` implies
`artifact_type:"bundle"` and `install_mode:"embedded-in-bundle"`;
`shared-opkg` implies `install_mode:"local-ipk-only"`; `ipk` has no
bundle-only hooks or `files/`.

## 18. Complete example

One complete stable index with one add-on. Hash and signature values are
illustrative, not real. Transmission is `GPL-2.0-or-later`, matching upstream.

```json
{
  "schema": 1,
  "line": "3006",
  "channel": "stable",
  "serial": 1042,
  "generated": "2026-12-04T10:00:00Z",
  "expires": "2027-01-03T10:00:00Z",
  "min_manager": "1.0.0",
  "key_id": "merlin-3006-release-2026",
  "signature": "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==",
  "addons": [
    {
      "id": "merlin.transmission",
      "publisher": "Merlin",
      "name": "Transmission",
      "summary": "Lightweight BitTorrent client",
      "description": "Transmission is a lightweight BitTorrent client with a web interface. This curated build runs as a background service and stores its configuration and downloads on the router's USB storage.",
      "category": "media",
      "license": "GPL-2.0-or-later",
      "source": "https://github.com/transmission/transmission",
      "support": {"url": "https://www.asuswrt-merlin.net/addons/transmission"},
      "trust": {"level": "verified", "reviewer": "Merlin", "reviewed": "2026-11-18"},
      "icon": {"url": "https://catalog.asuswrt-merlin.net/addons/3006/icons/transmission-4.0.6.png", "sha256": "1111111111111111111111111111111111111111111111111111111111111111", "size": 5120, "width": 128, "height": 128},
      "ui": {"type": "external", "url_template": "http://{{router}}:9091/", "label": "Open Transmission", "new_tab": true, "warning_i18n": "addons_ui_external_warning"},
      "locales": {"de": {"name": "Transmission", "summary": "Leichter BitTorrent-Client", "description": "Transmission ist ein schlanker BitTorrent-Client mit Weboberfläche. Dieser kuratierte Build läuft als Hintergrunddienst und speichert Konfiguration und Downloads auf dem USB-Speicher des Routers."}},
      "versions": [
        {
          "version": "4.0.6", "released": "2026-11-20",
          "min_fw": "3006.102.9_1-gnuton1",
          "max_fw": "3006.102.99_99-gnuton1",
          "models": ["GT-BE98", "RT-BE58U", "RT-BE82U", "RT-BE82M"], "arch": ["aarch64"],
          "compat": {"kernel": {"min": "4.19.0", "max": "4.19.999"}, "libc": {"family": "glibc", "min": "2.27"}, "entware_arch": "aarch64-3.10", "addon_api": {"min": 1, "max": 1}},
          "artifact_type": "bundle",
          "dependency_mode": "private-bundle",
          "url": "https://catalog.asuswrt-merlin.net/addons/3006/artifacts/merlin.transmission/4.0.6/transmission-4.0.6.tar.gz",
          "sha256": "2222222222222222222222222222222222222222222222222222222222222222", "size": 3251200,
          "signature": "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB==",
          "key_id": "merlin-3006-release-2026",
          "dependencies": [{"name": "libevent", "version": "2.1.12-1", "sha256": "3333333333333333333333333333333333333333333333333333333333333333"}],
          "dependency_lock": {"lock_version": 1, "generated": "2026-11-20T09:00:00Z", "arch": "aarch64", "install_mode": "embedded-in-bundle", "mirrors": [], "closure": [{"name": "libevent", "version": "2.1.12-1", "arch": "aarch64", "kind": "ipk", "size": 187334, "sha256": "3333333333333333333333333333333333333333333333333333333333333333", "bundle_dir": "files/deps/libevent-2.1.12-1", "files": [{"path": "lib/libevent-2.1.so.7", "size": 187334, "sha256": "3533333333333333333333333333333333333333333333333333333333333333"}, {"path": "lib/libevent_core-2.1.so.7", "size": 120000, "sha256": "3543333333333333333333333333333333333333333333333333333333333333"}], "depends": []}]},
          "conflicts": ["transmission-daemon"],
          "provides": ["transmission"],
          "permissions": [
            {"id": "service.background", "risk": "medium", "consent": "install", "i18n": "addons_perm_service_background", "purpose": "Runs the BitTorrent client as a background service.", "params": {"service": "transmission", "run_as": "addon", "autostart": true}},
            {"id": "network.open_port", "risk": "medium", "consent": "install", "i18n": "addons_perm_open_lan_port", "purpose": "Web interface and RPC on the LAN.", "params": {"protocol": "tcp", "port": 9091, "scope": "lan"}},
            {"id": "network.open_port", "risk": "high", "consent": "step_up", "i18n": "addons_perm_open_wan_port", "purpose": "Incoming BitTorrent peer connections.", "params": {"protocol": "udp", "port": 51413, "scope": "wan"}},
            {"id": "storage.write", "risk": "medium", "consent": "install", "i18n": "addons_perm_storage_write", "purpose": "Stores downloads and configuration on USB storage.", "params": {"path": "data/merlin.transmission", "persistent": true, "estimate_bytes": 1073741824}},
            {"id": "usb", "risk": "medium", "consent": "install", "i18n": "addons_perm_usb", "purpose": "Requires a mounted USB filesystem.", "params": {"min_free_mb": 512, "filesystems": ["ext4", "ext3"]}},
            {"id": "dns.record", "risk": "high", "consent": "step_up", "i18n": "addons_perm_dns_record", "purpose": "Publishes transmission.lan on the LAN.", "params": {"name": "transmission.lan", "type": "A", "value": "{{router.lan_ip}}", "ttl": 300}}
          ],
          "service": {"type": "supervised", "exec": "files/bin/transmission-daemon", "args": ["-f", "-g", "{{data}}/config"], "env": {"LD_LIBRARY_PATH": "{{release}}/files/deps/libevent-2.1.12-1/lib"}, "user": "addon", "autostart": true, "health": {"type": "tcp", "host": "127.0.0.1", "port": 9091, "timeout_ms": 2000}, "restart": {"policy": "on-failure", "max_retries": 3, "backoff_ms": 2000}},
          "config_schema": [{"key": "rpc_port", "type": "port", "label_i18n": "addons_tx_rpc_port", "default": 9091, "min": 1024, "max": 65535, "restart": true}, {"key": "download_dir", "type": "path", "label_i18n": "addons_tx_download_dir", "default": "downloads", "scope": "data", "writable": true}],
          "firewall": {"wan_exposure": true, "rules": [{"op": "open_lan_port", "protocol": "tcp", "port": 9091, "family": "ipv4", "purpose": "Web UI"}, {"op": "open_wan_port", "protocol": "udp", "port": 51413, "family": "ipv4", "purpose": "BitTorrent peer traffic", "consent": "step_up"}, {"op": "join_chain", "chain": "ADDONS_INPUT"}]},
          "dns": {"ownership": ["transmission.lan"], "records": [{"op": "host_record", "name": "transmission.lan", "type": "A", "value": "{{router.lan_ip}}", "ttl": 300}], "forwarders": []},
          "hooks": {"post_install": {"path": "hooks/post-install.sh", "timeout": 60}, "pre_start": {"path": "hooks/pre-start.sh", "timeout": 30}},
          "backup_paths": ["data/merlin.transmission/config"],
          "update_policy": "security", "breaking": false, "manual_update": false, "security": false,
          "changelog": "First curated release. Runs Transmission 4.0.6 with a LAN-only web interface and an opt-in WAN peer port.",
          "locales": {"de": {"changelog": "Erste kuratierte Version. Transmission 4.0.6 mit Webinterface nur im LAN und optionalem WAN-Peer-Port."}}
        }
      ]
    }
  ]
}
```

The WAN UDP rule demonstrates the consent path; reviewers may reject WAN
exposure when unnecessary. `max_fw` is illustrative; use the narrowest tested
range. The example omits `network.outbound` and `root`; they follow the same
typed pattern.

## 19. Schema versioning and migration

| Change | Rule |
|---|---|
| Draft editorial change | Allowed while unpublished and marked Draft; record it in the catalog repo changelog. |
| New optional field, permission id, enum value | Requires a schema bump once schema 1 ships, because schema 1 rejects unknown fields. |
| Removal/rename | New major schema only, after one release of deprecation. |
| Serial behaviour | Unchanged across schema bumps for a given `(line, channel)`. |
| Signature algorithm | New algorithm requires a new schema and new key roles; schema 1 is Ed25519 only. |

`schema` is an integer, not semver; `min_manager` gates manager features
separately and both must be checked. A manager supports exactly schema 1 at
first; when schema 2 exists it may support both but must validate each under
its own rules and never merge them. On manager upgrade, cached indexes are
re-parsed and re-verified; invalid caches are discarded, installed add-ons are
kept, and a refresh is required before new operations. State migration is
separate, carries its own `state_schema`, is backed up, and is never
downgraded. 3004 uses the same schema with a different line, channel, key, and
feed. Unknown schema values fail with `E_UNSUPPORTED`; there is no partial
read.

## 20. Open questions

1. **Canonicalization:** adopt RFC 8785 JCS or keep the restricted profile in
   §3.2? The latter is easier in C but needs shared test vectors.
2. **Dependency mode:** phase 0 chooses `private-bundle` or `shared-opkg` as
   the allowed curated model. The schema supports both.
3. **Multi-arch:** one index with per-version `arch`, or per-architecture
   indexes? Current draft: one index.
4. **Serial reset:** what root-signed epoch record is permitted after
   catastrophic catalog loss? None is defined in schema 1.
5. **Publisher delegation:** may a verified publisher sign its own versions,
   or must every version use the Merlin release key?

Decided in this revision: community and verified artifacts require signatures;
stable is verified-only; v1 DNS is private-zone-only; shared-opkg dependency
`.ipk` files are signed for verified/community; maintainer-script-created paths
must be declared in `script_paths`. The gate tasks and decision owners are in
[phase-0-plan.md](phase-0-plan.md).

## 21. References

- [Phase 0 execution plan](phase-0-plan.md)
- [Secure Software Center design](secure-software-center.md)
- [WebUI specification](webui-spec.md)
- [Add-ons and Entware index](README.md)
- [Architecture overview](../ARCHITECTURE.md)
- [Router component catalog](../router-components.md)
- [RC service catalog](../rc-services.md)
- [Software Center architecture diagram](../diagrams/addons/software-center-architecture.mmd)
- [Install transaction diagram](../diagrams/addons/install-transaction.mmd)
- [USB start gate diagram](../diagrams/addons/usb-start-gate.mmd)
