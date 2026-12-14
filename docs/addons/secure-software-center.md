# Secure Software Center for amtm/Entware (3006)

| | |
|---|---|
| **Status** | Draft / revised after security, product, and implementation review. Conditional go for phase-0 feasibility work; no-go for implementation until the gates in section 15 close. |
| **Firmware line** | 3006 (primary); 3004 backport tracked separately. |
| **Owner** | TBD |
| **Last updated** | 2026-12-04 |
| **Tracking issue** | [#52](https://github.com/Asuswrt-Merlin/asuswrt-merlin.ng-3006.gnuton/issues/52) |

## 1. Summary

Add a secure, native WebUI for discovering, installing, updating, and removing
Entware-based software on AsusWrt-Merlin.ng.

The design keeps two existing foundations:

- **amtm** remains the CLI/bootstrap tool.
- **Entware/opkg** remains the binary package source.

On top of them it adds:

- a signed Merlin add-on index;
- a local `addon-manager` with a journal and recovery path;
- a native WebUI for curated add-ons and advanced Entware package management;
- stable service, firewall, and DNS integration points.

The central security rule is:

> The WebUI never gets a shell. It can only request a fixed set of typed
> operations from a privileged local manager.

This is **not** a copy of Koolshare/rogsoft. It does not use a root
`install.sh`, MD5 integrity checks, a generic web-command API, or direct WebUI
edits to `iptables` and `dnsmasq`.

## 2. Review outcome and what changed

Three independent reviews were performed:

- security and technical correctness;
- product and WebUI;
- implementation and delivery.

The reviews agreed on the architecture direction but rejected the earlier
version as implementation-ready. This revision changes the plan in five
important ways:

1. **The transaction claim is narrowed.** opkg has no native transaction or
   rollback. Curated add-ons are intended to be self-contained versioned
   bundles where possible. Shared opkg dependencies and all raw Entware
   packages are explicitly **not** covered by a full rollback guarantee.
2. **USB is not treated as a trust root.** `/opt` must resolve to a validated
   POSIX filesystem. Installed files are recorded in a manifest and verified
   before auto-start. Setuid/capability-bearing files are rejected or stripped.
3. **The CSRF design is source-owned.** CSRF/header handling no longer depends
   on `web_hook.o` or on `asus_token` being a CSRF token. Authentication still
   uses the prebuilt `auth_check`; the new code adds a dedicated token/session
   mechanism and explicit `httpd.c` header capture.
4. **The UI and catalog are specified separately.** Screen states, consent,
   and recovery are in [webui-spec.md](webui-spec.md). The catalog and
   permission schema are in [catalog-schema.md](catalog-schema.md).
5. **The schedule starts with feasibility gates.** No implementation phase is
   committed until the package-transaction, bootstrap, HTTP/UI,
   hosting/signing/state-loss, amtm-concurrency, USB-trust, firewall/DNS, and
   JFFS/state gates close.

### 2.1 Known blockers before implementation authorization

These are design-level blockers, not editorial nits:

- **No hardware monotonic counter.** Anti-rollback, key-rotation, and
  revocation freshness cannot be cryptographically preserved across a JFFS
  reset. The design now documents this limitation and requires re-anchor; it
  does not claim to solve it.
- **Curated dependency model A/B is not selected.** The schema supports both,
  but phase 0 must prove one and remove the other from the supported path.
- **Start-path ordering.** `rc/usb.c` runs `.asusrouter` (which runs
  `app_base_link.sh` and ASUS ipkg apps) before the `post-mount` user-script
  hook. `app_base_link.sh` changes ownership of the whole Entware root, so a
  post-mount-only hook cannot validate or repair ownership before that.
  Curated services are manager-started later, not via `app_init_run.sh`.
  Adopted Entware services use `rc.unslung`/user startup and are outside
  manager supervision unless phase 0 controls that path; finding F1.
- **App-framework ownership.** `app_base_link.sh` recursively `chmod 777` and
  `chown`s the Entware root to the configured admin user (default
  `admin`):root on non-fuseblk filesystems, including `/opt/addons`,
  `/opt/lib/opkg`, and `/opt/etc/init.d`. Manager releases cannot be
  root-owned/read-only and opkg cannot trust a world-writable package database
  unless this is patched or re-asserted after mount. Phase 0 must prove the fix
  without breaking amtm/Diversion; finding F3.
- **Init start-path ownership.** The ASUS app framework (`app_init_run.sh`)
  starts ASUS ipkg apps that carry an `Enabled` control; it is not the normal
  Entware/opkg start path. Entware services start through
  `/opt/etc/init.d/rc.unslung`, usually invoked by amtm/user `post-mount` or
  `services-start` scripts. Curated services stay manager-supervised and out
  of `/opt/etc/init.d`; adopted external services keep their `rc.unslung`/user
  path and are not claimed as supervised. Phase 0 must gate the actual start
  path or explicitly scope it out; finding F2.
- **Manager storage root.** `/opt/addons` is inside the ASUS app folder;
  USB Application change-storage (`app_switch.sh`) can create a new empty
  folder without copying manager data. Phase 0 must choose a sibling manager
  root or patch `app_switch.sh`/`app_remove.sh`, and the manager must detect
  storage-identity changes; finding F15.
- **DNS/firewall policy needs a gate.** v1 DNS is restricted to private
  zones, WAN exposure needs a global setting and UI, and the dnsmasq include
  must survive custom-config, postconf, AP, and per-SDN paths or be explicitly
  router-mode-only.
- **No implementation authorization.** A green CI run or merged design does
  not authorize daemon/UI code until the phase-0 gates close or the design is
  changed. The execution sequence is in
  [phase-0-plan.md](phase-0-plan.md).

The practical target is:

- **3006 default and ROG UI first**;
- curated add-ons plus advanced raw Entware package management;
- 3004 as a separate follow-up plan, not a three-week add-on to this one.

## 3. Scope

### Goals

- Make common Entware-based software installable from the router WebUI.
- Provide advanced, clearly labelled raw Entware package management from the
  WebUI: search, install, remove, and per-package update.
- Keep amtm and the CLI fully usable.
- Adopt existing Entware/amtm installations without deleting user data.
- Provide a signed catalog with clear trust levels, permissions, and
  compatibility.
- Provide recoverable curated add-on install/update/remove flows.
- Protect packages installed by amtm, Diversion, and other external tools.
- Provide stable service, firewall, and DNS integration for reviewed add-ons.
- Support 3006 default and ROG UI first; 3004 is a separate backport.

### Non-goals

- Replacing amtm or Entware.
- Adopting Koolshare softcenter packages or its installation model.
- Running Docker or containers on classic Merlin.
- Supporting kernel-module add-ons in v1.
- Allowing arbitrary third-party HTML/JavaScript in the router origin.
- Claiming that raw upstream Entware packages are verified by Merlin.
- Promising atomic rollback for raw packages or shared opkg dependencies.
- Implementing 3004 in the same change as 3006.

### Trust levels

| Level | Meaning | Examples |
|---|---|---|
| **Reviewed by Merlin** | Source, build, permissions, hooks, and removal behavior reviewed by maintainers. | Curated catalog add-ons. |
| **Signed** | Metadata and artifacts are signed and hash-pinned, but the add-on is not necessarily reviewed to the same depth. | Future community signed catalog. |
| **Unverified Entware package** | Upstream Entware package. Merlin verifies transport and, when available, upstream hashes. Merlin does not attest the package. | Raw `opkg` packages. |

The catalog `trust.level` maps as follows: `verified` -> **Reviewed by
Merlin**; `community` -> **Signed** (only when an artifact signature verifies;
hidden in v1 because there is no community catalog yet); `unverified` ->
**Unverified Entware package** (raw mode only, never the curated catalog). The
UI must use these terms consistently. "Verified" is not a synonym for "signed"
or "reviewed".

## 4. Terminology

| Term | Meaning |
|---|---|
| **Add-on** | A curated, signed package with metadata, service integration, and optional native settings UI. |
| **Entware package** | A raw `opkg` package from the Entware feed. |
| **Catalog** | The signed index of add-ons and versions. |
| **Manager** | `addon-managerd` and the `addon-manager` CLI. |
| **External package** | A package installed by amtm/CLI that the manager did not install. |
| **Managed package** | A package installed by the manager as an add-on or private dependency. |
| **Private dependency** | A dependency installed inside an add-on's versioned release, not into the shared `/opt` package database. |
| **Shared dependency** | A package installed into the shared Entware root and visible to other tools. |
| **Bundle** | A self-contained add-on artifact with a versioned release directory and manifest. |

## 5. Design principles

1. **No generic command endpoint.** No `runCommand`, arbitrary shell, or
   installer URL from the browser.
2. **Signed metadata, pinned artifacts.** The catalog index is signed, and
   every artifact is pinned by SHA-256 in the signed index.
3. **Curated by default, raw by explicit choice.** Raw Entware packages are an
   advanced mode, never the default, and never auto-updated.
4. **Adopt, do not erase.** Existing Entware, amtm, Diversion, and external
   packages are detected and preserved.
5. **Recoverable curated changes, honest raw changes.** Curated add-on files
   and config have a rollback path. Raw packages and shared dependencies do
   not get a false transactional guarantee.
6. **USB is not trusted code storage.** Installed files are verified before
   auto-start. Setuid/capability files are rejected or stripped.
7. **Least privilege.** Services run as dedicated users where possible; root
   add-ons require explicit review and permission.
8. **No third-party UI in the router origin.** Native pages only. External app
   UIs open on their own port/origin.
9. **Stable integration points.** Firewall, DNS, and service lifecycle are
   manager-owned interfaces, not direct edits to user scripts.
10. **Fail visibly and recoverably.** A failed job must say what happened and
    what to do next.

## 6. Architecture

[Software Center architecture diagram](../diagrams/addons/software-center-architecture.mmd)

### 6.1 Components

| Component | Responsibility |
|---|---|
| `addon-managerd` | Privileged local daemon. Owns package, service, firewall, DNS, state, and audit mutations. No network listener. |
| `addon-manager` CLI | Recovery and automation interface. Shares the manager core and lock with the daemon. |
| `libaddonsclient` | Small JSON-over-Unix-socket client used by `httpd` and the CLI. |
| `addons.cgi` | HTTP adapter. Validates the request and forwards one fixed operation. Never executes shell commands. |
| `appGet.cgi` hooks | Read-only cached state for page load and job polling. |
| Catalog tooling | Separate build/signing pipeline. Not part of the router runtime. |

### 6.2 Trust boundaries

- The browser is untrusted input.
- `httpd` is authenticated but is not allowed to execute package operations
  directly.
- `addon-managerd` is the only component that touches `opkg`, services,
  firewall rules, DNS fragments, and install state.
- The catalog and artifacts are external and untrusted until signature and
  hash verification pass.
- Add-on services are untrusted by default and run with the least privilege
  the manifest declares.
- The Unix socket is defense-in-depth, not a privilege boundary against a
  compromised `httpd` or another root process. `httpd` runs as root; a
  compromised `httpd` can drive the manager. The socket must be `0600`
  root-owned, with `SO_PEERCRED` requiring UID 0; never world-writable.
  Authentication still uses the prebuilt `auth_check`; only CSRF/header
  handling is new source.

### 6.3 State layout

```text
/jffs/addons/.manager/
  state.json                    # schema, settings, compatibility, storage identity
  serial/<line>/<channel>.json  # per-line, per-channel anti-rollback counters
  installed/<id>.json           # per-add-on installed state
  installed/<id>.manifest       # installed file hashes and metadata
  jobs/<job-id>.json            # job journal
  jobs/<job-id>.log             # sanitized log
  audit.log                     # append-only, hash-chained, rotated
  keys/                         # root-signed key-rotation records
  catalog/<line>/<channel>/index.json
  catalog/<line>/<channel>/revocations.json
  cache/icons/                  # verified PNG icons, quota-controlled

<addons-root>/                  # resolved on the Entware USB mount
  releases/<id>/<version>/      # versioned add-on files
  current/<id> -> releases/...  # atomic switch
  data/<id>/                    # persistent add-on data
  cache/artifacts/              # verified downloads
  backups/<id>/                 # bulk config/data backups, quota-controlled
  logs/<id>.log
```

Rules:

- The manager root is resolved from the validated mount; the current proposal
  is `<mount>/.merlin-addons/`. `/opt/addons` may be a compatibility symlink
  but is not a trust boundary. `/opt` points at the ASUS app folder
  (`$APPS_INSTALL_PATH`), and USB Application change-storage
  (`app_switch.sh`) creates a new empty app folder without copying
  `/opt/addons`. Phase 0 must either use a sibling manager root or patch
  `app_switch.sh`/`app_remove.sh` to preserve manager paths. Until then, store
  a storage identity (device/UUID, filesystem, mount) in state; if `/opt`
  resolves to a different storage, refuse auto-start and require Add-ons
  change-storage/adoption. Never treat an empty `/opt/addons` as installed
  state.
- Use atomic writes for small state files: temporary file, `fsync`, `rename`,
  directory `fsync` where the filesystem supports it.
- Use `flock` for the manager lock. Determine and use opkg's actual lock
  primitive; `flock` alone does not necessarily serialize with opkg.
- Resolve `/opt` once through the real mount table. `/opt` is a symlink chain,
  not a mount. Open the resolved directory with `O_DIRECTORY`, verify device,
  mount point, ownership, and writability, then use `openat()` and
  `O_NOFOLLOW` for untrusted components **below** that validated root. Do not
  apply `O_NOFOLLOW` to `/opt` itself, or the normal symlink chain is rejected.
- Keep transactional state on JFFS, not in nvram or `custom_settings.txt`.
- Keep bulk artifacts, backups, and service data on USB, not JFFS.
- Preflight JFFS: enabled, mounted, writable, and enough free space. Phase 0
  validates the values. Initial proposal: warn below 16 MiB free, block
  destructive operations below 12 MiB free, and always require
  `2 * new_index_size + 2 * revocation_size + 2 MiB` headroom before writing
  a catalog update. The 12 MiB floor covers the 4 MiB index maximum twice,
  the 1 MiB revocation maximum twice, and 2 MiB of state/audit headroom.
  256 KiB per-add-on JFFS config quota, 2 MiB icon-cache cap, and rotating
  audit/job logs capped at 1 MiB x 3. Phase 0 validates the values.
- Commit state in this order: write the staged manifest and installed record
  to temporary files, `fsync`, rename the manifest, rename the installed
  record, then append the journal commit record. A release is trusted only
  when both its manifest and installed record are committed. Recovery
  reconciles an uncommitted journal against `current/<id>`, the manifest, and
  the release directory; it removes orphaned staging directories and never
  auto-starts an uncommitted release.
- Do not assume ext4-style directory `fsync` semantics on JFFS2. Use
  checksummed journals and explicit recovery rather than relying on a single
  atomic rename.
- Version the state schema and define migration/downgrade behavior.
- On state corruption, fail closed, preserve files, and offer repair/export;
  never choose a destructive default. A reset stops managed services, removes
  or reports manager-owned firewall/DNS rules, and only then clears state;
  packages and data are not deleted.
- Rotate audit logs and cap backup/log retention.
- If the manifest HMAC key is lost with JFFS state, mark installed add-ons
  untrusted/needs review and do not auto-start. Re-adoption rebuilds manifests
  from a verified source; it does not invent trust.

### 6.4 Boot, USB, and storage lifecycle

The earlier plan claimed the manager starts after USB mount. It does not:
`start_services()` runs before `start_usb()` in `rc/init.c`.

Correct behaviour:

- `rc` starts `addon-managerd` during `start_services()` in degraded mode.
- The manager resolves `/opt` through the real mount table; `/opt` is a
  symlink chain, not a mount. Reject tmpfs, rootfs, read-only, vfat, NTFS,
  exFAT, and other filesystems that cannot support ownership, symlinks, and
  permissions. New bootstrap requires ext4; existing ext3 may be adopted with a
  warning.
- Before `.asusrouter` runs `app_base_link.sh` and ASUS `app_init_run.sh`,
  `rc/usb.c` calls a manager **storage/ownership gate**. The gate validates
  the mount, `/opt`, state, and manifests, and may patch or re-assert
  manager-owned ownership. This is required because `.asusrouter` runs before
  the `post-mount` user-script hook and can change ownership of the Entware
  root; curated services are started by the manager later, not by
  `app_init_run.sh`.
- After `.asusrouter`, a native `post-mount` hook notifies the manager that
  storage is settled. The manager re-asserts ownership, verifies manifests,
  and starts curated services in dependency order. User `post-mount` scripts
  run after the manager notification; they may start Entware `rc.unslung`
  services, which remain outside manager supervision.
- `app_base_link.sh` currently recursively `chmod 777` and `chown`s the
  Entware root to the configured admin user (default `admin`):root on
  non-fuseblk filesystems. The start path must either patch it to skip
  `/opt/addons` or re-assert ownership and modes after it runs. Verification
  before auto-start must not be defeated by the mount scripts.
- If `/opt` is absent, the manager stays up in degraded mode and the UI shows
  `USB storage disconnected`.
- On USB removal, the manager stop hook runs before `stop_app()` and
  `umount()`: curated services are stopped and add-ons are marked offline.
  The existing `unmount` user-script hook is too late for this. On reconnect,
  state and file manifests are validated before services restart.
- A watchdog restarts `addon-managerd` with backoff if it crashes.
- A pre-firmware-upgrade stop path is defined; if the upgrade helper does not
  call it, the manager must recover safely after boot.
- Curated services are manager-supervised and are not registered in
  `/opt/etc/init.d`. ASUS ipkg apps keep their `app_init_run.sh` start path.
  Entware/opkg services start through `/opt/etc/init.d/rc.unslung`, usually
  invoked by amtm/user `post-mount`/`services-start` scripts; adopted external
  services keep that path and are outside manager supervision. v1 does not
  skip unknown external scripts. Raw packages that declare
  `/opt/etc/init.d/S*` are blocked because `rc.unslung` would start them.

## 7. Package model and transaction semantics

### 7.1 The opkg problem

opkg has no native transaction or rollback. Restoring
`/opt/lib/opkg/status` does not restore replaced files, symlinks, config files,
or side effects from maintainer scripts. Shared dependency upgrades can break
external packages.

Therefore the plan does **not** claim full transactional rollback for opkg
operations. Phase 0 must choose and prove one of these models:

**Model A — self-contained curated bundles (preferred).**

- Build curated add-ons as versioned bundles with their own private
  dependencies.
- Install into `<addons-root>/releases/<id>/<version>/`.
- Switch `current/<id>` atomically.
- Roll back the add-on directory and its declared config.
- Do not mutate shared opkg packages for curated add-ons.
- Trade-off: larger artifacts and more build work; avoids shared-dependency
  breakage.

**Model B — shared opkg dependencies (fallback).**

- Use opkg for shared dependencies with signed lockfiles and verified local
  `.ipk` files.
- Snapshot the package database and files on a best-effort basis.
- Roll back the add-on release directory, but **not** shared dependencies.
- Do not claim full transactionality. Document the limitation in the UI and
  release notes.
- Trade-off: smaller artifacts; higher risk to external packages.

The catalog schema represents both models with a required `dependency_mode`
field: `private-bundle` (Model A) or `shared-opkg` (Model B). Phase 0 decides
which mode is allowed for curated add-ons; the UI must display the mode chosen
by the signed manifest rather than hardcoding "private" or "shared".

Raw Entware packages are always outside the transactional guarantee. They
run upstream maintainer scripts as root. The manager records progress and can
stop a job, but cannot reliably undo a partially applied package.

### 7.2 Job state machine

[Install transaction state machine diagram](../diagrams/addons/install-transaction.mmd)

```text
QUEUED
  → RESOLVING
  → DOWNLOADING
  → VERIFYING
  → PREFLIGHT
  → SNAPSHOT
  → APPLYING
  → CONFIGURING
  → STARTING
  → HEALTH_CHECK
  → COMMITTED
```

Failure paths:

```text
any step → FAILED → ROLLING_BACK → ROLLED_BACK
                              └→ ROLLBACK_FAILED (manual recovery)
```

The rollback path applies to curated bundles and their declared config. Raw
Entware packages and shared opkg dependency changes may end in `FAILED` with
manual recovery instead of `ROLLED_BACK`; the UI must not imply otherwise.

The manager supports **one active job plus a bounded queue**. `E_BUSY` means
the queue is full, not merely that a job is active. Every job has an
idempotency key and a persistent journal. Cancellation is allowed only at
declared safe points; the UI must not offer a general "Cancel safely" action.

### 7.3 Curated install transaction

1. Validate request and idempotency key.
2. Acquire manager lock; enqueue if capacity remains.
3. Load signed index; verify signature, expiry, per-line/channel serial, and
   revocation.
4. Resolve the signed dependency model. Refuse unpinned closures.
5. Download artifacts with TLS verification, size limits, timeouts, and a
   redirect allowlist.
6. Verify SHA-256 and signatures before extraction.
7. Preflight:
   - firmware/model/architecture/ABI;
   - JFFS and USB storage;
   - disk and inode space;
   - real `/opt` mount and filesystem;
   - Download Master conflict;
   - package/file conflicts;
   - required ports;
   - no kernel-module requirement.
8. Snapshot the current add-on release and declared config paths.
9. Stop the old service if updating.
10. Install into a versioned staging directory.
11. Apply config/migrations in staging.
12. Generate, verify, and persist the installed-file manifest to JFFS, keyed
    to the staged release.
13. Atomically switch `current/<id>`.
14. Start the service and run the declarative health check.
15. On success: commit the installed record and journal in the order defined
    in section 6.3, then write audit.
16. On failure: switch back, remove the staged manifest, restore config,
    restart the old service, report `rolled_back`.

For Model B, the shared-dependency step is best-effort and explicitly outside
the rollback guarantee.

### 7.4 Remove and rollback

- Remove stops the service first.
- Default is **keep data**; purge requires typed confirmation.
- Reverse-dependency checks run before removing managed dependencies.
- Never automatically remove external packages.
- Rollback restores the previous add-on release and declared config. It does
  not claim to undo shared dependency changes, raw package scripts, or side
  effects from lifecycle hooks that wrote outside the declared paths.
- Retain a bounded number of previous releases and backups; respect disk
  quotas. Verify backup integrity before restore; backups on USB are not a
  trust root.

### 7.5 Installed-file integrity

- On install, create a manifest of installed files with SHA-256, mode, owner,
  and symlink targets.
- Store the manifest on JFFS and bind it to the device/install with an HMAC key
  where possible.
- Before auto-start, and before a rollback restarts the previous release,
  verify the manifest. A tampered rollback target must not execute. If the
  manifest HMAC key was lost with JFFS state, mark the add-on
  `needs_review`/untrusted and do not auto-start.
- Release directories are root-owned and read-only to the service UID; the
  service cannot modify its own binaries. The start path must verify ownership
  and modes after mount. `app_base_link.sh` currently makes the Entware root
  world-writable and admin-owned on ext4, so either patch it to skip
  `/opt/addons` or re-assert ownership before verification; do not claim
  root-owned releases while that behavior is unchanged.
- Reject or strip setuid/setgid bits and file capabilities.
- Model B: after opkg install, scan the installed file set for setuid/setgid,
  capabilities, device nodes, and unsafe symlinks; block if they cannot be
  stripped safely.
- Reject files outside the add-on root, device nodes, FIFOs, and unsafe
  symlinks.
- A stolen USB can still be replaced with a modified add-on if the attacker
  also has the device key; document this limitation honestly.
- Do not claim `nosuid` protection unless the mount policy actually enforces
  it.

### 7.6 opkg concurrency and amtm

- The manager must use the same lock primitive as opkg, not merely a separate
  `flock`.
- Determine the opkg lock path and lock ordering in phase 0.
- Before any opkg operation, require `/opt/lib/opkg/status` and the opkg lock
  to be root-owned and not group/world-writable. The ASUS app framework
  currently chmods the whole Entware root 777 and chowns it to the configured
  admin user; patch that behavior or repair the critical paths before opkg.
  Do not trust a world-writable package database.
- The manager can hold the opkg lock for the duration of an opkg operation,
  but not across unrelated jobs without deadlock analysis. Do not hold the
  same lock while execing opkg if opkg will re-open and lock it; prove the
  exact protocol in gate 1.
- amtm currently has no manager-lock support. Either patch amtm to honor the
  manager lock or explicitly narrow the guarantee to "best-effort detection;
  do not run amtm and the WebUI package manager at the same time".
- External package classification must survive JFFS reset. If manager state is
  lost, treat packages as external/unknown, never as safe to delete.
- Before removing a managed dependency, check reverse dependencies, including
  external ones.

### 7.7 Raw Entware packages

- Advanced mode only; re-auth required.
- UI states plainly: unverified upstream code, root maintainer scripts, no
  rollback guarantee, no service management guarantee.
- Verify TLS and, when available, upstream SHA-256 from the Entware metadata.
  This does not authenticate the feed against a compromised repository. Pin the
  exact `.ipk` hash at consent/preview so the same version cannot be swapped
  between review and install.
- Best-effort denylist by package name and `.ipk` file-list inspection. This is
  not a security boundary.
- Curated services are manager-supervised and must not install
  `/opt/etc/init.d/S*`; the validator rejects bundle paths that map there.
  Block v1 raw packages whose `.ipk` file list installs
  `/opt/etc/init.d/S*`; those scripts would bypass the manager's manifest,
  revocation, and pause controls. This pre-install check is not a hard boundary
  against a maintainer script that creates `S*` later; raw mode's warning must
  say so, and phase 0 decides whether a post-install scan/quarantine is
  feasible.
- ASUS ipkg apps keep the `app_init_run.sh` path. Entware/opkg services
  installed by amtm/Diversion start through `/opt/etc/init.d/rc.unslung` or
  user `post-mount`/`services-start` scripts. They are outside manager
  supervision and may keep running when add-ons are paused; the UI must say
  so. A marker-based guard may be added as defense-in-depth, but v1 must not
  skip unknown external scripts or break `rc.unslung`.
- Scan for setuid/setgid/capability files and warn; raw packages cannot be
  safely stripped in all cases.
- No automatic updates.
- Removing an external package requires an explicit "manage external package"
  flow with warnings and typed confirmation.

## 8. Security

### 8.1 Threat model

| Threat | Control |
|---|---|
| Compromised catalog/CDN | Ed25519-signed index, pinned root key, expiry, serial anti-rollback, signed revocation feed. |
| Replay after JFFS reset | Per-line/channel counters while state is intact; no hardware monotonic counter, so replay cannot be cryptographically prevented after JFFS reset. Mark state untrusted, require re-anchor, and warn. |
| Artifact swap | SHA-256 from signed index, artifact signature, verify before extraction, installed-file manifest. |
| MITM / redirect | TLS with CA verification, redirect allowlist, no plain HTTP, no `-k`. |
| Malicious package | Curated review, signed bundles, dependency lockfile, safe extractor, setuid stripping, package-script review. |
| Shared dependency script | Pin and review dependency scripts; rebuild where possible; do not claim the safe extractor covers opkg. |
| CSRF / session theft | Dedicated CSRF token, Origin/Referer/Sec-Fetch-Site checks, JSON content type, LAN-only mutations, HTTPS for re-auth. |
| XSS | Escape metadata, no third-party HTML/JS in router origin, no remote SVG, CSP on new pages. |
| Command injection | Fixed verbs, typed JSON, `execve` argv, no shell, strict ID/version validation. |
| Path traversal / symlink | `openat` + `O_NOFOLLOW`, reject absolute paths, `..`, hardlinks, device nodes, setuid, symlink escapes. |
| USB tampering | Validated POSIX filesystem, `nosuid,nodev` where possible, installed-file manifest, setuid stripping. |
| Firewall/DNS abuse | Typed rule objects, reserved ports, private-zone DNS policy, domain-bound permissions, DNS directive allowlist, `dnsmasq --test`, atomic rollback. |
| Root add-on | Official catalog only, explicit root permission, two-person review, recorded approval. |
| JFFS/USB exhaustion | Quotas, retention, preflight, fail closed before destructive steps. |
| Log leakage | Redact secrets, 0600 permissions, allowlist-based support-bundle redaction. |
| Manager compromise | Unix socket peer credentials, minimal API, watchdog, audit; state that root/httpd compromise is outside the boundary. |

### 8.2 Signing, key rotation, and revocation

- Ed25519 signatures. Verify with libcrypto; do not shell out to `openssl`.
- Root key offline; release keys sign indexes/artifacts.
- Index includes `schema`, `line`, `channel`, `serial`, `generated`, `expires`,
  `min_manager`, `key_id`, and add-ons.
- Sign exact bytes. Define canonicalization or use a detached signature over
  the raw index bytes. Domain-separate index and artifact signatures.
- Device ships the root public key in read-only firmware and root-signed key
  rotation records with key IDs, validity, and serial.
- Store last accepted serial per **line and channel**, not one global counter,
  and cache indexes/revocations per line/channel.
- Anti-rollback is durable only while JFFS state is intact. The device has no
  TPM/hardware monotonic counter in scope; a JFFS reset (or equivalent state
  loss) destroys the serial, key-rotation, and revocation baselines. On state
  loss, mark the state untrusted, require explicit re-anchor, and warn that
  replay of an older but validly signed index/key/revocation record cannot be
  cryptographically ruled out. This is a documented limitation, not a solved
  control.
- Revocation feed is signed, versioned, expiry-checked, and independent of the
  catalog. Define per-add-on, per-version, and per-publisher/key revocation,
  severity, reason, fixed version, and default action.
- Revocation always blocks new installs of the affected version. `low` and
  `medium` warn and allow existing use plus update to a fixed version; `high`
  blocks updates to the affected version and allows existing use with a strong
  warning; `critical` defaults to stopping the service and blocking installs
  and updates until a fixed version is installed.
- Use `ntp_ready` (as amtm does). If time is not synchronized, allow cached
  catalog reads and removal/safe-mode actions; block new installs and re-auth
  that depend on signed freshness.
- Document the physical/root attacker limitation: a root attacker can reset
  state or modify installed files.

### 8.3 Artifact download and extraction

- Download to a `0600` temporary file on the same filesystem as the cache.
- Enforce total download size, extracted size, file count, inode use, and
  timeouts.
- Validate the final URL after every redirect, not just the initial host.
- Verify SHA-256 and signature from the same open file descriptor used for
  extraction where possible.
- Safe extraction must reject:
  - absolute paths and `..`;
  - hardlinks, device nodes, FIFOs, sockets;
  - setuid/setgid bits and file capabilities;
  - xattrs/ACLs that grant privilege;
  - symlinks that escape the add-on root;
  - PAX/GNU long-name tricks, sparse-file abuse, duplicate paths, and
    case-fold collisions.
- Normalize ownership and modes; reject executable files where the manifest
  does not declare them.
- opkg extraction is **not** covered by the bundle extractor. Pin and review
  dependency scripts or rebuild dependencies.

### 8.4 HTTP auth and CSRF

The earlier design relied on prebuilt `web_hook.o` and `asus_token`; that is
not sufficient. The implementation must:

- Add source-visible capture of `Origin`, `Sec-Fetch-Site`, `X-Addons-CSRF`,
  and request `Content-Type` in `httpd.c`.
- Implement a dedicated CSRF token/session binding, not assume `asus_token` is
  a CSRF token.
- Add a custom JSON input handler for `addons.cgi`; the generic POST path
  rejects handlers without an input callback.
- Add an explicit response helper so the handler can return JSON `400`, `403`,
  `409`, `413`, `429`, and `500` instead of always writing a body after `200`.
  The status must be selected before `send_headers()`; the current dispatch
  sends headers before the output callback, so a helper called only from
  `output` cannot change the status line.
- Reject cross-origin requests and non-JSON content types.
- Require admin authentication; no guest access.
- Require HTTPS for mutations and re-auth. If the admin UI is HTTP, the
  Add-ons pages are read-only and show "Open the router UI over HTTPS to
  install, update, or remove software." Do not send CSRF tokens, command
  bodies, or passwords over HTTP. Over HTTP, `addons_state` omits the CSRF
  token entirely.
- Rate-limit re-auth and lock out after repeated failures.
- `appGet` hooks are read-only and `no-store`.
- Polling must detect an HTML login response/session expiry and re-authenticate
  rather than parsing it as JSON.

### 8.5 Service privilege and root code

- Default to a dedicated numeric UID per add-on in the 10000–59999 range,
  allocated by the manager and persisted in state. Avoid system UIDs and
  existing `/etc/passwd` entries.
- Do not use a shared `addon` user for all services.
- Drop supplementary groups, set `no_new_privs`, and apply basic resource
  limits where possible.
- Curated services are manager-supervised. `service.type: "init"` runs a
  signed script from the bundle, not from `/opt/etc/init.d`; curated bundles
  must not install `/opt/etc/init.d/S*`. Raw packages that declare `S*` are
  blocked in v1 because they would bypass the manifest, revocation, and pause
  controls.
- ASUS ipkg apps keep their `app_init_run.sh` behavior. Entware/opkg services
  from amtm/Diversion start through `/opt/etc/init.d/rc.unslung` or user
  startup scripts. They are outside manager supervision; the UI lists them as
  external/not supervised and Pause all does not claim to stop them. Do not
  skip unknown external scripts or break `rc.unslung`; that would break
  adopted installations.
- Optionally add a marker-based guard around manager-owned scripts in whatever
  path starts them. This is defense-in-depth, not a replacement for keeping
  curated services out of the shared init paths.
- Patch `app_base_link.sh` so its recursive `chmod 777`/`chown <http
  user>:root` does not touch `/opt/addons`, or re-assert ownership and modes
  after mount and verify them before start. Otherwise release directories are
  not root-owned/read-only.
- The same recursive change affects `/opt/lib/opkg` and `/opt/etc/init.d`. A
  world-writable opkg database or root-run init script is not a trust
  boundary. Before raw/shared opkg operations, verify or repair the package
  database and lock ownership; if that cannot be done safely, refuse the
  operation. Phase 0 decides whether the app framework is patched globally or
  the manager narrows raw support.
- A service that runs a root init script is root code even if its `run_as`
  field says otherwise. Classify root add-ons by their hooks/init scripts, not
  only by the service user.
- Root add-ons are official-catalog only and require a recorded two-person
  review.
- Some permissions are declarations, not enforcement: LAN bind, outbound
  traffic, and storage access are constrained by UID/filesystem ownership but
  not by a per-UID firewall or egress filter. Manager-owned WAN/firewall/DNS
  rules, root classification, and UID separation are enforced. The UI must
  label which is which and must not imply stronger control than the backend
  provides.

### 8.6 Firewall and DNS

Use typed, manager-owned objects; see [catalog-schema.md](catalog-schema.md).

- Firewall: open a specific LAN port, open a specific WAN port, forward a
  specific port, or join a manager-owned chain. No arbitrary iptables strings.
- WAN exposure is denied by default. A global `allow_wan_exposure` setting
  (default off) must be enabled by the admin with re-auth and typed `ALLOW`,
  and each WAN rule still requires its own permission consent. The setting and
  every WAN rule application are audited.
- Reserved ports are derived from firmware services (httpd, SSH, VPN, DNS,
  DHCP, etc.); forwarding to the router's own LAN address on a reserved port is
  rejected. Conflicting rules are rejected.
- IPv4 and IPv6 are handled explicitly. v1 applies WAN rules to the primary WAN
  only; multi-WAN is a follow-up with an explicit target interface.
- DNS: typed record or forwarder objects only. No arbitrary dnsmasq
  directives. Domain ownership/conflict checks apply. v1 restricts records and
  forwarders to private/internal zones (`.lan`, `.local`, `.home.arpa`).
  Public suffixes, public registrable domains, and delegated public domains
  are rejected in v1; delegation is a follow-up with its own consent and
  settings key. `dns.record` permissions bind name, type, value, and TTL, and
  `dns.upstream` permissions bind the exact domain and upstream.
- The firmware has no manager-owned `conf-dir`. A single insertion before
  `use_custom_config()` is not sufficient: the main generator writes
  `/etc/dnsmasq.conf`, appends custom config, then `use_custom_config()` may
  copy `/jffs/configs/dnsmasq.conf` over the target, and `run_postconf()` may
  modify it again. Append the manager include **after** custom-config and
  postconf processing, or add it to every generator path. `gen_apmode_dnsmasq()`
  writes a separate config without custom/postconf handling, and per-SDN
  configs are generated in `sdn.c`. v1 either adds the include to router, AP,
  and SDN generators or explicitly restricts manager DNS to router mode; do
  not claim a single insertion point.
- Validate with `dnsmasq --test`; apply atomically and roll back on failure.
- Reapply firewall/NAT rules after `firewall-start`/`nat-start` and firewall
  restarts.

### 8.7 JFFS, backups, and audit

- Preflight JFFS enabled/mounted/writable/free.
- Keep only small state, journals, keys, and audit on JFFS.
- Put bulk backups and service data on USB with quotas.
- Rotate audit and job logs; cap retention.
- Fail closed before destructive steps if JFFS is full or unwritable.
- Add explicit `E_JFFS`, `E_STORAGE`, `E_STATE_CORRUPT`, `E_CLOCK`, `E_IO`,
  and `E_KEY` errors.

### 8.8 Firmware/ABI compatibility

Store a concrete compatibility fingerprint at install:

- exact firmware version (`firmver`, `buildno`, `extendno`) for diagnostics;
- firmware line and `major.minor`;
- model;
- kernel ABI/version;
- libc version;
- Entware architecture;
- manager/addon API version.

At boot, compare `line.major.minor`, model, kernel, libc, Entware architecture,
and addon API. An exact build/suffix change alone is patch-level and does not
trigger `Needs review` if the ABI fingerprint still matches. A major/minor or
ABI change puts add-ons into `Needs review` and blocks auto-start until
accepted. `min_fw`/`max_fw` are still enforced at install/update time.

## 9. Entware bootstrap and adoption

Phase 0 must close this before implementation.

- Build a Merlin-controlled, signed Entware bootstrap with transitive pins.
- Do not use the official `generic.sh` fallback for stable: pinning the first
  script does not pin what it downloads later. If it is used for beta, label
  it as "executes upstream code as root", not as a meaningful security
  control.
- Bootstrap with a journal and cleanup/rollback for partial failures.
- Require `ntp_ready`.
- Define swap/filesystem policy; require a POSIX filesystem such as ext4.
- Detect existing Entware and adopt it without reinstall.
- Detect ASUS Download Master using all known indicators:
  `/opt/lib/ipkg`, `/opt/lib/ipkg/status`, `downloadmaster.control`,
  `apps_dev`, `apps_mounted_path`, and `apps_install_folder`.
- Offer adoption, repair, remove, and change-storage flows.
- USB Application “change storage” is a separate flow: it can repoint `/opt`
  and create an empty ASUS app folder. The manager detects the storage identity
  change and requires the Add-ons change-storage/adoption flow; it does not
  auto-start or delete data from the old storage.
- Do not delete existing `/opt` content without explicit typed confirmation.
- Verify GPL/source-offer compliance for redistributed Entware binaries.

## 10. Service and host integration

- Start the manager during `start_services()` in degraded mode.
- Add a manager storage/ownership gate in `rc/usb.c` **before**
  `.asusrouter` runs `app_base_link.sh`/`app_init_run.sh`; add a second
  `post-mount` notification after `.asusrouter`, and a stop hook before
  `stop_app()`/`umount()`.
- Patch or re-assert `app_base_link.sh` ownership/modes for `/opt/addons`; do
  not let its recursive `chmod 777`/`chown <http user>:root` invalidate
  manifests. Protect `/opt/lib/opkg` and `/opt/etc/init.d` before opkg or
  verify that raw operations can be refused safely.
- Add firewall hooks in `rc/firewall.c` and NAT hooks in `rc/services.c`.
- Add a manager watchdog.
- Add a pre-firmware-upgrade stop path.
- Define service PID files, parent-death handling, restart-after-manager-crash
  behavior, log ownership, and resource-limit failures.
- Keep curated services out of `/opt/etc/init.d`; keep ASUS ipkg apps on
  `app_init_run.sh` and adopted Entware services on `rc.unslung`/user startup
  scripts, labelled as unsupervised.
- Define CLI recovery when the daemon is down; the CLI and daemon must share
  the same core logic and lock. The execution sequence is in
  [phase-0-plan.md](phase-0-plan.md).

## 11. WebUI

The detailed screen inventory, state matrix, consent flows, and copy deck are
in [webui-spec.md](webui-spec.md).

Key decisions:

- Top-level **Add-ons** menu, separate from **USB Application**. The UI explains
  that USB Application is for ASUS built-in apps and Add-ons is for
  Entware/community software.
- Separate thin ASP pages per tab to match the existing exact-path menu model:
  - `Apps_Addons.asp` (Discover)
  - `Apps_Addons_Installed.asp`
  - `Apps_Addons_Updates.asp`
  - `Apps_Addons_Activity.asp`
  - `Apps_Addons_Settings.asp`
- Detail/setup/recovery are drawers, modal pages, or sub-pages.
- v1 supports 3006 **default and ROG** UI. TUF/BUSINESS/UI4/GS are follow-ups
  with their own menu-tree and whitelist work.
- Update all `menuTree` variants used by v1:
  - `www/require/menuTrees/menuTree.js`
  - `www/require/menuTrees/menuTree_ROG.js`
  - TUF/BUSINESS/GS variants are follow-ups across 3006 and 3004, not
    v1.
- Do **not** edit `www/require/modules/menuTree.js`; it is replaced at build
  time by the selected variant.
- Add a build-time feature flag (`RTCONFIG_ADDONS`) through the SDK config
  generation, plus a runtime nvram gate and model support check.
- Icons: built-in category icons are always available. Optional per-add-on
  PNG icons are verified and served by a dedicated `addons_icon.cgi` from a
  manager-owned cache; no SVG, no remote image injection, fallback to the
  category icon.
- Localization goes through the existing `LnxDictPrep` / `gendict.pl` pipeline,
  not hand-editing only installed `.dict` files. The UI chrome is translated;
  catalog content uses a `locales` map with English fallback.
- Accessibility: WCAG 2.2 AA target, semantic controls, ARIA tabs/live regions,
  focus management, 44px targets, table-to-card layout under 768px, 200% zoom,
  contrast checks.
- Trust badges and raw-mode warnings are consistent on every screen.
- No blanket "recover without SSH": common failures are recoverable in the
  WebUI; manager-down and catastrophic rollback failures show diagnostics and
  CLI instructions.

## 12. HTTP API

### 12.1 Read endpoints

| Endpoint | Method | Purpose |
|---|---|---|
| `appGet.cgi?hook=addons_state` | GET | Manager status, storage state, settings, installed summary, job state, CSRF token (HTTPS only; omitted over HTTP). |
| `appGet.cgi?hook=addons_catalog` | GET | Cached catalog summaries. |
| `appGet.cgi?hook=addons_installed` | GET | Installed add-ons and packages. |
| `appGet.cgi?hook=addons_updates` | GET | Available updates. |
| `appGet.cgi?hook=addons_job` | GET | Job status/log tail for polling. |
| `appGet.cgi?hook=addons_settings` | GET | Settings. |
| `addons_icon.cgi?id=<id>&v=<version>` | GET | Verified PNG icon from cache; fallback handled client-side. |
| `addons_log.cgi?job=<id>` | GET | Authenticated, redacted log/support bundle download. |

Read hooks return `Cache-Control: no-store` and never trigger package
operations.

### 12.2 Mutation endpoint

`POST /addons.cgi` with `Content-Type: application/json` and
`X-Addons-CSRF`.

Fixed operations:

```text
catalog.get
catalog.refresh
install
update
remove
rollback
start
stop
restart
job.cancel
settings.set
entware.bootstrap
entware.adopt
entware.repair
entware.remove
advanced.enable
advanced.disable
diagnostics.export
reauth
```

Rules:

- Reject GET on `addons.cgi`.
- Max body size 64 KB.
- Reject unknown fields.
- Strict ID/version validation.
- Idempotency key for install/update/remove.
- Stable error codes plus HTTP status codes.
- No query-string commands.
- No path or command supplied by the client.
- LAN-only; HTTPS required for mutations and re-auth.
- `settings.set` covers `allow_wan_exposure`, update policy, channel, refresh
  schedule, and safe mode; each is separately audited.

### 12.3 Error codes

```text
E_INVALID
E_NOT_FOUND
E_AUTH
E_CSRF
E_RATE_LIMIT
E_TIMEOUT
E_BUSY
E_UNSUPPORTED
E_INCOMPATIBLE
E_NO_ENTWARE
E_STORAGE
E_STORAGE_OFFLINE
E_JFFS
E_DISK_FULL
E_CLOCK
E_IO
E_KEY
E_STATE_CORRUPT
E_SIGNATURE
E_HASH
E_INDEX_EXPIRED
E_INDEX_ROLLBACK
E_REVOKED
E_DEPENDENCY
E_CONFLICT
E_PERMISSION
E_DNS_APPLY
E_SERVICE_FAILED
E_ROLLBACK_FAILED
E_INTERRUPTED
```

The UI maps each to a human title and next action; codes are shown under
Details.

## 13. Catalog, packaging, and release operations

The detailed schema is in [catalog-schema.md](catalog-schema.md).

- Keep the catalog and artifact build pipeline in a separate repository, for
  example `asuswrt-merlin-addons`.
- The firmware repository ships the client, UI, trust anchor, and schema
  version.
- Do not store binary artifacts in Git. Use GitHub Releases, object storage,
  or a CDN with immutable URLs and a redirect allowlist.
- The index is signed; artifacts are hash-pinned. Detached artifact signatures
  are mandatory for official curated add-ons and community add-ons (bundle and
  ipk), and always verified when present. Only `unverified` beta artifacts may
  omit a signature, and they never carry a trust badge or ship in stable.
- CI builds, generates SBOMs, runs license/vulnerability scans, and produces
  unsigned manifests. Stable signing is offline and separate from CI.
- Define key ceremony, custody, rotation, revocation, and incident runbooks
  before phase 0 exits.
- Channels: `stable`, `beta`. Lines: `3006`, `3004`, each with its own
  channel set. A stable index contains only `verified` add-ons; `community`
  and `unverified` are beta-only until a separate community channel exists.
- Per-line/per-channel serials.
- GPL/source-offer compliance for redistributed Entware binaries.
- Catalog review checklist: source/license, install/remove behavior,
  permissions, firewall/DNS, root/init scripts, data paths, telemetry, update
  path, no kernel modules, no bundled credentials.

## 14. 3004 backport

3004 is a separate plan, not a three-week add-on.

- Older SDK/OpenSSL, different httpd/menu baseline, TUF/BUSINESS variants,
  separate models and architecture.
- Separate catalog channel and release key.
- Separate tracking issue and estimate.
- Do not copy 3006 manifests or release notes into the 3004 repository.
- Start after 3006 has a stable release and the manager state schema is
  settled.
- Test on representative 3004 hardware.

## 15. Feasibility gates and delivery plan

### 15.1 Phase-0 gates

No implementation phase is committed until these close:

1. **Package transaction spike** on a real ext4 Entware install:
   dependency upgrade, partial failure, postinst failure, power loss, stale
   lock, concurrent amtm invocation, and opkg database/lock ownership. Prove
   Model A bundle/private-dependency linking and atomic switch, or Model B
   local-ipk install and its limited rollback. Prove the exact opkg lock
   protocol without self-deadlock.
2. **Signed bootstrap and adoption spike**: build/reproduce the bootstrap,
   handle `/opt`, `.asusrouter`, `app_init_run.sh`, `rc.unslung`, post-mount,
   and user `post-mount` ordering, detect Download Master, adopt existing
   amtm/Entware, prove GPL/source compliance, and define change-storage
   behavior for shared/external packages.
3. **HTTP/UI integration spike**: `httpd.c` header capture, source-owned CSRF,
   the prebuilt `auth_check` interaction, response-status dispatch before
   headers, JSON input/output, `no-store`, login-redirect handling, CSP, icon
   and log CGI, and menu-tree injection on GT-BE98 default and ROG builds.
4. **Hosting, signing, and state-loss operations**: choose artifact host/CDN,
   redirect allowlist, key ceremony, per-line/channel serials, per-channel
   caches, revocation, key rotation, incident runbooks, and adversarial
   JFFS-reset/replay scenarios. Document the remaining no-hardware-counter
   limitation.
5. **amtm concurrency protocol**: patch amtm to honor the manager lock or
   explicitly narrow the guarantee. Define how the patch survives an upstream
   amtm update.
6. **USB trust and start-path spike**: mount validation, actual `nosuid,nodev`
   flags, `app_base_link.sh` chmod/chown behavior across `/opt/addons`,
   `/opt/lib/opkg`, and `/opt/etc/init.d`, a storage/ownership gate before
   `.asusrouter`, post-mount ownership re-assert, stop-before-unmount,
   installed-file manifest before switch/start, rollback-target verification,
   backup integrity, opkg setuid/capability scanning, ASUS ipkg apps via
   `app_init_run.sh` vs Entware `rc.unslung`/user startup scripts, and USB
   yank behavior.
7. **Firewall/DNS integration spike**: reserved-port set, `lan_host` binding,
   WAN global setting, multi-WAN/IPv6, DNS domain binding/private-zone policy,
   `dns.record` value/TTL binding, upstream validation, a native `conf-dir`
   include that survives custom-config/postconf/AP/SDN paths (or router-mode
   restriction), reapply after dnsmasq regeneration, and rollback.
8. **JFFS/state durability spike**: concrete free-space thresholds, index old+
   new atomic-write budget, per-add-on JFFS quota, audit/job rotation, state
   commit order, corruption recovery, reset cleanup, and power-loss tests.

The detailed gate tasks, evidence, and decision register are in
[phase-0-plan.md](phase-0-plan.md).

### 15.2 Delivery phases

Estimates are engineering effort, not calendar promises. The earlier 4–6 month
estimate was optimistic; 6–9+ months is more realistic for a small team.

| Phase | Scope | Exit criteria | Estimate |
|---|---|---|---|
| **0. Feasibility** | Gates 1–8, schema, key ceremony, bootstrap prototype, HTTP/menu/firewall/DNS/JFFS spikes. | All gates pass or the design is changed. | 5–7 weeks |
| **1. Manager core** | Daemon, state/journal, lock, opkg adapter, curated install/update/remove, service supervisor, audit, CLI. | Model A/B proven; interrupted-job recovery works; external-package protection works. | 6–8 weeks |
| **2. WebUI beta** | Five tabs, screen states, consent, setup wizard, CSRF/auth, raw Entware advanced mode, translations. | Curated and advanced raw flows work from browser; security review passes. | 6–8 weeks |
| **3. Stable candidate** | Firewall/DNS typed hooks, health checks, revocation, recovery center, diagnostics, pause-all, firmware-upgrade handling. | Full 3006 default+ROG matrix passes; revocation drill passes; docs ready. | 4–6 weeks |
| **4a. Advanced** | Custom signed repos, additional UI variants, polish. | Gated and documented. | 3–4 weeks |
| **4b. 3004 backport** | Separate repo/channel/key/UI/test plan. | 3004 beta on representative hardware. | Separate estimate |

Parallelism is limited: phase 2 depends on a frozen manager API; phase 3
depends on the phase-1 state schema.

## 16. Test matrix

### Functional

- Fresh install with no USB.
- USB ext4 new setup, ext3 adoption, vfat/NTFS/exFAT rejection, read-only,
  full, multiple disks.
- Existing Entware installed by amtm.
- Existing Diversion and external packages.
- ASUS Download Master/ipkg conflict.
- Install, update, rollback, remove, purge, reinstall.
- Model A and Model B dependency behavior.
- Auto-start, service crash, restart policy, port conflict.
- Boot path: storage/ownership gate before `.asusrouter`; curated services do
  not start before manifest verification; ASUS ipkg apps still start via
  `app_init_run.sh`; adopted Entware services still start via
  `rc.unslung`/user scripts; unmount stops curated services before
  `stop_app()`.
- `app_base_link.sh` leaves the manager root (or `/opt/addons` if kept)
  root-owned/read-only (patched or re-asserted); a world-writable release is
  detected before start.
- World-writable `/opt/lib/opkg/status` or lock is detected and repaired or
  refuses opkg; a tampered package database is not trusted.
- Coexistence: ASUS ipkg apps still start via `app_init_run.sh`; adopted
  Entware services still start via `rc.unslung`/user scripts; curated bundles
  with `S*` rejected; raw packages declaring `S*` blocked; a maintainer script
  that creates `S*` after install is detected or the limitation is documented.
- `O_NOFOLLOW` and `openat()` with the `/opt` symlink chain.
- JFFS budget with maximum-size index and revocation; old+new catalog write.
- State commit crash after each rename; recovery and orphaned staging cleanup.
- Reset manager state removes or reports manager-owned firewall/DNS rules
  without deleting packages or data.
- `dns.record` value/TTL change requires fresh consent; public/delegated DNS
  names are rejected in v1.
- Disk/JFFS full, icon-cache quota, audit rotation.
- Package manager busy, stale opkg lock, concurrent amtm.
- Multiple browser tabs and admins.
- Manager crash during install.
- Power loss during download/apply/rollback.
- USB yank during browse/install/service.
- Firmware upgrade with compatible and incompatible add-ons.
- JFFS reset with `/opt` present.
- USB Application change-storage while add-ons are installed: storage identity
  change is detected, no auto-start, no data deletion, and Add-ons
  change-storage/adoption is required. Test both the sibling-root and
  `/opt/addons`-preservation designs if phase 0 keeps either.
- Channel switching and per-line serial behavior.
- Key rotation, key rollback, revocation, old index/key/revocation replay
  after JFFS reset (expected limitation/re-anchor path).
- Clock unsynchronized / far future / far past.
- Legacy external `/opt/etc/init.d/S*` script keeps running; curated bundle
  with `S*` rejected; raw package declaring `S*` blocked.
- Public/delegated domain DNS forwarder rejected; reserved-port forward
  rejected.
- Raw package install/remove/update and maintainer-script failure.
- External package state loss.
- `allow_wan_exposure` off/on and WAN rule refusal.
- Required artifact signature present/missing/invalid for curated bundles and
  ipk.
- DNS include absent/present and `dnsmasq --test` failure rollback.
- Manager DNS include survives a custom `/jffs/configs/dnsmasq.conf`,
  `dnsmasq.postconf`, AP mode, and per-SDN generation; or manager DNS is
  explicitly restricted to router mode.

### Security

- Invalid index signature, expired index, serial rollback.
- Artifact hash mismatch, redirect to HTTP, wrong host.
- CSRF token missing/wrong/rotated; cross-origin POST.
- XSS payloads in metadata, changelog, logs.
- Path traversal, absolute path, symlink escape, hardlink, device node,
  FIFO, setuid, file capabilities, PAX/sparse/duplicate paths.
- Oversized JSON/artifact/extracted content.
- Session theft, WAN-exposed UI, HTTP re-auth attempts.
- Root/init-script add-on review enforcement.
- Firewall reserved port/WAN conflict; DNS domain hijack attempt.
- Support-bundle redaction.

### Compatibility/UI

- GT-BE98 default and ROG; RT-BE58U, RT-BE82U, RT-BE82M.
- 3004 representative model and TUF/BUSINESS variant after backport.
- 26 locale dictionaries and English catalog fallback.
- 1024/1280 widths, narrow viewport, 200% zoom.
- Keyboard-only navigation, screen reader, contrast.
- Empty, offline, stale, revoked, needs-review, recovery states.

## 17. File-level implementation map

### New backend

```text
release/src/router/addon-manager/
  main.c
  daemon.c
  api.c
  job.c
  state.c
  journal.c
  index.c
  verify.c
  archive.c
  manifest.c
  opkg.c
  service.c
  hooks.c
  firewall.c
  dns.c
  audit.c
  net.c
  util.c
  Makefile
```

Also add `libaddonsclient` with its own Makefile and link it from `httpd` and
the CLI.

### httpd

```text
release/src/router/httpd/httpd.c            # capture Origin, Sec-Fetch-Site,
                                            # X-Addons-CSRF, Content-Type
release/src/router/httpd/httpd.h            # declarations and response helper
release/src/router/httpd/web_addons.c       # appGet hooks + addons.cgi
release/src/router/httpd/web.c              # register addons.cgi/addons_icon.cgi/
                                            # addons_log.cgi in mime_handlers[]
                                            # register read hooks in ej_handlers[]
release/src/router/httpd/Makefile           # build/link addon client
```

Do not rely on changing `web_hook.o`; it is a per-model prebuilt object.
Implement the dedicated CSRF/token logic in new source.

### rc / boot / ROM

```text
release/src/router/rc/services.c            # start/stop manager; NAT hooks;
                                            # DNS include after custom/postconf
release/src/router/rc/firewall.c            # firewall-start/reapply hooks
release/src/router/rc/usb.c                 # storage/ownership gate before
                                            # .asusrouter; post-mount re-assert;
                                            # stop before stop_app()/umount()
release/src/router/rc/init.c                # boot ordering verification
release/src/router/rom/apps_scripts/app_init_run.sh  # ASUS ipkg app start path;
                                            # not the Entware rc.unslung path
release/src/router/rom/apps_scripts/app_base_link.sh # protect /opt/addons,
                                            # /opt/lib/opkg, /opt/etc/init.d
                                            # from recursive chmod/chown
release/src/router/rc/rc.h
release/src/router/others/amtm              # coordination only; not a fork
release/src/router/rom/rom/addons/trusted-keys/  # root public key(s)
release/src/router/Makefile                 # addon-manager before httpd
```

The daemon is installed by its own component Makefile, not by
`rom/Makefile`. Add `RTCONFIG_ADDONS` plumbing to the SDK/target config
generation.

### WebUI

```text
release/src/router/www/Apps_Addons.asp
release/src/router/www/Apps_Addons_Installed.asp
release/src/router/www/Apps_Addons_Updates.asp
release/src/router/www/Apps_Addons_Activity.asp
release/src/router/www/Apps_Addons_Settings.asp
release/src/router/www/js/addons.js
release/src/router/www/css/addons.css
release/src/router/www/EN.dict              # via LnxDictPrep/gendict pipeline
release/src/router/www/require/menuTrees/menuTree.js
release/src/router/www/require/menuTrees/menuTree_ROG.js
# TUF/BUSINESS/GS variants for 3004 follow-up
```

Do not edit `www/require/modules/menuTree.js`; the build replaces it with the
selected variant.

### Catalog / CI (separate repository)

```text
catalog/3006/stable/index.json
catalog/3006/stable/index.json.sig
catalog/3006/stable/revocations.json
catalog/3006/stable/revocations.json.sig
catalog/3006/beta/...
artifacts/<id>/<version>/...
keys/...
.github/workflows/addons-build.yml
.github/workflows/addons-publish.yml
```

Artifacts are published to a release/CDN host, not stored in Git.

## 18. Risks and mitigations

| Risk | Mitigation |
|---|---|
| opkg has no transaction/rollback. | Phase-0 spike; prefer self-contained bundles; narrow guarantees for shared/raw packages. |
| amtm and manager race. | Patch amtm lock support or narrow guarantee; test concurrency. |
| Signed bootstrap not available. | Phase-0 gate; do not claim the generic installer is secure. |
| Artifact hosting/key custody unresolved. | Phase-0 gate with named owner and runbook. |
| USB tampering. | Validated mount, file manifest, setuid stripping; document root/physical limits. |
| Boot path starts services before verification. | Manager gate before `.asusrouter`; stop before unmount; test on hardware. |
| `app_base_link.sh` chmod/chowns the Entware root. | Patch to skip `/opt/addons` and protect `/opt/lib/opkg`/`/opt/etc/init.d`, or re-assert ownership; verify modes before start/opkg. |
| Over-broad init gating breaks ASUS apps or Entware startup. | Do not gate ASUS ipkg apps or `rc.unslung` externally; keep curated services manager-supervised; adoption tests. |
| USB Application change-storage can repoint `/opt`. | Store storage identity; refuse auto-start on change; use a sibling manager root or patch `app_switch.sh`/`app_remove.sh`; test. |
| JFFS exhaustion. | Preflight, 12 MiB floor, dynamic index+revocation budget, quotas, rotation, fail closed. |
| HTTP auth/CSRF integration. | Source-owned token, `httpd.c` changes, security review. |
| Firewall/DNS abuse. | Typed rules, reserved ports, private-zone DNS, validation, rollback. |
| Raw package root scripts. | Advanced mode, re-auth, explicit non-transactional warning, no auto-update. |
| Menu variants/UI4. | Default+ROG v1; separate follow-up for TUF/BUSINESS/UI4/GS. |
| ABI break after firmware upgrade. | Compatibility fingerprint and needs-review gate. |
| Estimates too low. | 6–9+ months; phase-0 gate; split 4a/4b. |
| Maintenance/support burden. | Small curated catalog, diagnostics, stable error codes, docs. |

## 19. Acceptance criteria

- Curated install/update/remove works from the WebUI on 3006 default and ROG.
- Advanced raw Entware install/remove/update works from the WebUI with explicit
  non-transactional warnings.
- Existing Entware/amtm installations are adopted without data loss.
- Existing amtm/Diversion/external services continue to start after adoption
  and firmware upgrade.
- No curated service starts before its manifest is verified.
- Manager release directories remain root-owned and read-only after USB mount.
- External packages are never automatically removed or updated.
- Manager state loss never deletes external packages or data.
- USB Application change-storage is detected; add-ons do not auto-start from a
  new empty storage root, and old data is not silently treated as gone.
- Every curated artifact is signature- and SHA-256-verified before execution.
- Installed files are verified before auto-start; setuid/capabilities are
  rejected or stripped.
- Raw/shared opkg operations refuse to run with a world-writable package
  database or lock.
- No mutation endpoint accepts shell commands, paths, or arbitrary URLs from
  the browser.
- No third-party HTML/JS executes in the router origin.
- A failed curated install either rolls back the add-on/config or enters a
  documented recovery state; shared/raw changes are reported honestly.
- A revoked add-on is blocked on the next signed revocation refresh.
- Common failures are recoverable from the WebUI; manager-down and
  catastrophic rollback failures provide diagnostics and CLI instructions.
- Support can diagnose a failed install from an exported bundle without
  asking for the admin password.

## 20. Open decisions

1. **Owner and staffing** — named owner, security reviewer, and key custodian.
2. **Catalog ownership** — confirm the separate `asuswrt-merlin-addons`
   repository and its maintainers.
3. **Signing custody** — offline root/release keys; confirm hardware and
   ceremony.
4. **Artifact hosting** — GitHub Releases, object storage, or CDN; confirm
   redirect allowlist and cost.
5. **3004 timing** — separate plan after 3006 stable; confirm target models and
   UI variants.
6. **Manager storage root** — sibling directory on the Entware mount, or
   `/opt/addons` with `app_switch.sh`/`app_remove.sh` preservation. Phase 0
   must pick one and test USB Application change-storage.

Menu placement, raw-mode visibility, the transaction guarantee boundary,
v1 DNS private-zone scope, external init-script pass-through, and the v1 UI
scope are decided in this document. The exact curated dependency model (A or
B) remains a phase-0 gate. The gate tasks, evidence, and decision register are
in [phase-0-plan.md](phase-0-plan.md).

## 21. References

- [Phase 0 execution plan](phase-0-plan.md)
- [WebUI specification](webui-spec.md)
- [Catalog schema](catalog-schema.md)
- [Architecture overview](../ARCHITECTURE.md)
- [Router component catalog](../router-components.md)
- [RC service catalog](../rc-services.md)
- [Software Center architecture diagram](../diagrams/addons/software-center-architecture.mmd)
- [Install transaction diagram](../diagrams/addons/install-transaction.mmd)
- [USB start gate diagram](../diagrams/addons/usb-start-gate.mmd)
