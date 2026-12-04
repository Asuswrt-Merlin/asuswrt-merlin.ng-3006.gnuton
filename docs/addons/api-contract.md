# Add-ons HTTP/API contract (v1)

| | |
|---|---|
| **Status** | Implementation contract for the `feat/addons-software-center` branch |
| **Design** | [Secure Software Center](secure-software-center.md) |
| **WebUI** | [webui-spec.md](webui-spec.md) |
| **Last updated** | 2026-12-04 |

This is the shared wire contract for `addons.cgi`, `appGet.cgi?hook=addons_*`,
and `js/addons.js`. The backend and WebUI must match it. Unknown fields are
rejected.

## 1. Read hooks

All read hooks are authenticated, `Cache-Control: no-store`, and never mutate.

### `addons_state`

```json
{
  "manager": {"state":"ok","version":"1.0.0","uptime":123},
  "storage": {"state":"ready","root":"/tmp/mnt/sda1/.merlin-addons","free_bytes":123,"total_bytes":456},
  "entware": {"state":"ready"},
  "catalog": {"state":"fresh","serial":1042,"generated":"2026-12-04T10:00:00Z","last_checked":"2026-12-04T10:32:00Z"},
  "updates": {"count":2,"security":1},
  "addons": {"installed":3,"needs_review":0,"revoked":0},
  "job": {"id":"job-1","state":"running","operation":"install","addon_id":"merlin.transmission","step":"apply","progress":0.4,"cancel_safe":false},
  "settings": {"channel":"stable","auto_update":"security","advanced":false,"allow_wan_exposure":false,"safe_mode":false},
  "csrf": "base64url-token",
  "capabilities": {"mutations":true,"raw":false},
  "time": "2026-12-04T10:32:00Z"
}
```

`csrf` is omitted over HTTP. `capabilities.mutations` is false over HTTP, when
the manager is unavailable, or when the model/build is gated.

### `addons_catalog`

```json
{"catalog":{"serial":1042,"generated":"...","stale":false},"addons":[{"id":"merlin.transmission","name":"Transmission","summary":"...","trust":"verified","category":"media","version":"4.0.6","installed":false,"compatible":true,"revoked":false}]}
```

### `addons_installed`

```json
{"addons":[{"id":"merlin.transmission","name":"Transmission","version":"4.0.6","state":"running","autostart":true,"size":3251200,"trust":"verified","external":false,"managed":true}],"packages":[{"name":"nano","version":"8.2-1","state":"installed","installed_size":430080,"size":430080,"source":"entware","external":true,"managed":false,"ipk_sha256":"","blocked":false,"blocked_reason":"","init_scripts":false}]}
```

### `addons_updates`

```json
{"checked":"...","updates":[{"id":"merlin.transmission","name":"Transmission","current":"4.0.6","available":"4.0.7","security":true,"breaking":false,"manual":false,"permissions_changed":false,"size":3251200}]}
```

### `addons_job`

`job` has `id`, `operation`, `addon_id`, `addon_name`, `version`, `state`,
`step`, `progress`, `cancel_safe`, `error`, `started`, `updated`, `requester`.
`log` is a sanitized tail (max 50 lines). The response also includes `queue`
and `history` arrays for Activity.

### `addons_settings`

```json
{"settings":{"channel":"stable","auto_update":"security","advanced":false,"allow_wan_exposure":false,"safe_mode":false,"refresh_hours":24}}
```

### `addons_raw`

```json
{"packages":[{"name":"nano","version":"8.2-1","state":"installed","installed_size":430080,"size":430080,"source":"entware","external":true,"managed":false,"ipk_sha256":"","blocked":false,"blocked_reason":"","init_scripts":false}]}
```

### `addons_detail`

```json
{"installed":{"id":"merlin.transmission","version":"4.0.6"},"version_metadata":{},"config_schema":[],"config":{},"log":"...","revocation":[],"dependents":[]}
```

### `addons_catalog(id)`

With no id, returns the summary list. With an add-on id, returns
`{"id":"merlin.transmission","stale":false,"installed":true,"installed_version":"4.0.6","compatible":true,"revoked":false,"addon":{...},"version":{...}}`
with the full signed add-on and version metadata for detail/consent.

### `addons_entware`

`entware.status` returns:

```json
{"installed":true,"version":"...","package_count":42,"storage_candidates":[{"path":"/tmp/mnt/sda1","device":"/dev/sda1","filesystem":"ext4","eligible":true,"free_bytes":123}],"download_master":{"conflict":false,"indicators":[]},"bootstrap":{"staged":false,"path":"/jffs/addons/.manager/incoming/entware-bootstrap.tar.gz","metadata":false}}
```

`entware.adopt` returns `{"state":"adopted","adopted":true,"opkg_status":"..."}`;
`entware.repair` returns `{"state":"ready","repaired":true,"staging_removed":N}`;
`entware.remove` returns `{"state":"not_managed","packages_preserved":true}`.
`entware.bootstrap` verifies a staged signed payload and returns a
hardware-gate error for `/opt` activation.

## 2. Mutation endpoint

