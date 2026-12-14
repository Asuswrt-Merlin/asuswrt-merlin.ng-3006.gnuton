# Phase 0 execution plan (3006)

| | |
|---|---|
| **Status** | Proposed execution plan for the phase-0 gates. Documentation only; this is not implementation authorization. |
| **Parent design** | [Secure Software Center](secure-software-center.md) |
| **Scope** | Close, narrow, or explicitly change gates 1–8 before any daemon or WebUI implementation starts. |
| **Applies to** | 3006 default and ROG UI; 3004 has its own plan after 3006 stabilizes. |
| **Last updated** | 2026-12-04 |

## 1. Purpose

The parent design is intentionally gated. Phase 0 is the only authorized work
until the gates in [section 15.1 of the main design](secure-software-center.md#151-phase-0-gates)
close. This document turns those gates into work packages with:

- a single question each gate must answer;
- concrete tasks and evidence;
- exit criteria and abort/change triggers;
- dependencies and a realistic parallel sequence;
- a decision register for the choices that must be recorded, not improvised.

Phase 0 is **not** a prototype release. Spike code, test harnesses, and
experimental patches may live in scratch branches or worktrees, but no
`addon-managerd`, `addons.cgi`, ASP page, catalog client, firewall/DNS hook, or
schema implementation is merged to this repository until the go/no-go review
in section 7 passes.

## 2. What phase 0 must prove

Phase 0 must answer one question per gate:

| Gate | Question |
|---|---|
| **G1 Package transaction** | Can curated add-ons be installed, updated, and rolled back with an honest guarantee on real hardware, and which dependency model is allowed? |
| **G2 Bootstrap and adoption** | Can Entware be installed or adopted from a signed, pinned bootstrap without breaking existing amtm/Diversion installations? |
| **G3 HTTP/UI integration** | Can the existing authenticated `httpd` safely carry typed JSON mutations, CSRF, status codes, menus, and read-only hooks without a shell or relying on prebuilt-object internals? |
| **G4 Hosting, signing, and state loss** | Can indexes, artifacts, revocations, and key rotations be published and verified with an operationally credible key ceremony, including JFFS-reset replay? |
| **G5 amtm concurrency** | Can the manager and amtm/opkg coexist without corrupting the package database or deadlocking? |
| **G6 USB trust and start path** | Can storage be validated and add-ons verified before auto-start, without breaking ASUS apps or adopted Entware services, or inheriting the app framework’s permissions? |
| **G7 Firewall and DNS** | Can typed firewall/DNS objects be applied, reapplied, and rolled back without exposing the router or hijacking public names? |
| **G8 JFFS and state durability** | Can state, journals, catalogs, logs, and icons survive power loss, corruption, and space pressure without destructive defaults? |

## 3. Entry criteria

Phase 0 starts only when:

- the design PR is accepted as the working baseline, even if individual
  decisions remain open;
- a named owner, security reviewer, and key custodian are recorded in the
  tracking issue;
- at least one GT-BE98 (default and ROG images) and one RT-BE58U/RT-BE82U-class
  device are available for destructive testing;
- an ext4 USB drive and a second drive for adoption/change-storage tests are
  available;
- a scratch worktree and test network are available; test devices are not
  production routers;
- the catalog/signing repository skeleton exists, with no production keys in
  CI and no artifacts committed to Git;
- the reviewer has accepted the phase-0 evidence format in section 7.

## 4. Work packages

### G1 — Package transaction spike

**Question:** Which curated dependency model is allowed, and what exactly can
be rolled back?

**Tasks:**

1. Build a disposable ext4 Entware installation on a test router.
2. Record the exact opkg lock path, lock primitive, and lock lifetime for
   `opkg update`, `opkg install`, `opkg remove`, and a maintainer script that
   invokes opkg recursively. Record the ownership/modes of
   `/opt/lib/opkg/status` and the lock after `app_base_link.sh` runs.
3. Prove or reject Model A:
   - versioned release directory;
   - private dependencies linked with `RPATH` or an explicit
     `LD_LIBRARY_PATH`;
   - atomic `current/<id>` switch;
   - rollback of release and declared config;
   - no shared opkg mutation.
4. Prove or reject Model B:
   - verified local `.ipk` install with no `src/gz` feed;
   - package-database snapshot;
   - add-on release rollback without claiming shared-dependency rollback;
   - post-install file-list reconciliation, including reviewed
     maintainer-script-created paths.
5. Fault injection:
   - maintainer script returns non-zero;
   - power loss during extract, postinst, and rollback;
   - disk full and inode exhaustion;
   - stale opkg lock;
   - concurrent amtm invocation;
   - USB removal during apply.
6. Measure install/update/rollback time and peak disk use for a representative
   bundle and a shared-dependency update.

**Evidence:** a decision record (Model A or B), a lock-protocol note, a
fault-injection matrix with observed outcomes, and the exact rollback boundary.

**Exit criteria:** one model is proven on hardware; the opkg lock protocol is
proven without self-deadlock and with trusted database/lock ownership; every
failure ends in a documented state (`rolled_back`, `failed`, `interrupted`, or
`manual_recovery`); no claim exceeds what the test observed.

**Abort/change trigger:** if neither model can guarantee a safe curated rollback
without breaking shared packages, the design must narrow the curated feature to
self-contained bundles only, or pause curated installs.

### G2 — Signed bootstrap and adoption spike

**Question:** Can a signed bootstrap create or adopt Entware without breaking
existing installations?

**Tasks:**

1. Build a Merlin-controlled bootstrap with transitive pins and a detached
   signature; verify it before execution.
2. Test `ntp_ready` gating and clock-skew failure.
3. Detect existing Entware, amtm, Diversion, and ASUS Download Master using all
   documented indicators.
4. Adopt an existing installation without reinstall, and classify every
   package as external/unknown.
5. Test ext4 new setup, ext3 adoption with warning, and rejection of
   vfat/exFAT/NTFS/read-only/network storage.
6. Test change-storage behavior, including shared and external packages that
   are intentionally not copied, and USB Application `app_switch.sh`
   change-storage that repoints `/opt` and creates an empty ASUS app folder.
   Prove storage identity mismatch detection and no data loss.
7. Verify GPL/source-offer compliance for redistributed binaries.
8. Record the mount and startup order:
   `start_services` → USB mount → storage/ownership gate → `.asusrouter` →
   `app_base_link.sh` → ASUS `app_init_run.sh` → manager storage-ready hook →
   user `post-mount` → Entware `rc.unslung`/lazy startup.
9. Test a pre-existing `post-mount` user script, a pre-existing
   `.asusrouter`/ASUS app installation, and a pre-existing Entware
   `rc.unslung`/user startup path.

**Evidence:** bootstrap artifact and signature verification log, adoption
matrix, Download Master detection log, storage-change report, and GPL checklist.

**Exit criteria:** a new install and an adopted install both reach `ready`;
ASUS ipkg apps and adopted Entware `rc.unslung` services still start; no package
or data is deleted by adoption; the start order is proven on hardware.

**Abort/change trigger:** if adoption cannot preserve external startup behavior,
the design must make adoption read-only or require an explicit per-script
migration.

### G3 — HTTP/UI integration spike

**Question:** Can the existing `httpd` carry the Add-ons API and UI without
relying on prebuilt `web_hook.o` behavior or unsafe generic POST handling?

**Tasks:**

1. Capture `Origin`, `Sec-Fetch-Site`, `X-Addons-CSRF`, and `Content-Type` in
   `httpd.c`.
2. Prove the prebuilt `auth_check` interaction and the dedicated CSRF/session
   token binding.
3. Add a JSON input handler and a response helper that selects status before
   `send_headers()`; prove `400`, `403`, `409`, `413`, `429`, and `500`.
4. Prove `no-store` on read hooks, login-page detection during polling, CSP on
   new pages, and the icon/log CGI paths.
5. Prove the five ASP paths and menu injection on GT-BE98 default and ROG.
6. Prove `RTCONFIG_ADDONS`, the runtime `addons_enable` switch, and the
   model/UI allowlist hide direct routes as well as the menu.
7. Prove HTTP read-only behavior and HTTPS-only mutation/re-auth.
8. Add a minimal `addons_support` flag and `menu_Addons` exclusion without
   editing `www/require/modules/menuTree.js`.

**Evidence:** a scratch patch and a request/response matrix, including
cross-origin, wrong content type, missing token, expired session, and HTTP
mutation attempts.

**Exit criteria:** the API works through the real `httpd` dispatch; no mutation
is accepted over HTTP; no arbitrary command, path, or URL is accepted; the menu
appears only on supported default/ROG builds.

**Abort/change trigger:** if the prebuilt auth path cannot expose enough state
for a safe CSRF binding, the design must add a source-owned session layer or
restrict mutations to a separate authenticated local endpoint.

### G4 — Hosting, signing, and state-loss operations

**Question:** Can the catalog be hosted, signed, rotated, and revoked with an
operational process that survives state loss honestly?

**Tasks:**

1. Choose artifact hosting (GitHub Releases, object storage, or CDN) and the
   redirect allowlist.
2. Define the key ceremony: offline root, release keys, roles, custody,
   backup, and incident response.
3. Produce a signed test index, artifact, revocation feed, and key-rotation
   record; verify them with the intended C/libcrypto verifier.
4. Prove per-line/per-channel serials, expiry, clock gating, dual-signing during
   rotation, and revocation severity behavior.
5. Run adversarial JFFS-reset/replay drills for index, key-rotation, and
   revocation state; document the unavoidable replay window.
6. Define the catalog review checklist and SBOM/license/vulnerability gates.
7. Define the serial-reset/epoch decision or explicitly state that none exists
   in schema 1.

**Evidence:** signed test vectors, verification log, rotation/revocation drill
report, hosting decision, key ceremony, and incident runbook.

**Exit criteria:** a test device accepts only correctly signed, unexpired,
non-revoked, non-rolled-back documents; state loss is detected and requires
re-anchor; no production key is in CI; the operational owner is named.

**Abort/change trigger:** if key custody or hosting cannot be staffed, the
catalog launches with a smaller curated set or remains a design.

### G5 — amtm concurrency protocol

**Question:** Can amtm and the manager share opkg safely?

**Tasks:**

1. Inspect the shipped amtm wrapper and the opkg lock behavior.
2. Decide: patch amtm to honor the manager lock, or explicitly narrow the
   guarantee to “do not run amtm and the Add-ons manager concurrently”.
3. If patching, define how the patch survives an upstream amtm update.
4. Test concurrent install/update/remove, stale locks, interrupted amtm, and a
   user running opkg from SSH.
5. Define the UI warning and `E_BUSY` behavior when opkg is busy.

**Evidence:** a lock protocol note, a patch or a documented non-concurrency
decision, and a concurrency test log.

**Exit criteria:** no test corrupts the package database; lock ordering is
documented; the UI does not promise safety the manager cannot enforce.

### G6 — USB trust and start path spike

**Question:** Can storage and installed files be trusted before auto-start,
without breaking ASUS apps or adopted Entware services, or inheriting unsafe
permissions?

**Tasks:**

1. Validate the mount through the real mount table; resolve the `/opt` symlink
   chain once and verify device, mount point, filesystem, ownership, and
   writability. Record the storage identity (device/UUID, filesystem, mount) in
   state and compare it at every mount.
2. Prove `nosuid,nodev` behavior on the actual mount; do not claim protection
   that is not enforced.
3. Prove manifest verification before `current/<id>` switch and before
   auto-start, including owner/mode and symlink targets.
4. Prove rollback-target verification and backup integrity.
5. Test setuid/setgid/capability/device-node/FIFO/symlink-escape rejection.
6. Test the start path:
   - storage/ownership gate before `.asusrouter`;
   - curated services not started by `app_init_run.sh` or `rc.unslung`;
   - ASUS ipkg apps still start via `app_init_run.sh`;
   - adopted Entware services still start via `rc.unslung`/user scripts;
   - post-mount ownership re-assert;
   - curated services start only after verification;
   - unmount stops curated services before `stop_app()` and `umount()`.
7. Test `app_base_link.sh` behavior: it currently recursively `chmod 777`s and
   `chown`s the Entware root to `$http_username:root` (the configured admin
   user, default `admin`) on non-fuseblk filesystems. Prove a patch or
   re-assert that keeps the manager root (or `/opt/addons` if kept) root-owned
   and read-only to service UIDs, and that protects `/opt/lib/opkg` and
   `/opt/etc/init.d` from world-writable modes. If opkg database/lock ownership
   cannot be trusted, raw/shared opkg operations must be refused.
8. Test a USB yank during browse, install, service start, and rollback.
9. Test a curated bundle that tries to install `/opt/etc/init.d/S*`; it must be
   rejected. Test a raw package that declares `S*` in its file list; it must be
   blocked in v1 because `rc.unslung` would start it. Also test a maintainer
   script that creates `S*` after install; the design must not claim this is a
   hard boundary, and phase 0 decides whether a post-install scan/quarantine is
   feasible.
10. Review `run_app_script()`/`app_init_run.sh` argument handling. No
    browser-supplied name reaches `doSystem()` or `sh`; use argv/exec or strict
    validation where the manager touches this path.

**Evidence:** a start-path sequence diagram, ownership/permission test log,
manifest verification matrix, USB-yank report, and a patch/re-assert prototype.

**Exit criteria:** no curated service starts before verification; ASUS ipkg
apps and adopted Entware services still start; manager releases are not
world-writable after mount; opkg database/lock ownership is verified or raw
operations are refused; a tampered release or manifest does not execute; the
unmount path stops curated services before the filesystem disappears.

**Abort/change trigger:** if the app framework cannot be patched without
breaking existing packages, the manager must store curated releases outside the
app framework’s recursive ownership path or refuse auto-start for affected
add-ons.

### G7 — Firewall and DNS integration spike

**Question:** Can typed rules be applied and rolled back safely across firmware
firewall/DNS regeneration?

**Tasks:**

1. Derive the reserved-port set from firmware state and prove conflict
   rejection, including forwarding to the router’s own LAN address.
2. Prove `lan_host` validation (literal LAN address or `{{router.lan_ip}}`).
3. Prove the global `allow_wan_exposure` setting, per-add-on WAN consent, and
   the refusal path when either is missing.
4. Prove IPv4/IPv6 behavior and the v1 primary-WAN-only scope.
5. Add a manager-owned `conf-dir` include after `use_custom_config()` and
   `run_postconf()`, or to every router/AP/SDN generator; prove
   `dnsmasq --test`, atomic rename, reload, and rollback. Test with a custom
   `/jffs/configs/dnsmasq.conf` and `dnsmasq.postconf` present.
6. Prove DNS private-zone policy. v1 accepts only `.lan`, `.local`, and
   `.home.arpa`; public suffixes and delegated public domains are a follow-up.
7. Prove `dns.record` permission binding for name, type, value, and TTL, and
   `dns.upstream` binding for the exact domain and upstream.
8. Reapply rules after `firewall-start`/`nat-start`, dnsmasq regeneration, and a
   firewall restart.

**Evidence:** a rule matrix, reserved-port list, dnsmasq include patch, and a
failure/rollback log.

**Exit criteria:** no arbitrary iptables or dnsmasq text is accepted; WAN is
denied unless every gate is satisfied; DNS names outside the v1 private zones
are rejected; the include survives custom-config/postconf/AP/SDN paths or v1 is
explicitly router-mode-only; a failed apply restores the previous state.

### G8 — JFFS and state durability spike

**Question:** Can state and logs survive power loss, corruption, and space
pressure without destructive defaults?

**Tasks:**

1. Measure real JFFS free space, block size, write behavior, and fsync
   behavior.
2. Validate the free-space budget:
   - warn below 16 MiB free;
   - block destructive operations below 12 MiB free;
   - require `2 * new_index_size + 2 * revocation_size + 2 MiB` headroom
     before writing a catalog update.
3. Prove the old-plus-new index write with a 4 MiB index and a 1 MiB
   revocation feed.
4. Prove the state commit order: staged manifest → fsync → rename manifest →
   rename installed record → append journal commit. Recover from a crash after
   each step.
5. Prove journal checksums and recovery on JFFS2 without relying on directory
   fsync.
6. Prove state corruption handling: fail closed, preserve files, export, repair,
   and reset.
7. Prove reset behavior: stop services, remove or report manager-owned
   firewall/DNS rules, clear state, and require re-adoption. Never delete
   packages or data.
8. Prove audit/job log rotation and icon-cache quota.
9. Test power loss during state write, catalog write, and log rotation.

**Evidence:** a budget calculator, fault-injection matrix, recovery report, and
reset drill.

**Exit criteria:** no uncommitted release auto-starts; no destructive default on
corruption; reset leaves no unreported orphaned rules; the budget covers the
maximum signed documents.

## 5. Sequencing

Estimates are engineering effort, not calendar promises. Gates overlap only
where the dependency graph permits.

| Week | Track A | Track B | Track C |
|---|---|---|---|
| 1 | G1 setup and lock protocol | G6 mount/start-path instrumentation | G8 budget and fault harness |
| 2 | G1 Model A/B proof | G6 ownership/manifest proof | G2 bootstrap build |
| 3 | G1 fault injection | G6 external-service regression | G2 adoption matrix |
| 4 | G4 key ceremony and test vectors | G3 HTTP/CSRF spike | G5 amtm lock decision |
| 5 | G4 rotation/revocation drills | G3 menu/UI/status code matrix | G7 firewall/DNS spike |
| 6 | Cross-gate integration | G7 DNS include/rollback | G8 reset/state-loss drills |
| 7 | Go/no-go evidence review | Design changes if a gate fails | Implementation authorization issue |

Parallelism rules:

- G1 decides the dependency model; do not start curated transaction
  implementation before G1.
- G3 can start once G1’s request/transaction shape is stable; it does not need
  the final dependency model.
- G4 can run in parallel with G1/G6; it does not depend on router code.
- G6 and G8 share the fault-injection harness; run them together where possible.
- G7 can start after G3’s response shape and G6’s start path are stable.

## 6. Decision register

Every decision is recorded in the tracking issue with owner, date, evidence, and
affected documents. A decision that is not recorded is not a decision.

| ID | Decision | Owner | Needed by | Status |
|---|---|---|---|---|
| D1 | Curated dependency model A or B | Phase-0 owner | G1 exit | Open |
| D2 | Canonical JSON profile or RFC 8785 JCS | Catalog owner | G4 | Open |
| D3 | Serial reset/epoch after catastrophic catalog loss | Catalog owner | G4 | Open |
| D4 | Publisher delegation: Merlin-only or verified-publisher signing | Security owner | G4 | Open |
| D5 | External package baseline manifest without reinstall | Manager owner | G1/G2 | Open |
| D6 | Catalog translation owner and per-field/per-card English tag | Product owner | G3 | Open |
| D7 | Artifact host/CDN and redirect allowlist | Operations owner | G4 | Open |
| D8 | Root/release key custody and ceremony | Security owner | G4 | Open |
| D9 | v1 DNS scope: private zones only or delegated public domains | Security owner | G7 | Decided: private-only; public delegation is a follow-up |
| D10 | External init-script policy: legacy pass-through or explicit adoption | Manager owner | G6 | Decided: legacy pass-through; curated services stay supervised |
| D11 | amtm lock patch or documented non-concurrency | Manager owner | G5 | Open |
| D12 | Named overall owner, security reviewer, key custodian | Project owner | Entry | Open |
| D13 | Manager storage root: sibling dir vs `/opt/addons` + `app_switch.sh` patch | Manager owner | G2/G6 | Open |

Decided in the parent design and not reopened here: 3006 default+ROG first,
curated+advanced raw scope, no third-party UI in the router origin, five ASP
tabs, HTTPS-only mutations, no automatic raw updates, and 3004 as a separate
backport.

## 7. Evidence, review, and go/no-go

Each gate produces:

- a short decision record (one page) linked from the tracking issue;
- raw test logs or command output, with secrets removed;
- a test matrix row for every claimed behavior;
- the exact code/commit used for the spike;
- known limitations and the UI copy that must disclose them.

Review protocol:

1. The gate owner presents evidence to the security reviewer and the design
   owner.
2. The reviewer checks the claim against the observed output, not the design
   text.
3. Any failed claim becomes a design change or a documented limitation.
4. No gate is closed by a green build alone.

Go/no-go review passes only when:

- all eight gates have a recorded outcome;
- every failed gate has an accepted design change or a documented limitation
  that the UI can state honestly;
- the security reviewer signs off on the start path, signing, authorization,
  firewall/DNS, and state-loss story;
- the key custodian and artifact host are named and the ceremony has been
  rehearsed;
- the test matrix from the main design has named hardware and owners;
- the implementation authorization issue is opened explicitly.

A green phase-0 review authorizes implementation planning, not an automatic
merge of spike code.

## 8. Source-verified integration map

This is a desk review against commit `27bc19ba60` on 2026-12-04. Paths and
function names are evidence for the review, not permanent references.

| Area | Current behavior | Required phase-0 change | Gate |
|---|---|---|---|
| Boot order | `rc/init.c` calls `start_services()` before `start_usb()`. | Start the manager degraded during `start_services`; do not assume `/opt`. | G2, G6 |
| Mount order | `rc/usb.c` runs `.asusrouter` before `run_custom_script("post-mount")`. `.asusrouter` calls `app_base_link.sh` and `app_init_run.sh` (ASUS ipkg apps). | Add a storage/ownership gate **before** `.asusrouter`; post-mount is a second notification; curated services are manager-started. | G6 |
| Unmount order | `rc/usb.c` calls `stop_app()` before `run_custom_script("unmount")`. | Stop curated services before `stop_app()` and before `umount()`. | G6 |
| App permissions | `app_base_link.sh` recursively `chmod 777` and `chown`s the Entware root to the configured admin user (default `admin`):root on non-fuseblk filesystems, including `/opt/lib/opkg` and `/opt/etc/init.d`. | Patch it to skip/protect manager and opkg paths, or re-assert ownership after mount and verify before start/opkg. | G6 |
| Storage root | `/opt` is a symlink to `/tmp/opt`, which points at `$mount/$apps_install_folder`; `/opt/addons` is inside the ASUS app folder. `app_switch.sh` creates a new empty app folder without copying `/opt/addons`. | Use a sibling manager root or patch `app_switch.sh`/`app_remove.sh`; store storage identity and refuse auto-start on mismatch. | G2, G6 |
| App scripts | `app_init_run.sh` scans all `/opt/etc/init.d/S*` but only starts ASUS ipkg apps with an `Enabled` control; normal Entware/opkg services use `rc.unslung`/user startup scripts. | Curated services must not be registered there; raw packages declaring `S*` are blocked; ASUS apps and adopted Entware services keep their paths. | G2, G6 |
| HTTP dispatch | `httpd.c` calls `handler->input` before `send_headers()`, then `handler->output`; status is sent before output. | Add a response helper that selects status before `send_headers()`; prove custom input/output. | G3 |
| Auth | `httpd.c` calls prebuilt `auth_check`; `httpd/Makefile` links `prebuild/web_hook.o` when no source exists. | Do not modify `web_hook.o`; add source-owned CSRF/session handling. | G3 |
| Menus | `www/Makefile` replaces `modules/menuTree.js` with the selected variant; `state.js` compares `current_url` exactly. | Add the block to `menuTree.js` and `menuTree_ROG.js`; add `addons_support`/`menu_Addons` exclusion; no new detail ASP. | G3 |
| Dictionary | `www/Makefile` runs `LnxDictPrep` or `gendict.pl`; keys/values live in `www/EN.dict` and locale `*.dict`; `dictctrl.txt`/`HdrMapping.txt` are model/language configuration. | Add keys to `EN.dict` and locale dictionaries; update `dictctrl.txt`/`HdrMapping.txt` only for model/language changes. | G3 |
| DNS | `rc/services.c` writes `/etc/dnsmasq.conf`, then `append_custom_config`, `use_custom_config` (which can copy `/jffs/configs/dnsmasq.conf` over it), and `run_postconf`; AP and per-SDN configs are separate. | Append the manager include after custom-config/postconf and cover AP/SDN, or restrict v1 DNS to router mode; validate with `dnsmasq --test`. | G7 |
| Firewall/NAT | `rc/firewall.c` and `rc/services.c` run app and custom firewall/NAT scripts. | Add manager hooks after the firmware rules are rebuilt; reapply idempotently. | G7 |
| Trusted keys | `rom/Makefile` archives `rom` and `bin` into `$(INSTALLDIR)`, so `rom/rom/addons/trusted-keys/` lands under `/rom/addons/trusted-keys/`; `rom/addons/` is not the read-only path. | Ship keys under `rom/rom/addons/trusted-keys/` or an explicit install rule. | G4 |
| amtm | `release/src/router/others/amtm` checks `nvram get ntp_ready`; no manager lock support is visible. | Patch or narrow the concurrency guarantee; test concurrent amtm/opkg. | G5 |

## 9. Review findings that changed this revision

These are the evidence-backed findings from the desk review. They are reflected
in the parent design, WebUI specification, and catalog schema.

| ID | Finding | Severity | Required correction |
|---|---|---|---|
| F1 | A post-mount-only hook is too late: `.asusrouter` runs `app_base_link.sh` and ASUS apps before `run_custom_script("post-mount")`; curated services are manager-started, while adopted Entware services use `rc.unslung`/user scripts. | High | Add a storage/ownership gate before `.asusrouter`; stop curated services before unmount; decide whether to gate or scope out the `rc.unslung`/user path. |
| F2 | `app_init_run.sh` is the ASUS ipkg path, not the normal Entware/opkg start path; Entware services start through `rc.unslung`/user scripts. The earlier design confused them. | High | Gate/detect the actual `rc.unslung`/user path or scope it out; ASUS apps and adopted Entware services keep their paths; curated services stay supervised. |
| F3 | `app_base_link.sh` recursively makes the entire Entware root world-writable and admin-owned on ext4, including the opkg database and init scripts. | High | Patch or re-assert ownership for `/opt/addons`, `/opt/lib/opkg`, and `/opt/etc/init.d`; verify before start/opkg or refuse raw operations. |
| F4 | The 4 MiB JFFS block floor cannot cover old+new 4 MiB indexes plus revocation and state. | Medium | Use the 12 MiB floor and the dynamic `2 * index + 2 * revocation + 2 MiB` formula. |
| F5 | `O_NOFOLLOW` applied to `/opt` would reject the symlink chain. | Medium | Resolve `/opt` once, then use `openat`/`O_NOFOLLOW` below the validated root. |
| F6 | Private-bundle dependency entries use a single `embedded_path` for a multi-file `.ipk`; shared `.ipk` signatures are unspecified. | Medium | Use a bundle directory plus a file list; require artifact signatures for verified/community dependencies. |
| F7 | Community artifacts are called “Signed” but artifact signatures were optional. | Medium | Require artifact signatures for `verified` and `community`; stable is verified-only. |
| F8 | The config schema types lack enum values, string/secret bounds, key rules, and secret storage rules. | Medium | Add type-specific validation and write-only secret handling. |
| F9 | DNS record permissions do not bind value/TTL, and public-domain delegation has no settings key. | Medium | Bind value/TTL in the permission; make v1 private-zone-only and defer public delegation. |
| F10 | State reset can leave manager-owned firewall/DNS rules orphaned, and cross-filesystem commit order was implicit. | Medium | Define the commit order and make reset remove or report owned rules before clearing state. |
| F11 | A manager dnsmasq include inserted before `use_custom_config()` can be overwritten; AP and per-SDN configs are separate generators. | Medium/High | Append after custom-config/postconf and cover AP/SDN, or restrict v1 DNS to router mode. |
| F12 | The dictionary instruction pointed at `dictctrl.txt`/`HdrMapping.txt`, which are model/language configuration, not key sources. | Medium | Add keys to `www/EN.dict` and locale dictionaries; update the config files only for model/language changes. |
| F13 | The complete catalog example used `config_schema.restart`, but §6.2 did not define it while unknown fields are rejected. | Medium | Define `required`/`restart` as common config fields. |
| F14 | The `addon_id` and `version` regexes did not enforce the stated length/label bounds. | Low/Medium | Add explicit post-regex length and label checks. |
| F15 | `/opt/addons` is inside the ASUS app folder; USB Application `app_switch.sh` change-storage can create a new empty folder and orphan manager data. | High | Use a sibling manager root or patch `app_switch.sh`/`app_remove.sh`; store storage identity and refuse auto-start on mismatch. |

## 10. Test harness and hardware

Minimum hardware:

- one GT-BE98 running the default UI;
- one GT-BE98 running the ROG UI;
- one RT-BE58U, RT-BE82U, or RT-BE82M for the second architecture/model path;
- two ext4 USB drives (one for install/adoption, one for change-storage);
- one vfat/exFAT/NTFS drive for rejection tests;
- a managed power switch or serial console for power-loss tests;
- a test network with no production credentials or private keys.

Harness:

- a signed test catalog with a fixed serial and a disposable release key;
- a build of the manager with fault-injection points behind a test flag;
- a script that captures `dmesg`, `logread`, mount state, file hashes, and
  service state before/after each scenario;
- a redaction pass before attaching logs to an issue.

No production root key, release key, admin password, Wi-Fi key, or session
token is stored in the test harness or committed to the repository.

## 11. Out of scope

- Implementing `addon-managerd`, `addons.cgi`, the ASP/JS UI, or firewall/DNS
  hooks in this repository before the go/no-go review.
- Creating the production catalog repository, generating production keys, or
  publishing real artifacts.
- 3004 backport work.
- TUF/BUSINESS/UI4/GS menu variants.
- Replacing amtm or Entware.
- Koolshare compatibility, Docker, kernel-module add-ons, or third-party
  HTML/JS in the router origin.

## 12. References

- [Secure Software Center design](secure-software-center.md)
- [WebUI specification](webui-spec.md)
- [Catalog schema](catalog-schema.md)
- [USB start gate diagram](../diagrams/addons/usb-start-gate.mmd)
- [Software Center architecture](../diagrams/addons/software-center-architecture.mmd)
- [Install transaction state machine](../diagrams/addons/install-transaction.mmd)
- [Architecture overview](../ARCHITECTURE.md)
- [RC service catalog](../rc-services.md)
- [Router component catalog](../router-components.md)
- [Tracking issue #52](https://github.com/Asuswrt-Merlin/asuswrt-merlin.ng-3006.gnuton/issues/52)
