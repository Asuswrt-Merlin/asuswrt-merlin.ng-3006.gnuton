# Add-ons implementation plan (3006 v1)

| | |
|---|---|
| **Status** | V1 implemented on this branch. Host/ASan, Python, cross-language, WebUI, contract, and rc tests pass; GitHub Actions image builds pass for all five default/ROG targets. Hardware-only gaps are listed in §8. |
| **Branch** | `feat/addons-software-center` |
| **Design** | [Secure Software Center](secure-software-center.md) |
| **Wire contract** | [API contract](api-contract.md) |
| **Phase-0 plan** | [phase-0-plan.md](phase-0-plan.md) |
| **Last updated** | 2026-12-04 |

## 1. What this implementation delivers

The v1 vertical slice:

- a single-threaded `addon-managerd` with a Unix-socket JSON API;
- an `addon-manager` CLI using the same client library;
- a source-owned `addons.cgi` HTTP adapter and read-only `appGet` hooks;
- five native WebUI tabs for default and ROG;
- signed catalog index parsing and Ed25519 verification;
- SHA-256 artifact verification and a limited safe tar extractor;
- curated install/update/remove/rollback with a journal and installed-file
  manifest;
- raw Entware install/remove through opkg with explicit non-transactional
  semantics;
- service start/stop/health supervision;
- typed firewall/DNS objects for the v1 subset;
- Entware adoption/repair/remove and storage-identity checks;
- tests that run without router hardware, plus hardware test procedures.

Hardware-only behaviour (real USB yank, real opkg maintainer scripts, real
firewall/DNS reload) is covered by integration tests on a router and is not
claimed as verified by host tests.

## 2. Architecture

```text
Browser
  -> ASP/JS pages
  -> appGet.cgi?hook=addons_*        (read-only state)
  -> addons.cgi                      (typed POST)
  -> libaddonsclient (Unix socket)
  -> addon-managerd
  -> state/journal, catalog, archive, opkg, service, firewall, DNS
```

The manager is the only component that mutates package/service/firewall/DNS
state. `addons.cgi` never executes a shell command. The Unix socket is root
owned, mode 0600, and checks `SO_PEERCRED` UID 0.

### 2.1 Socket protocol

One JSON object per line, UTF-8, max 64 KiB. Every request has:

```json
{"op":"status","request_id":"req-1"}
```

Every response has:

```json
{"ok":true,"request_id":"req-1","data":{}}
{"ok":false,"request_id":"req-1","error":{"code":"E_INVALID","message":"..."}}
```

Operations in v1:

```text
status
catalog.get
catalog.refresh
install
update
remove
rollback
start
stop
restart
job.get
job.cancel
settings.get
settings.set
entware.bootstrap
entware.adopt
entware.repair
entware.remove
advanced.enable
advanced.disable
diagnostics.export
reauth
gate
```

`gate` is the internal rc hook used before `.asusrouter`; it validates storage,
state identity, and manager ownership, and returns `allow`/`deny`. It is not
exposed through `addons.cgi`.

### 2.2 State

```text
/jffs/addons/.manager/
  state.json
  serial/<line>/<channel>.json
  installed/<id>.json
  installed/<id>.manifest
  jobs/<job-id>.json
  jobs/<job-id>.log
  audit.log
  keys/
  catalog/<line>/<channel>/index.json
  catalog/<line>/<channel>/revocations.json
  cache/icons/
```

The manager storage root is resolved from the validated Entware mount. The
implementation uses `<mount>/.merlin-addons/` first and keeps `/opt/addons` as
a compatibility symlink when possible. A storage-identity change disables
auto-start and requires adoption/change-storage.

### 2.3 Curated artifact

A curated artifact is a `.tar.gz` bundle with:

```text
addon.json
files/
hooks/          # optional
migrations/     # optional
```

`addon.json` is advisory; the signed index is authoritative. The extractor
rejects absolute paths, `..`, hardlinks, device nodes, FIFOs, setuid/setgid,
file capabilities, unsafe symlinks, duplicate paths, and PAX/GNU tricks.

## 3. File ownership

| Area | Files | Owner |
|---|---|---|
| Backend core | `release/src/router/addon-manager/**` | backend subagent |
| HTTP adapter | `release/src/router/httpd/web_addons.c`, `httpd.c`, `httpd.h`, `web.c`, `httpd/Makefile` | backend subagent |
| WebUI | `release/src/router/www/Apps_Addons*.asp`, `www/js/addons.js`, `www/css/addons.css`, menu trees, `www/EN.dict`, `www/state.js` | WebUI subagent |
| rc/boot | `release/src/router/rc/usb.c`, `services.c`, `firewall.c`, `rc.h`, `rom/apps_scripts/app_base_link.sh`, `app_init_run.sh` | integration subagent |
| Catalog tooling | `tools/addons/**` | catalog subagent |
| Tests | `tests/addons/**` | each owner, plus test subagent |
| Build wiring | `release/src/router/Makefile`, SDK config | backend subagent |