`POST /addons.cgi`, `Content-Type: application/json`, `X-Addons-CSRF`.
HTTPS only. Max 64 KiB. One fixed operation per request.

Read hooks are requested with the firmware calling convention,
`appGet.cgi?hook=addons_state()`; `appGet` may wrap the payload under the hook
name, so the client unwraps `addons_state` or `addons_state-<arg>` before using
it. The wire payloads below are the unwrapped shapes.

Request envelope:

```json
{"op":"install","id":"merlin.transmission","version":"4.0.6","idempotency_key":"uuid","reauth_token":"...","consent":{"permissions_hash":"...","manifest_hash":"...","typed":"ALLOW","accepted":true}}
```

Allowed `op` values:

`catalog.refresh`, `install`, `update`, `remove`, `rollback`, `start`, `stop`,
`restart`, `job.cancel`, `settings.set`, `raw.install`, `raw.update`,
`raw.remove`, `external.manage`, `external.unmanage`, `pause_all`,
`resume_all`, `state.reset`, `entware.bootstrap`, `entware.adopt`,
`entware.repair`, `entware.remove`, `advanced.enable`, `advanced.disable`,
`diagnostics.export`, `reauth`.

`reauth` body: `{"op":"reauth","password":"..."}`. The password is never
logged or stored. A five-minute operation-scoped token is returned.

Success:

```json
{"ok":true,"request_id":"req-1","data":{"job_id":"job-1","state":"queued"}}
```

Error:

```json
{"ok":false,"request_id":"req-1","error":{"code":"E_BUSY","message":"Queue is full"}}
```

HTTP status mapping:

| Code | HTTP |
|---|---|
| `E_INVALID` | 400 |
| `E_AUTH`, `E_CSRF` | 403 |
| `E_NOT_FOUND` | 404 |
| `E_BUSY`, `E_CONFLICT`, `E_INDEX_ROLLBACK` | 409 |
| `E_RATE_LIMIT` | 429 |
| `E_TIMEOUT`, `E_IO`, `E_SERVICE_FAILED`, `E_DNS_APPLY` | 500 |
| `E_UNAVAILABLE` | 503 |

### 2.1 Field conventions

- `install`/`update` consent must include non-empty `permissions_hash` and
  `manifest_hash` from the signed catalog detail response; the manager rejects
  empty, stale, or mismatched values. High-risk/step-up versions also require
  typed `ALLOW` and reauth.
- Revocation actions are policy, not hints: every listed version is blocked
  for install, update, and rollback; `warn` allows an already-installed service
  to keep running, while `stop_and_block` blocks start/restart as well.
  Multiple matching entries use the strongest action.
- `settings.set`: `{"op":"settings.set","settings":{...},"reauth_token":"..."}`.
  `allow_wan_exposure:true` requires a valid reauth token; advanced mode enable
  also requires reauth.
- `job.cancel`: `{"op":"job.cancel","id":"job-1"}`.
- `diagnostics.export`: returns `{"path":"...","format":"json"}`; the
  authenticated `addons_log.cgi?diagnostics=1` serves the latest bundle.
- `reauth`: returns `{"token":"...","reauth_token":"...","expires_in":300}`.
- Storage state `offline` is treated as `missing` by the UI; both mean the
  manager root is not available.
- Job state `committed` is treated as `succeeded` by the UI; both are terminal
  success.
- Raw operations use `name` for the Entware package, not `id`.
- `remove` accepts `purge:true` plus typed `DELETE` and reauth; the default
  keeps the data root.
- `pause_all` returns `{"paused":true,"addons":N}`; `resume_all` returns
  `{"resumed":true,"addons":N}`. They stop/start curated services and
  remove/reapply manager-owned firewall/DNS rules.
- `state.reset` requires typed `RESET` plus reauth, returns
  `{"reset":true,"packages_preserved":true,"data_preserved":true}`, and
  removes or reports manager-owned rules before clearing state.
- `external.manage`/`external.unmanage` require `name`, typed `MANAGE`, and
  reauth; they return `{"state":"managed|unmanaged","name":"...","files_modified":false}`.
- `raw.install`/`raw.update` require `name`, `ipk_sha256`, idempotency key,
  typed `RAW`, and reauth; `raw.remove` uses the same consent. They return
  `{"state":"installed|removed","name":"...","rollback":false}`.
- `updates.list` items include `permission_deltas:{added,removed}`,
  `permissions_changed`, `dependency_changes:{added,removed,changed}`, and
  `disk_delta`.

## 3. Legacy `/opt/etc/init.d` boundary

Curated services are manager-supervised and are not registered in
`/opt/etc/init.d`. ASUS ipkg apps keep `app_init_run.sh`; adopted Entware
services keep `rc.unslung`/user startup scripts. The manager does not claim to
supervise those external services.

## 4. Test vectors

- `tests/addons/catalog/` owns signed/unsigned catalog fixtures.
- `tests/addons/backend/` owns daemon/socket/state/extractor fixtures.
- `tests/addons/webui/` owns static page/JS/menu checks.
- `tests/addons/integration/` owns rc/boot ordering checks.

A backend response is not conformant if a WebUI test would fail to parse it.