No subagent edits another owner's files. Shared contracts are in this document
and in `release/src/router/addon-manager/addon_manager.h`.

## 4. Milestones

### M1 — Catalog and verification

- Python schema validator for `catalog-schema.md`.
- C index parser and Ed25519/SHA-256 verification.
- Test vectors for valid/invalid/expired/rolled-back indexes.
- Artifact hash and signature verification.

### M2 — State, journal, and curated lifecycle

- Atomic state writes and journal recovery.
- Installed-file manifest with owner/mode/symlink targets.
- Install/update/remove/rollback state machine.
- Idempotency keys and bounded job queue.
- Safe tar extractor.

### M3 — Services, opkg, and raw mode

- Per-add-on numeric UID, `no_new_privs`, PID files, health checks, restart.
- opkg lock/database ownership checks.
- Raw install/remove from a verified local `.ipk`.
- Reverse-dependency protection for external packages.

### M4 — HTTP and WebUI

- `addons.cgi` JSON POST, CSRF, HTTPS-only mutations, status codes.
- `appGet` read hooks and `addons_state`.
- Five ASP tabs, shared JS/CSS, menu trees, default/ROG.
- Settings, consent, activity, recovery, diagnostics.

### M5 — Firewall, DNS, storage

- Typed rule application with reserved-port checks.
- dnsmasq include after custom-config/postconf; AP/SDN or router-only.
- Storage identity and USB Application change-storage detection.
- Entware bootstrap/adopt/repair/remove.

### M6 — Integration and tests

- Host unit tests for all non-hardware logic.
- Cross-language catalog test: Python-signed index must verify in the C daemon.
- Static WebUI tests.
- Shell integration tests with a fake opkg/service.
- Router test checklist and a dry-run install script.
- Documentation update.

## 5. Test strategy

Host tests run with:

```sh
python3 -m unittest discover -s tests/addons -v
```

C host tests build with `gcc` and the host shim:

```sh
make -C release/src/router/addon-manager host-test
```

Router tests are documented in `tests/addons/router/README.md` and require a
GT-BE98/RT-BE58U-class device with a disposable ext4 USB drive.

## 6. Conformance rules

- No mutation endpoint accepts shell commands, paths, or arbitrary URLs.
- Every curated artifact is signature- and SHA-256-verified before extraction.
- Installed files are verified before auto-start.
- Raw mode is advanced, re-auth gated, and never described as rollbackable.
- Curated services stay out of `/opt/etc/init.d`; ASUS ipkg apps and adopted
  Entware `rc.unslung` services keep their own paths.
- The manager never edits `/jffs/scripts/firewall-start`, `nat-start`, or
  `dnsmasq.postconf`.

## 7. Out of scope for this branch

- Production key ceremony and real catalog hosting.
- 3004 backport.
- TUF/BUSINESS/UI4/GS menu variants.
- Kernel-module add-ons.
- Third-party HTML/JS in the router origin.

## 8. Implementation status

The v1 vertical slice is implemented on `feat/addons-software-center`:

- signed catalog validation/signing tooling and C verification;
- addon-manager daemon/CLI with state, journal, recovery, manifests,
  per-version installed snapshots for metadata-correct rollback, curated
  install/update/remove/rollback, raw Entware mode, external management,
  pause/resume, reset, diagnostics, and reauth;
- root-only Unix socket and guarded HTTP adapter;
- native five-tab WebUI for default and ROG;
- storage/ownership gate, post-mount/stop hooks, firewall/NAT reapply, DNS
  include ordering, ownership enforcement and reload, and revocation action
  policy with rollback blocking;
- host, ASan, cross-language catalog, static WebUI, contract, and rc tests
  (237 Python tests plus the C host/ASan suite).

Still hardware-only or intentionally gated:

- activating a signed Entware bootstrap on a real `/opt` (verification is
  implemented; activation returns a hardware-gate error);
- real opkg maintainer scripts and installed-file reconciliation on a router;
- real iptables/dnsmasq reload and per-UID service spawning on a router;
- key-rotation record parsing (JSON key roles/validity are enforced; raw `.pub`
  keys remain role-less for compatibility);
- production key ceremony and artifact hosting;
- 3004 backport and non-default menu variants.

