# Host-side verification for web and backend code

- **Status:** updated with review decisions; hardware boundary and Tier 4a/4b split proposed for confirmation
- **Baseline:** `master` at `2763280f6e` (authoritative; includes PR #97 merge after
  `82167e4d03`/PR #86; AsusWrt-Merlin.ng 3006)
- **Scope:** `release/src/router/{httpd,www,rc,shared,nvram,libwebapi}`, their
  prebuilt objects, `tests/`, `tools/webui-preview/`, build wiring and CI.

This document has two separate parts. Part I defines problems, requirements and
open questions without prescribing solutions. Part II compares candidate
approaches and recommends one.

## Part I: Problem Definition

### Baseline

`master` tracks `tests/webui-theme/` and `tools/webui-preview/`. CI runs
`theme-checks` (`static,matrix,contract,docs`) on pull requests, non-ignored
branch pushes and manual dispatch, and `theme-preview` (`visual` and `preview`)
on pull requests. Architecture notes moved to the project website, so
`docs/` now holds Web UI theme documentation.

The PR document baseline is current `master` at `2763280f6e`, which includes
the PR #97 merge of `3006.102.10` after `82167e4d03` (PR #86, Merlin options
for RT-BE58U and RT-BE82 profiles). Update this baseline if the branch
rebases.

At `2763280f6e`, CI pins actions by commit SHA and the toolchain image by
digest, sets `persist-credentials: false` on checkout, fetches pull request
builds with `github.event.pull_request.head.sha`, and pushes the manifest with
a token URL.

The supported models are the GitHub Actions matrix entries: `gt-be98`
(default and ROG), `rt-be58u`, `rt-be82u` and `rt-be82m`.
`updates/manifest_3006.txt` lists `GT-BE98`, `RT-BE82U` and `RT-BE82M`;
`RT-BE58U` stays absent until a stable RT-BE58U default artifact is published
and the manifest job can advertise it. `RT-BE58U_V2` exists on the separate
model branch `3006.102.9_RT-BE58U_V2` and is outside this baseline.

### Supported model and UI matrix

The five GitHub Actions matrix entries are the supported build targets. The
source of truth is the workflow matrix plus
`release/src-rt/target.mak` and its SDK copy
`release/src-rt-5.04behnd.4916/target.mak`, `chip_profile.mak`,
`release/src/router/config_base`, model conditionals in the SDK and router
Makefiles, and target/sysdep profiles. Per-model `prebuild/**` directories,
`router-sysdep.<model>` trees/profiles copied over `router-sysdep` (including
internal symlinks), `www/sysdep/<model>/www` overlays and
`menuTree*.js` selection must agree with that resolved configuration.
`target.mak` carries Make variables such as `NOIPTV=n`; checks must resolve how
the Makefile maps them to `RTCONFIG_*` instead of pattern-matching variable
strings.

| Matrix entry | Model and UI | Resolved target facts | Overlay, UI and prebuilt notes |
| --- | --- | --- | --- |
| `gt-be98` default | `GT-BE98`, UI `default` | SDK `src-rt-5.04behnd.4916`, chip profile `6813`; `QUADBAND=y` (6G), `HAS_5G_2=y`, `HAS_6G_2=n`, `OPEN_NAT=y`, `CAPTIVE_PORTAL=y`, `ROG=y`, `ROG_UI=n`, `NETOOL=y`, `SDN_PRIORITY` unset, `GAME_MODE=y`, `UUPLUGIN=y`; `GEARUPPLUGIN`, `SECURE_BY_DEFAULT` and `MULTISERVICE_WAN` unset. Feature deltas: `uu_accel` and `gameMode` on; `gu_accel`, `secure_default`, `mswan` and `SDN_PRIORITY` off | Default UI with GT-BE98 overlays (`sysdep/GT-BE98/www`, QIS_V3, SITE_SURVEY, VPNC_V2, VPNS_V2, SDN, RWD_UI, `images/new` remap). Prebuilt dir `GT-BE98`; special rc objects `ledg.o` and `agg_brcm.o`; `uu_utils.o` selected for `UUPLUGIN=y`. |
| `gt-be98` `rog` | `GT-BE98`, UI `rog` | Same model, chip profile and base flags as default, with `ROG_UI=y` resolved to `RTCONFIG_ROG_UI=y` (workflow patches `ROG_UI=n` to `ROG_UI=y` in `target.mak` before `make gt-be98`), `OPEN_NAT=y` and `NETOOL=y`; `SDN_PRIORITY=y` resolves from `ROG_UI=y` plus `MTLANCFG=y` and `WIFI7=y`, while GT-BE98 default lacks `SDN_PRIORITY`. Feature deltas: adds `rog`/`ROG_UI` and `SDN_PRIORITY` over default; `uu_accel` and `gameMode` on; `gu_accel`, `secure_default` and `mswan` off | Adds `sysdep/FUNCTION/ROG_UI` and `css/ROG` overlays and `menuTree_ROG.js`. Shares the `GT-BE98` prebuilt object set, but compiled `httpd`/`rc` binaries and built `www` output differ from default because `RTCONFIG_ROG_UI` and `RTCONFIG_SDN_PRIORITY` change compiled code and www build; preview profile exposes `rog`/`ROG_UI` and needs `SDN_PRIORITY`, `gameMode` and `uu_accel` drift fixes. |
| `rt-be58u` | `RT-BE58U`, UI `default` | Chip profile `6765`, dualband; `MULTISERVICE_WAN=n`, `GEARUPPLUGIN=y`, `SMART_HOME_MASTER_UI=y`, `OPEN_NAT` unset, `GAME_MODE=n`, `UUPLUGIN=n`, `SECURE_BY_DEFAULT` and `SDN_PRIORITY` unset. Feature deltas: `gu_accel` on; `uu_accel`, `gameMode`, `SDN_PRIORITY`, `secure_default` and `mswan` off | `RT-BE58U` prebuilt dir and sysdep overlay; `uu_utils.o` selected for `GEARUPPLUGIN=y`; built with the #86 option fix. Absent from the manifest until a stable default artifact exists. |
| `rt-be82u` | `RT-BE82U`, UI `default` | Chip profile `6766`, dualband; `MULTISERVICE_WAN=y`, `OPEN_NAT=y`, `GAME_MODE=y`, `SMART_HOME_MASTER_UI=y`, `UUPLUGIN=n`, `GEARUPPLUGIN`, `SECURE_BY_DEFAULT` and `SDN_PRIORITY` unset. Feature deltas: `gameMode` and `mswan` on; `uu_accel`, `gu_accel`, `secure_default` and `SDN_PRIORITY` off | `RT-BE82U` prebuilt dir; special rc prebuilt `mswan-broadcom.o`; MULTISERVICE_WAN overlay and page; `uu_utils.o` not selected because neither `UUPLUGIN` nor `GEARUPPLUGIN` is enabled. |
| `rt-be82m` | `RT-BE82M`, UI `default` | Chip profile `6766`, dualband; Makefile sets `RTCONFIG_MXL_826XX=y` for `RT-BE82M`; `SECURE_BY_DEFAULT=y`, `NOIPTV=n` (no `RTCONFIG_NOIPTV`), `UUPLUGIN=y`, `OPEN_NAT=n`, `GAME_MODE=n`, `MULTISERVICE_WAN` unset, `GEARUPPLUGIN=y`, `SMART_HOME_MASTER_UI=y`, `SDN_PRIORITY` unset. Feature deltas: `uu_accel`, `gu_accel` and `secure_default` on; `gameMode`, `mswan`, `noiptv` and `SDN_PRIORITY` off | `RT-BE82M` prebuilt dir; special rc prebuilt `mxlmonitor.o`; shared MXL prebuilt objects `br_vlan.o`, `fid_vlan.o`, `hal_chipid.o`, `mxl_port_vlan.o`, `mxl_tag_vlan.o`; `uu_utils.o` selected for both `UUPLUGIN=y` and `GEARUPPLUGIN=y`; no MULTISERVICE_WAN overlay. |

#### Required model-specific checks

- **Tier 1 static and contract:** compare the workflow matrix, `target.mak`,
  `chip_profile.mak`, `config_base`, resolved `RTCONFIG_*` NVRAM defaults,
  `README*`, `AGENTS.md`, `updates/manifest_3006.txt`, preview profiles, each
  model's `prebuild/**` dirs, `router-sysdep.<model>` trees/profiles copied over
  `router-sysdep` (including internal symlinks), and `www/sysdep/<model>/www`
  overlays against the five rows. Reject `RT-BE58U_V2` as out
  of scope and require manifest coverage only for models with a stable default
  artifact. Check that referenced menuTree, sysdep and overlay paths exist per
  model.
- **Tier 2 host C:** compile or extract model-conditioned code with
  `-DGTBE98`, `-DRTBE58U`, `-DRTBE82U` and `-DRTBE82M` plus matching feature
  flags. Test defaults from `shared/defaults.c`, including `http_enable` for
  `SECURE_BY_DEFAULT`, `mr_mswan_idx` and WAN VLAN defaults for
  `MULTISERVICE_WAN`, `gearup_*`, `uuplugin_enable`, `game_vts_rulelist` for
  `OPEN_NAT`, and other feature-gated defaults. Run read-only prebuilt
  symbol, ABI and provenance checks per prebuild dir, including rc special
  objects (`ledg.o`/`agg_brcm.o` for `GT-BE98`, `mswan-broadcom.o` for
  `RT-BE82U`, `mxlmonitor.o` plus MXL shared objects for `RT-BE82M`). Verify
  model feature flags do not select a binary needing a library from a disabled
  feature.
- **Tier 3 preview and browser:** cover all five matrix entries, UI variants
  and feature scenarios. Correct the current preview drift: remove `noiptv`
  for `rt-be82m` because `NOIPTV=n`; replace the nonexistent
  `MULTISERVICE_WAN` feature key with resolved `mswan` and
  `multi_service_wan` values; seed `rc_support` and model defaults; apply the
  per-model feature deltas (`uu_accel` for GT-BE98 default/ROG and RT-BE82M,
  `gu_accel` for RT-BE58U and RT-BE82M, `gameMode` for GT-BE98 default/ROG and
  RT-BE82U, `secure_default` for RT-BE82M, `SDN_PRIORITY` for GT-BE98 ROG;
  no `noiptv` on a supported profile and `mswan` only on RT-BE82U). Apply
  overlays in build order and emulate page removals from `www/Makefile` for
  each model and UI.
- **Tier 4 model coverage:** Tier 4a exercises the matched ARM `httpd`, `rc`
  and prebuilt sets for each entry in an isolated rootfs. GT-BE98 default and
  ROG share the `GT-BE98` prebuilt object set, but compile distinct `httpd` and
  `rc` binaries and `www` trees because `RTCONFIG_ROG_UI` and
  `RTCONFIG_SDN_PRIORITY` differ. Tier 4b smoke covers each
  firmware entry and UI variant on its matching hardware.

### Review decisions

| Topic | Decision |
| --- | --- |
| Baseline | `master` at `2763280f6e` is authoritative and is the current PR document baseline. Release and model branches are out of scope unless a change is later backported. |
| Supported models | The five GitHub Actions matrix entries across `gt-be98` (default and ROG), `rt-be58u`, `rt-be82u` and `rt-be82m`. |
| Environment and dependencies | Tier 1 static and contract checks run on `ubuntu-24.04` alongside `theme-checks`; they have no compiled dependencies. Compiled checks run in the toolchain container `gnuton/asuswrt-merlin-toolchains-docker:latest@sha256:8c9681987352d6eb8a38708126c9c39edd8dd28a7bf6c0cedc0e9534387f9ab3` and may use its compilers, libraries and tools. Browser checks use the `ubuntu-24.04` runner with preinstalled Chrome. |
| CI gating | For now, a check with missing or broken prerequisites reports SKIP and does not fail the workflow. PASS, FAIL and SKIP stay separate in output. Checks can become required in a later policy change. |
| Protected NVRAM | Target policy: credentials, secrets, keys, ACL lists, `sshd_*` and similar protected keys stay device-local. Config restore skips them and reports skipped keys; it does not re-apply `sshd_*` automatically. Treat `sid` as a legacy ignored argument in `httpd` `nvram_get_x`/`nvram_set_x` (`httpd/nvram_f.c`) and in `libwebapi` `nvram_get_x()`; `nvram_set_x` has no `libwebapi` counterpart. Two known source-verified policy gaps are not yet test-covered: `libwebapi` `restore_protected_nvram()` re-applies `sshd_*` without reporting skipped keys, and `libwebapi` `nvram_get_x()` lacks the `httpd` encryption-name filtering path applied by `httpd/web.c` callers through `httpd_invalid_nvram_get_name()` around prebuilt `invalid_nvram_get_name()` in `spwenc.o`. Closing both is a required fix and test. |
| Prebuilt policy | Ship objects from the matching model GPL. Rebuild from GPL source when source exists. Sibling-model reuse needs a documented ABI and symbol review. Record provenance and fail on missing, stale or mismatched objects. |
| Hardware validation | Proposed policy below; needs confirmation. Tier 4a target-binary isolated E2E (isolated rootfs, QEMU-user/QEMU-system or user namespaces) stays optional lab/security evidence or a possible release gate for model/prebuilt changes. Tier 4b hardware/runtime smoke on non-production routers is the proposed hardware boundary. |

Fixes on current `master` (`2763280f6e`) cover the main failure classes:
IPv6 DNS static-buffer aliasing (`9867fbec88`), hostname and SSID escaping
(`112819a8ed`, `6b3f73343d`, `3715547945`, `74d8b925ef`, `97665be43d`),
malformed spans (`c825ea9335`), `jffsupload.cgi` referer check
(`ddcc09d69e`), `route_exist()` and `inet_pton()` checks (`1bc4b441dc`,
`af3b299b74`), DDNS invalid-hostname retries (`56cb59dbd0`), and error-path
leaks and double frees (`426d375567`, `bb737eaf32`, `53c17580e2`,
`cf4905ad3e`, `97ded97245`, `913aa821e6`, `f018f0adb6`, `d71ecb5b56`).

Related fixes on sibling and model branches, outside the `master` baseline
but useful as regression cases when backported: DHCP hostname parse hardening
(`58860e3c94`, equivalent to `97665be43d`), malformed spans (`1ece384fac`,
equivalent to `c825ea9335`), killswitch re-apply on CLI route update
(`658b4fc7f4`), swapped `nvram_get_x` and `nvram_get_ddns` bodies
(`cee4b52a63`), and `RT-BE58U_V2` prebuilt/ABI changes (`023837a460`,
`50ec8a7fc7`, `82174db430`, `002c770557`). The prebuilt ABI mismatches show
that link success does not prove runtime compatibility; keep that risk in the
baseline even though those commits are outside it.

### Stakeholders and decisions

| Stakeholder | Decisions needing evidence |
| --- | --- |
| Maintainers and branch owners | Safe merges, branch parity, source and prebuilt compatibility |
| Contributors | Can a change be checked locally without a router? |
| Release managers | Whether models, UI variants and feed metadata are safe to publish |
| Users flashing builds | Whether a build has credible checks and how to run them |
| Security reviewers | Whether escaping, auth, CSRF, validation and archive handling are tested |
| AI-assisted contributors | Deterministic commands, clear prerequisites, no hidden hardware or network needs |
| Licensing and compliance | No modification or redistribution of proprietary binaries, no production keys |

### Problems

#### Correctness and regression risk

- Security and logic fixes have landed under different hashes on separate
  branches. A fix present on one ref can be missing from another.
- `httpd/web.c` (about 45,000 lines), `httpd/httpd.c`, `rc/services.c` and
  `shared/misc.c` mix parsing, validation, NVRAM access, config generation and
  service triggers. Small mistakes become silent no-ops, crashes or wrong
  runtime state.
- Static buffers (`ipv6_address()`), unchecked `sscanf` and `inet_pton`
  results, pointers advanced by `strsep`, malformed JSON and swapped handler
  bodies have all produced defects on supported branches.
- The server is single threaded. Handler sleeps, idle TLS sessions and
  per-request file hashing can block all clients.
- Getter and status paths can mutate NVRAM. `httpd_handle_request*` values are
  cleared only on the normal return path, and DDNS getters have side effects.

#### Security and trust boundaries

- DHCP hostnames, UPnP descriptions, SSIDs and device names reach inline
  script and HTML. Escaping was duplicated across files and complete only
  after several separate fixes.
- Auth, session, token, captcha, XSS, command-injection and apply validation
  largely live in prebuilt objects (`web_hook.o`, `priv_webapi.o`). Reviewers
  cannot inspect or patch their internals.
- State-changing handlers need consistent origin and CSRF checks. The
  `jffsupload.cgi` gap showed that a handler omitted from the prebuilt referer
  table has no check unless source adds its own.
- Upload and restore paths accept archives and NVRAM profiles. They need
  fail-closed checks for traversal, symlinks, hardlinks, duplicate entries,
  shell injection and config newline injection.
- `jffsupload.cgi` uses fixed temp and extraction paths, which adds race risk.

#### Persistent state and control plane

- Host source builds of NVRAM (`/dev/nvram`, `/tmp/nvram.txt`) do not match
  the HND prebuilt backend used by BE models. That backend uses wlcsm, kernel
  NVRAM data, `/data/.kernel_nvram.setting` and JFFS storage.
- `nvram_commit()` can return success while a commit was skipped or busy.
  Save and restore paths trust header lengths and contain unchecked copies.
- `notify_rc*` implementation has no source. Queueing, wait timeouts, skip
  tables and signal timing are opaque.
- Service lifecycle depends on pidfiles, process-name matching, action locks
  and timeout waits. Stale PIDs, reused PIDs or missed signals can target the
  wrong process or stall recovery.
- Update scripts contain command status checks overwritten by `echo`, partial
  file races and unsigned update handling on `master`.
- NVRAM encryption and protected-key restore rules affect login, password and
  config restore paths. Plaintext fixtures do not model them. Current
  `libwebapi` `restore_protected_nvram()` re-applies `sshd_*` from uploaded
  profiles and reports no skipped keys, which contradicts the documented
  policy. `libwebapi` `nvram_get_x()` also lacks the `httpd` encryption-name
  filtering path: `httpd/web.c` callers apply `httpd_invalid_nvram_get_name()`,
  which wraps prebuilt `invalid_nvram_get_name()` from
  `shared/prebuild/<model>/spwenc.o`; raw `httpd/nvram_f.c` `nvram_get_x()`
  does not filter. Both paths need failing tests and source fixes before
  policy compliance can be claimed. Test the source wrapper and caller policy
  with a stubbed prebuilt `invalid_nvram_get_name()` and endpoint/read
  behavior; raw `nvram_get_x()` parity does not cover the filter policy.

#### Verification and developer workflow

- Host-side coverage exists only for the Web UI theme on `master`. Add-on,
  GT-BE98 VLAN/readback and real-IP harnesses remain on unmerged branches.
- The theme suite checks rendering, static source patterns, dictionaries and a
  shallow mock preview. It does not execute C handlers, NVRAM writes, rc
  dispatch or real update scripts.
- Suites depend on different tools: Python stdlib only, Node 22, Perl, a
  32-bit `LnxDictPrep` loader, Chrome, `cc`, `make`, `clang`, kernel headers or
  the third-party Python `cryptography` package. No single prerequisite list
  exists.
- Optional checks that skip are counted as passed. `visual` and `preview`
  skip without Chrome. `dict-pipeline` fails without the 32-bit loader. Add-on
  C tests skip without `cc` or `make` and the runner still exits 0.
- `paths-ignore` applies to push events only. CI skips `theme-checks` for tag
  pushes and skips the workflow for branch pushes whose only changes are
  `updates/**` or Markdown. Markdown-only pull requests still run theme
  checks, although the docs check reads Markdown files
  (`docs/webui-theme-mode.md` and `README-merlin.txt`).
- Mock behavior in `tools/webui-preview` is shallow and derived from a manually
  maintained profile file. It can drift from backend handlers and from the
  model matrix.
- Mocks and static checks can give false confidence. The documented limits of
  at least one add-on suite note that a green run does not authorize daemon or
  UI changes.
- Hardware-only areas remain unverified by host checks: boot, Wi-Fi and AiMesh,
  switch and PHY, USB and storage, flash NVRAM persistence, netfilter rules,
  real daemons, real network services and reboot recovery.
- Test runs write screenshots, bytecode, temporary dictionaries and host build
  outputs. Some cleanup paths run only on success.

#### Model, feature and prebuilt divergence

- Model guards use both model macros (`RTBE58U_V2`, `RTBE58U`) and
  `RTCONFIG_*` macros. A wrong macro name can silently disable a guard, as
  `002c770557` showed.
- Model lists are duplicated across the workflow matrix, manifest, README,
  AGENTS, preview profiles, Makefiles and source guards. On `master`,
  `RT-BE58U` is built by CI and absent from the update manifest; the manifest
  job only advertises models with a released default artifact.
- Prebuilt directories differ by model. Missing, stale or sibling-model objects
  can link and then fail at runtime. The U-Boot sysport stack smash
  (`023837a460`) came from a struct layout mismatch in a copied object.
- Feature flags select different prebuilt objects. Disabling a feature can
  still pull in a binary that needs a library from that feature.

### Business requirements

- **BR-1 Safe web and API behavior:** untrusted data cannot alter HTML or
  script structure; cross-site requests cannot trigger state changes; invalid
  input is rejected before persistence or side effects.
- **BR-2 Contributor self-service:** contributors can run applicable checks
  locally without a router, production state or private credentials.
- **BR-3 Fast feedback:** routine changes get bounded local and pull-request
  feedback before expensive firmware builds or flashing.
- **BR-4 No production mutation:** checks never touch real NVRAM, router
  services, production keys, update feeds or release artifacts.
- **BR-5 Release confidence and parity:** evidence scope matches supported
  models, UI variants and feature flags; known fixes exist on every shipping
  branch; feed metadata matches what is built.
- **BR-6 Bounded device behavior:** admin server, services and scripts stay
  responsive, with no unbounded blocking, retry storms, leaks or resource
  growth.
- **BR-7 State integrity:** reads do not mutate NVRAM unexpectedly; partial
  writes or skipped commits cannot silently misconfigure services; restore and
  upgrade paths preserve intended settings and recoverability.
- **BR-8 Reviewability and observability:** security decisions and failures are
  traceable; limits of opaque prebuilt code are documented.
- **BR-9 Licensing compliance:** tests do not modify, reverse engineer or
  redistribute proprietary binaries, and prebuilt provenance is explicit.
- **BR-10 Honest results:** pass, fail, skip, optional-not-run, static-only,
  mocked and hardware-required coverage are distinguishable; users can see
  limits and know when hardware checks are required.

### Test taxonomy: unit, integration and system/E2E

Test class describes scope: which production code, fakes and side effects run.
Tier describes environment and fidelity: what dependencies, isolation and
build prerequisites are available. The axes are orthogonal.

Unit checks use Tier 1 pure Python/JS/static logic or Tier 2 compiled C,
model-macro and fake NVRAM self-tests. Integration uses Tier 2 compiled host
harnesses and Tier 3 stateful preview, API and browser flows. System/E2E adds
the heavier environments: Tier 4a isolated target-binary E2E and Tier 4b
hardware/runtime lab checks. Tier 1 static and contract checks also validate
artifact consistency and feed all classes; they are not a runtime test class.

- **Unit:** executes one function or small module with every external
  interface faked. Tier 1 pure logic examples include Python preview validators
  and formatters, JavaScript escaping and feature helpers, and static logic
  checks. Tier 2 compiled examples include pure C helpers (`replace_chars()`,
  `is_valid_hostname()`, `is_valid_domainname()`, `route_exist()` parsing,
  IPv6 validation/formatting), model-macro parameterized handlers and
  validators compiled per `-DGTBE98`, `-DRTBE58U`, `-DRTBE82U` and
  `-DRTBE82M`, pure config emitters, `defaults.c` table lookups and fake NVRAM
  API contract self-tests.
  Unit tests catch logic, bounds, escaping, null/error branches, model-macro
  mistakes and regressions. They do not prove cross-module sequencing,
  handler dispatch, prebuilt internals, filesystem effects or kernel behavior.
  Tier 1 pure logic needs an interpreter or Node; Tier 2 compiled tests need a
  compiler, fake headers/stubs and a temp work directory. No root, PID 1,
  network, prebuilt execution or real `/etc`, `/tmp`, `/dev` paths.
- **Integration:** links several real modules behind replaceable boundaries.
  Examples include a host C harness across `httpd`, `libwebapi`, `rc` and
  `shared` with the shared fake NVRAM, recorded `notify_rc*`, fake
  filesystem/command/process/time/random hooks; and Tier 3 stateful preview and
  API endpoints with JSON NVRAM and headless Chrome. Tier 1 static and contract
  checks supply expected interfaces and model-matrix data to these tests, but
  they are not integration execution. Integration tests catch module contract
  mismatches, validation-before-write order, apply/restore/notify sequences,
  endpoint and JavaScript/NVRAM agreement, and preview drift. They do not prove
  kernel netfilter, daemon runtime, flash persistence, real prebuilt behavior or
  hardware. Prerequisites are the toolchain container for C, fake
  NVRAM/recorder/FS/command/time seams, isolated temp state, loopback-only
  HTTP and Chrome for Tier 3.
- **System/E2E:** runs real delivered binaries and assets in an isolated
  environment. Tier 4a runs ARM `httpd`, `rc` and prebuilt objects in an
  isolated rootfs under QEMU-user/system or namespaces with an interposed
  NVRAM/notify backend, redirected filesystem and fake commands/daemons.
  Tier 4b runs on a non-production router with real kernel, netfilter, NVRAM
  backend, daemons, Wi-Fi and hardware. System/E2E catches linking, ABI and
  loader issues, real handler/prebuilt interaction, rootfs/config integration,
  daemon startup and hardware/runtime behavior. Tier 4a does not prove the
  HND NVRAM backend, kernel enforcement, persistence or hardware. Tier 4b
  does not give fast pull-request feedback and is manual evidence.
  Prerequisites are matching ARM binaries and rootfs, QEMU/namespaces,
  interposer, redirected filesystem and stubbed devices/commands for Tier 4a;
  non-production router, disposable USB, test keys and isolated LAN for
  Tier 4b.

| Class | Tier mapping | Prerequisites and isolation | Catches and non-proofs |
| --- | --- | --- | --- |
| Static and contract | Tier 1 | `ubuntu-24.04`, Python stdlib plus existing Node/Perl checks, read-only repository input, temp outputs | Catches matrix, model, profile, endpoint, escaping-pattern and text drift. Does not prove runtime behavior |
| Unit | Tier 1 pure Python/JS/static logic and Tier 2 compiled C, model-macro and fake NVRAM self-tests | Tier 1 interpreter or Node; Tier 2 compiler, fake headers/stubs, temp workdir, no root/PID 1/network or real system paths | Catches pure logic, model macros and bounds. Does not prove module contracts, prebuilts or system effects |
| Integration | Tier 2 compiled host harness, Tier 3 stateful preview and browser; Tier 1 contracts feed expectations but are not integration execution | Toolchain container, shared fake NVRAM/recorder/FS/command/process/time/random, Chrome loopback, state reset and temp paths | Catches handler/libwebapi/rc/shared contract sequences and preview/backend drift. Does not prove kernel, daemons, flash, prebuilt internals or hardware |
| System/E2E | Tier 4a isolated target binaries, Tier 4b hardware/runtime lab | Matching ARM binaries/rootfs, QEMU-user/QEMU-system or user namespaces, interposer and redirected FS/commands; or non-production router, disposable USB, test keys and isolated LAN | Tier 4a catches binary/ABI/rootfs integration; Tier 4b catches real backend, kernel, radio and hardware. 4a masks backend and does not prove hardware; 4b is manual and slow |

### Technical requirements by piece

#### httpd core and request pipeline

`httpd/httpd.c`, `cgi.c`, `ej.c`, `nvram_f.c`, `httpd.h`.

- **MUST** compile under every supported model and feature combination with the
  existing toolchain and libc/OpenSSL variants.
- **MUST** preserve HTTP/HTTPS, CGI/EJ, JSON, token, Range and ETag behavior
  used by the WebUI and app clients.
- **MUST** enforce auth, referer, method and path checks before handler
  execution. Malformed input must not crash or leave stale global or NVRAM
  state.
- **MUST** never block the event loop indefinitely on idle connections or
  handler sleeps.
- **MUST** keep the exact ABI and globals required by prebuilt objects. ABI
  changes require coordinated prebuilt updates.
- **SHOULD** isolate prebuilt-dependent logic and emit consistent diagnostics
  without reflecting raw input.

#### httpd handlers and data generators

`httpd/web.c`, `data_arrays.c`, `sysdeps/web-broadcom-am.c`.

- **MUST** encode every client-controlled value for its exact context: HTML,
  attributes, inline script, JSON and JS string literals. This includes
  `<`, `>`, `&`, `"`, `'`, backslash and CR/LF.
- **MUST** preserve HTML and `hook_get_json` contracts, including
  `nvram_get_x` and `nvram_get_ddns` quoting and the `httpd/web.c`
  encrypted-name filtering path around `httpd_invalid_nvram_get_name()` and
  prebuilt `invalid_nvram_get_name()`.
- **MUST** validate before NVRAM writes, shell or file operations and config
  generation.
- **MUST** free allocations on every path, handle malformed or non-object JSON,
  and handle missing files without crashing.
- **MUST** register every endpoint referenced by shipped ASP and JS, or make
  missing optional endpoints degrade explicitly.
- **MUST** keep status, lease, UPnP and Wi-Fi array generation free of blocking
  sleeps.
- **SHOULD** use shared encode and escape helpers and document array contracts
  for JS consumers.

#### Web UI assets

`release/src/router/www/**`, dictionaries and overlays.

- **MUST** keep legacy and UI3 browser compatibility.
- **MUST** escape server-provided strings when building markup on the client.
- **MUST** bound polling and retries, avoid overlapping or hidden-tab storms,
  and clean up timers and observers.
- **MUST** match backend endpoint names, parameters, field shapes and action
  modes. Optional endpoints must degrade cleanly.
- **MUST** preserve model and UI overlays and dictionary rendering.
- **MUST** derive UI capability state from backend responses instead of
  duplicated assumptions.
- **SHOULD** avoid synchronous XHR, unbounded caches and duplicated vendor
  assets.

#### libwebapi

`libwebapi/webapi.c`, `webapi.h`, prebuilt `priv_webapi.o`.

- **MUST** preserve ABI, return codes and JSON structures for `httpd` and `rc`.
  Every model prebuilt must satisfy referenced symbols.
- **MUST** validate paths, archive entries, symlinks, hardlinks, duplicate
  entries, inputs and command arguments. Failure stops before filesystem or
  shell actions.
- **MUST** handle encrypted or skipped NVRAM keys and closed-libnvram restore
  behavior explicitly.
- **MUST** release resources on all errors and avoid predictable temp paths and
  TOCTOU races.
- **SHOULD** reduce shell use and document the source-prebuilt boundary.

#### Proprietary prebuilt web components

`web_hook.o`, `web-broadcom.o`, `web-broadcom_private.o`, `pwenc.o`,
`priv_webapi.o`.

- **MUST** respect license terms: no patching, reverse engineering or
  redistribution.
- **MUST** ship a complete matched prebuilt set per model with verified
  symbols and ABI. Use the matching model GPL and prefer GPL rebuilds where
  source exists. Build or release fails on missing, stale or wrong objects.
- **MUST** compensate in source or UI for fixed prebuilt limits without
  weakening security, for example missing referer entries or cookie flags.
- **MUST** record provenance and treat model-specific binaries as distinct
  contracts. Reusing an object from a sibling model requires documented ABI
  and symbol checks and an explicit compatibility note.
- **SHOULD** detect symbol drift at integration time.

#### Shared helpers, NVRAM and defaults

`shared/**`, `defaults.c`, `nvram/**`, model sysdep NVRAM backends.

- **MUST** preserve API semantics: `nvram_get` returns `NULL` for absent keys,
  safe getters return empty strings, `nvram_set(name, NULL)` unsets, `match`
  and `invmatch` compare as before, and `nvram_getall` keeps its format and
  truncation behavior.
- **MUST** keep commit semantics and failure reporting compatible, including
  skip, busy and success outcomes where callers depend on them.
- **MUST** treat `sid` as a legacy ignored argument in `httpd` `nvram_get_x`
  and `nvram_set_x` (`httpd/nvram_f.c`) and in `libwebapi` `nvram_get_x()`;
  `nvram_set_x` exists only in `httpd/nvram_f.c`. Test that none derives a key
  from `sid`.
- **MUST** treat protected keys (credentials, secrets, private keys and
  certificates, ACL and client lists, `sshd_*`) as device-local. Config
  restore skips them, reports skipped keys and does not automatically re-apply
  `sshd_*` from an uploaded profile. Changing a protected setting needs a
  separate authenticated user action. Two current `libwebapi` gaps do not meet
  this contract: `restore_protected_nvram()` re-applies `sshd_*` with no
  skipped-key report, and `nvram_get_x()` lacks the `httpd` encryption-name
  filtering path applied by `httpd/web.c` callers through
  `httpd_invalid_nvram_get_name()` around prebuilt `invalid_nvram_get_name()`
  in `spwenc.o`. Tests must record both gaps and fail until source fixes land.
- **MUST** bound all restore, save and parser lengths, initialize variables and
  clean fds and memory on error paths.
- **MUST** check `inet_pton == 1`, exact `sscanf` counts, bounded copies,
  static-buffer safety and newline-safe config reads.
- **MUST** compile and behave across all feature fallback branches.
- **MUST** make defaults and migrations deterministic, idempotent and model
  gated.
- **MUST** treat each model's prebuilt `libnvram.so` history and persistence
  contract as explicit.

#### rc dispatcher, services and CLI

`rc/rc.c`, `init.c`, `services.c`, service modules and scripts.

- **MUST** preserve applet dispatch, CLI exit codes and the `rc_service` queue
  contract. Malformed events must not dispatch unintended actions.
- **MUST** keep service handlers idempotent, failure-safe and bounded. No stale
  PIDs, duplicate daemons or indefinite waits.
- **MUST** preserve IPv6 DNS validation, DDNS invalid-hostname handling,
  killswitch re-apply on CLI route updates, LED state re-application and
  stubby log redirection only while enabled.
- **MUST** check config write errors and clean allocations and fds on every
  branch.
- **SHOULD** report the failed service and error reason without blocking login,
  recovery or reboot.

#### ROM and update scripts

`release/src/router/rom/webs_scripts/merlin_webs_update.sh`,
`merlin_webs_note.sh`, feed files.

- **MUST** work with POSIX and BusyBox shell, quote expansions and check
  command status before another command overwrites `$?`.
- **MUST** handle empty or non-numeric version fields and match manifest
  models to release note paths without prefix confusion.
- **MUST** leave explicit, recoverable failure state and avoid stale partial
  success flags.
- **MUST** keep version comparison and filename derivation deterministic
  without live network access.
- **MUST** bound downloads, retries and log growth, and handle concurrent runs.
- **SHOULD** verify integrity according to the branch release policy.

#### Build system, prebuilts and sysdep overlays

- **MUST** preserve target ABI, struct layout, toolchain and library
  compatibility.
- **MUST** select model overlays and prebuilt objects deterministically and
  fail on missing, duplicate or wrong-model inputs.
- **MUST** isolate build staging per model.
- **MUST** rebuild GPL-sourced objects against the exact target config and make
  compatibility shims visible.
- **SHOULD** pin host tool and container versions enough for reproducible
  builds.

#### Verification ecosystem and CI

- **MUST** run Tier 1 static and contract checks on the `ubuntu-24.04` runner
  alongside `theme-checks`; they have no compiled dependencies. Use the CI
  toolchain container (`gnuton/asuswrt-merlin-toolchains-docker:latest`, pinned
  by digest in CI) for compiled checks and the `ubuntu-24.04` runner with
  preinstalled Chrome for browser checks. Tools, compilers and libraries
  provided by those environments are allowed; tests do not download their own
  packages.
- **MUST** list the tools each check expects. For the current phase, a check
  whose prerequisites are missing or broken reports SKIP and does not fail the
  workflow. Output and reports keep PASS, FAIL and SKIP separate; making checks
  required is a later policy change.
- **MUST** isolate mutable state in temp or user paths, clean on success,
  failure and signal, and leave the working tree clean.
- **MUST** run without network, root or production keys by default.
- **MUST** apply checks consistently across pull requests, branch pushes,
  dispatch and releases. Branch divergence and `paths-ignore` must not silently
  remove required checks.
- **MUST** keep model, UI and feature lists consistent across workflow matrix,
  manifest for released artifacts, README, AGENTS, preview profiles and test
  coverage.
- **MUST** treat proprietary binaries as read-only inputs and keep production
  keys offline.
- **SHOULD** keep CI actions pinned by commit SHA and the toolchain image
  pinned by digest, bound runtimes, and provide discoverable root
  documentation with a hardware escalation checklist.

### Non-goals

- Redesigning firmware architecture, UI visuals, NVRAM format, update-signing
  infrastructure or the service model.
- Changing the 3004 repository, separate model branches or models outside the
  GitHub Actions matrix.
- Modifying, reverse engineering or redistributing proprietary code.
- Treating host checks as a replacement for hardware validation of boot,
  Wi-Fi, switch, PHY, flash NVRAM persistence, netfilter, daemons, USB or real
  network services.
- Handling production keys or mutating production routers in tests.

### Hardware validation boundary (proposed answer)

Proposed default for confirmation:

- Routine pull-request and CI evidence is host-side only. Hardware is not a
  contributor requirement.
- Tier 4a target-binary isolated E2E runs ARM `httpd`, `rc` and prebuilts in
  an isolated rootfs under QEMU or namespaces with an NVRAM/notify interposer
  and redirected filesystem. It stays optional and separate from contributor
  defaults; whether it is a release gate for model, prebuilt or overlay changes
  or lab/security-only evidence remains open.
- Tier 4b hardware/runtime smoke is the hardware boundary. A change that
  touches bootloaders, kernel, hardware ioctl or switch/PHY/LED paths,
  USB/storage, prebuilt objects or overlays, or real daemon/network behavior
  needs a manual smoke check on the affected supported model and UI variant
  before a stable release.
- Hardware checks use non-production units, disposable USB media and test keys.
  The maintainer or release manager for the affected model provides the unit.
  Contributors without hardware can submit with Tier 1/2/3 host evidence and
  state the hardware gap; Tier 4a does not replace Tier 4b.
- Hardware evidence records the model, commit, UI variant, checks run and
  skipped paths. If a model cannot be checked, release notes mark that model
  as not hardware-validated.

### Remaining open items

1. Is signed update verification for `merlin_webs_update.sh` and
   `merlin_webs_note.sh` in scope for this baseline?
2. Should checks target source contributors only, or also users building and
   flashing images? Is a release-artifact verification path required?
3. What artifact and trust policy applies to ignored output in the repo,
   running `LnxDictPrep` and Chrome, and preview server exposure? The proposal
   defaults to temp or user output paths, read-only prebuilt tools and loopback
   preview.
4. Should Tier 4a target-binary isolated E2E be a release gate for changes to
   model profiles, prebuilt objects or overlays, or remain lab and
   security-only evidence? The proposal keeps it optional pending
   confirmation, with Tier 4b hardware smoke as the release hardware boundary.
5. What per-model hardware smoke checklist and evidence format does release
   require for the five matrix entries (`gt-be98` default and ROG, `rt-be58u`,
   `rt-be82u`, `rt-be82m`)? The proposal records model, commit, UI variant,
   checks run and skipped, unit/test-key context, and marks unvalidated models
   in release notes.
6. Should the protected NVRAM policy gap block policy baseline acceptance?
   Current `libwebapi` restore re-applies `sshd_*` without a skipped-key report
   and `libwebapi` `nvram_get_x()` lacks the `httpd` encryption-name filtering
   path applied by `httpd/web.c` callers through
   `httpd_invalid_nvram_get_name()` around prebuilt `invalid_nvram_get_name()`
   in `spwenc.o`. Both are known source-verified gaps, not yet test-covered.
   Tests must fail or mark the gaps explicitly until source fixes land.

## Part II: Solution Envelope

Part II is provisional until Part I is reviewed.

### Approaches compared

| Approach | Description | Exercises real code | Hardware-free | Main tradeoff |
| --- | --- | --- | --- | --- |
| S1 Static and contract checks | Text, JS/CSS, dictionary, endpoint and model matrix checks | No | Yes | Fast and dependency-light, no runtime proof |
| S2 Full host build of `httpd` and `rc` | Native compile of monolithic C with stubs | Partial | Yes | Huge dependency and stub surface, prebuilt objects still unusable |
| S3 Mock preview only | Extend Python preview server with fake state | No, model only | Yes | Good UI/API coverage, mock drift risk |
| S4 Host C harness | Compile selected production functions with host `cc`, fake NVRAM and recorded `notify_rc` | Yes for open C | Yes | Strong logic coverage, extraction and stub maintenance |
| S5 Target-binary and hardware integration | `LD_PRELOAD` NVRAM/notify interposer and target binaries in isolated rootfs under QEMU/namespaces (Tier 4a), plus non-production router runtime and hardware lab (Tier 4b) | Yes, including prebuilts in 4a and real backend in 4b | Partial | Highest fidelity; heavy setup, isolation risk and 4a masks backend |
| S6 Layered host pipeline | Combine S1, S4 and a stateful extension of the existing preview flow, with S5 optional | Open C plus mocked HTTP | Yes for default tiers | Needs explicit mock contracts and phased rollout |

### Recommendation: one layered host pipeline

Use one entry point, `bash tests/run.sh`, with named tiers. Keep existing
`tests/webui-theme/run.sh` and preview commands callable. Run Tier 1 static
and contract checks on `ubuntu-24.04` alongside `theme-checks`; they have no
compiled dependencies. Run compiled tiers in the CI toolchain container
(`gnuton/asuswrt-merlin-toolchains-docker:latest`, pinned by digest in CI);
their Python, Bash, Node, `cc`, `make` and libraries come from that image. Run
browser checks on the `ubuntu-24.04` runner with Chrome. Add missing tools to
the image deliberately instead of downloading packages inside tests.

### Architecture path and mock boundaries

The production path that host tests approximate:

1. Browser JavaScript form or API client sends an HTTP request.
2. `httpd/httpd.c` `handle_request()` accepts the connection. `httpd/ej.c`
   evaluates ASP/EJ tags. `httpd/web.c` dispatches `mime_handlers[]` to
   handlers including `do_apply_cgi()`, `do_appGet_cgi()` and
   `do_upload_cgi()`; handler callees include `apply_cgi()`, `validate_apply()`
   and `do_upload_config()`. `ej_update_variables` is an `ej_handlers` entry,
   alongside `ej_*` array/getter handlers.
3. `httpd/web.c` reads or writes NVRAM and commits through `libwebapi` or the
   shared NVRAM API. `httpd_nvram_commit()` and `do_upload_config()` live in
   `libwebapi/webapi.c`, and `do_upload_config()` calls
   `restore_protected_nvram()` there.
4. NVRAM stores values. On HND models the shipped backend is prebuilt
   `libnvram.so` with `wlcsm`, kernel NVRAM, `/data/.kernel_nvram.setting` and
   JFFS storage. Host source NVRAM (`/dev/nvram`, `/tmp/nvram.txt`) is not
   that backend.
5. Service notifications go through prebuilt `notify_rc.o`, whose source is
   unavailable, into `rc_service`/signal handling. `rc/init.c` handles
   `SIGUSR1` by calling `handle_notifications()` in `rc/services.c`; the `rc`
   applet exposes `handle_notifications` as a direct command too.
6. `handle_notifications()` parses `start_*`, `stop_*` and `restart_*`
   commands and calls service functions such as `start_firewall()`,
   `start_dnsmasq()`, `start_stubby()`, `start_ddns()`, `start_iQos()`,
   `start_qosmgmtd()`, `start_ledg()` and `start_aurargb()`. Those generators
   write `/etc`, `/tmp`, `/var`, `/proc`, `/sys` and `/dev` files and invoke
   daemons or commands.
7. Daemons and kernel code apply firewall/NAT/QoS rules, DNS/DHCP, LEDs,
   Wi-Fi, switch/PHY and storage behavior. Hardware, kernel netfilter, real
   daemons and flash persistence sit outside a plain host process.

| Boundary | Production code | Host seam or fake | Limits and tier |
| --- | --- | --- | --- |
| Browser and HTTP | JavaScript forms/pages, `/appGet.cgi`, `start_apply.htm`, `apply.cgi`, `applyapp.cgi`, login and status endpoints | Tier 3 stateful preview with JSON NVRAM; real Chrome against preview loopback; real `httpd` only in Tier 4a | Preview results are mock contracts and do not execute C handlers; browser tests do not prove backend auth or cookie handling |
| httpd core and handlers | `httpd/httpd.c` `handle_request()`, `httpd/ej.c`, `httpd/web.c` handlers | Tier 2 compiles or extracts selected real code with fake globals and prebuilt stubs; Tier 4a runs the full binary | Host stubs can drift from prebuilt behavior; full binary needs an isolated rootfs |
| Prebuilt objects | `web_hook.o`, `web-broadcom*.o`, `pwenc.o`, `priv_webapi.o`, `notify_rc.o`, `spwenc.o`, `nvpriv.o`, `broadcom.o`, HND `libnvram.so` | Tier 1/2 read-only symbol, ABI and provenance checks plus explicit fake contracts; behavior only in Tier 4a; real backend in Tier 4b | No patching, reverse engineering or redistribution. Fake contracts miss internals and interposition masks the HND backend |
| NVRAM | `nvram_get`, safe getters, `nvram_set`, `nvram_unset`, `nvram_getall`, `nvram_match`/`nvram_invmatch`, bitflag/salt/xfr calls, `nvram_commit`/`nvram_kcommit`/`nvram_kset` and other shipped `libnvram.so` exports; `nvram_commit_internal` is defined in Broadcom SDK `nvram_rw.c` and is not a dynamic export | Shared fake implementation with full base contract; model defaults derived from `shared/defaults.c`; operation log for tests | `nvram_get` returns `NULL` absent and safe getters return `""`; `set(name, NULL)` unsets; `getall` preserves format/order/count limits; `invmatch` returns false on an absent key; pointer lifetime is invalid after a set or documented mutation; `commit` models success, skip and busy. `nvram_commit_internal` is defined in Broadcom SDK `nvram_rw.c` but has no dynamic export in shipped `libnvram.so`; the fake may cover header-facing behavior and must say so, while Tier 4a interposes dynamic exports such as `nvram_kcommit` and `nvram_kset`. HND backend is prebuilt `libnvram.so` plus `wlcsm`/kernel/JFFS, not `/dev/nvram` or `/tmp/nvram.txt` |
| Filesystem | Fixed `/etc`, `/tmp`, `/var`, `/proc`, `/sys`, `/dev`, `/jffs` and `/data/.kernel_nvram.setting` paths | Path and `FILE*` seams, fake filesystem, or isolated rootfs path map; tests never touch host root or real system paths | `TMPDIR` alone is insufficient because code writes absolute paths; inject seams or use namespace/chroot with fake commands and devices |
| `notify_rc` recorder | `notify_rc`, `notify_rc_after_wait`, `notify_rc_after_period_wait`, `notify_rc_and_wait`, `notify_rc_and_wait_1min`, `notify_rc_and_wait_2min`, `notify_rc_and_period_wait` | Recorder captures all seven variants, event order and configurable wait/skip result; Tier 4a links the real binary but interposes `notify_rc*` | Recorder proves call sequence and event strings, not signal delivery, queueing, timeouts or rc init timing. In Tier 4a the real notify queue, signal delivery and wait behavior stay opaque and are observable only in Tier 4b |
| rc generators | `start_firewall`, `start_dnsmasq`, `start_stubby`, `start_ddns`, `start_iQos`, `start_qosmgmtd`, LED/aurargb/service emitters | Extract pure config and rule emitters; fake `eval`/`_eval`/`system`/`doSystem`, PID helpers, `kill`/`killall`, `time`/sleep, random and filesystem | Host tests prove generated rule/config text and command argv only; daemon and kernel execution needs Tier 4b |
| System, daemons, kernel and hardware | iptables/netfilter, dnsmasq, stubby, DDNS, qosmgmtd, Wi-Fi, switch/PHY/LED, USB/storage and flash | Tier 4a isolated rootfs under QEMU/namespaces with fake commands/daemons; Tier 4b non-production router | Host and Tier 4a do not prove kernel enforcement, persistence or hardware; Tier 4b is manual evidence |

#### Direct-call hazards

Direct unseamed calls to the listed `start_*` and dispatch functions are
prohibited on a host: `start_firewall`, `start_dnsmasq`, `start_stubby`,
`start_ledg`, `start_ledbtn`, `start_led_monitor`, `start_ddns`,
`start_aurargb`, `start_iQos`, `start_qosmgmtd`, `handle_notifications`,
`start_services` and `init_main`. Their guards and fixed paths make accidental
host side effects easy:

- `start_dnsmasq`, `start_stubby` and `start_ledg` check `getpid() != 1`.
  `start_dnsmasq` and `start_ledg` call `notify_rc_and_wait_2min(...)` then
  return; `start_stubby` queues `notify_rc("start_stubby")` and returns. On a
  host this still enters the notification path and generates no service output.
- `start_firewall` and `start_upnp` guard with
  `getpid() != 1 && getuid() != 0`, so running as root bypasses the guard.
  `start_firewall` then writes `/proc/sys/...` files and executes
  `iptables-restore`, `ip6tables-restore`, `modprobe` and other commands.
  `start_iQos` chains into `start_tqos()`, `start_cake()`, `start_bcm_tm()`
  and command/config emitters.
- `start_ddns`, `start_aurargb`, `start_iQos`, `start_qosmgmtd`,
  `start_ledbtn` and `start_led_monitor` lack a PID guard in their entry
  paths. They write `/etc`, `/tmp` or `/dev` state or spawn commands such as
  `/usr/sbin/qosmgmtd`, `ledbtn` and `led_monitor`. `start_qosmgmtd` sleeps,
  kills old processes and removes `/tmp/dm/...` files. `start_aurargb` calls
  LED hardware code.
- `handle_notifications`, `start_services` and `init_main` fan out across
  services, `/proc` and `/sys` writes, pidfiles, process kills and daemon
  starts.

Use `--wrap=getpid` and `--wrap=getuid` when an extracted harness must
exercise a guard branch, with seam mocks and fake `eval`/`system`/PID/time/
random/filesystem hooks. Use a PID namespace, QEMU or isolated rootfs, or a
non-production router only for real PID 1 and full-service behavior. Never run
these functions as root on a host.

#### `httpd_nvram_commit` chain

`libwebapi` `httpd_nvram_commit()` calls `sync_profile_update_time(0)` in
`shared/misc.c`. That helper reads `ntp_ready`: with `ntp_ready` false it
increments the existing `setting_update_time` numeric string, and with
`ntp_ready` true it uses `time(NULL)`. It writes `setting_update_time` with
`nvram_set()` and calls `nvram_commit()`. Tests that exercise an apply,
restore or any commit path must expect a `setting_update_time` write and a
`nvram_commit` entry in the operation log, and must mock `time()` and
`ntp_ready` instead of depending on wall clock.

#### Isolation and mocking prerequisites

- **Tier 1:** Python 3 stdlib plus Node/Perl where existing checks need them,
  read-only repository input, output in temp or user paths. No compiler,
  root, network or production keys.
- **Tier 2:** toolchain container with `cc`, `make`, libc and headers, optional
  ASan/LSan; shared fake NVRAM and `notify_rc` recorder; FS/command/PID/time/
  random seams; `--wrap=getpid`/`getuid`; temp or fake FS work directory. No
  host `/etc`, `/tmp`, `/var`, `/proc`, `/sys` or `/dev` writes, no direct
  unseamed service or dispatch calls and no root.
- **Tier 3:** Python 3 and Node 22, optional headless Chrome on `ubuntu-24.04`;
  loopback-only preview, temp state, reset endpoint, JSON NVRAM seeded from
  model fixtures and `defaults.c`; emulates model overlays and page removals.
  No network or tracked repository mutation.
- **Tier 4a:** ARM target binaries and matched prebuilts, compatible rootfs,
  QEMU-user/QEMU-system or user/mount/PID/net namespaces; `LD_PRELOAD`
  interposer for shipped base NVRAM exports and all seven `notify_rc*`
  variants, with real notify queue/signal/wait behavior opaque; redirected
  `/etc`, `/tmp`, `/var`, `/jffs` and `/data`; fake commands and daemons;
  loopback HTTP. No host root mount or real device writes. Document that
  interposition masks the HND backend.
- **Tier 4b:** non-production unit per model and UI, disposable USB media,
  test keys, isolated test LAN, serial/SSH recovery and a recorded
  model/commit/UI/check/skip evidence form. No production keys or non-disposable
  storage.

#### Tier 1: static and contract checks

Tier 1 runs on the `ubuntu-24.04` runner alongside `theme-checks` and has no
compiled dependencies.

- Endpoint contract: URLs, form actions, parameters and response fields used
  by `www/**` must match `mime_handlers[]`, `ej_handlers[]`, `cgi.c`,
  `appGet.cgi` and `apply.cgi`/`applyapp.cgi`.
- NVRAM contract: keys read and written by ASP, JS, `httpd`, `rc` and `shared`
  compared with `defaults.c`; encrypted-key getter policy and the
  `httpd/web.c` filtering path around `httpd_invalid_nvram_get_name()` and
  prebuilt `invalid_nvram_get_name()` (with stubbed prebuilt behavior), plus
  the known `libwebapi` gap; one authoritative model, UI, profile, prebuilt-dir
  and overlay matrix for the five workflow entries.
- Security patterns: unsafe inline script construction, duplicated escape
  helpers, missing referer entries, shell syntax (`sh -n`) and dictionary
  checks.
- Extend the existing theme checks; do not duplicate them.

#### Tier 2: host C tests with a shared fake NVRAM and rc recorder

- Provide one reusable fake NVRAM implementation for host tests:
  - `nvram_get` returns `NULL` for absent keys; safe getters return `""`.
  - `nvram_set(name, value)` stores values; `nvram_set(name, NULL)` unsets.
    Values stay readable until changed; define and test the pointer-lifetime
    rule that returned pointers may become invalid after a set.
  - `nvram_getall` preserves ordering, `name=value` formatting and count
    limits.
  - `nvram_match` and `nvram_invmatch` preserve absent-key semantics,
    including `nvram_invmatch` returning false when the key is missing.
  - `nvram_commit` records calls and lets tests choose skip, busy or success.
  - Expose bitflag, salt, xfr and commit/K-set entry points used by production
    headers/code so tests can assert them or select documented results.
    `nvram_commit_internal` is defined in Broadcom SDK `nvram_rw.c` and is not
    a dynamic export of shipped `libnvram.so`; the fake may cover header-facing
    behavior when production headers reference it, and tests must state that
    it is fake-only.
  - An operation log captures set, unset, get, commit, bitflag, salt, xfr and
    header-facing commit-internal calls in order.
  - `notify_rc`, `notify_rc_after_wait`, `notify_rc_after_period_wait`,
    `notify_rc_and_wait`, `notify_rc_and_wait_1min`,
    `notify_rc_and_wait_2min` and `notify_rc_and_period_wait` append events to
    a recorder that records event strings and wait/skip outcomes.
- Provide fake or injection seams for `eval`, `_eval`, `system`, `doSystem`,
  process helpers (`pids`, `kill_pidfile_s`, `killall`, `sleep`), time/random,
  network/socket calls and filesystem paths/`FILE*` handles. Host tests run
  offline. Never redirect tests into real
  `/etc`, `/tmp`, `/var`, `/proc`, `/sys`, `/dev` or `/jffs`; `TMPDIR` does not
  cover hardcoded absolute paths.
- Do not emulate `/dev/nvram` or `/tmp/nvram.txt` for HND models. Those paths
  are not the shipped backend; HND uses prebuilt `libnvram.so` with `wlcsm`,
  kernel NVRAM and JFFS. Seed model defaults from `shared/defaults.c`.
- Represent prebuilt boundaries as explicit fakes or read-only symbol checks:
  `web_hook.o`, `web-broadcom*.o`, `pwenc.o`, `priv_webapi.o`, `notify_rc.o`,
  `spwenc.o`, `nvpriv.o`, `broadcom.o` and HND `libnvram.so`. Never patch,
  reverse engineer or redistribute them.
- Model encrypted NVRAM and login paths with deterministic encryption stubs or
  mark them as documented gaps. Plaintext fixtures do not prove them.
- Protected NVRAM gap: write failing or known-gap integration tests for the
  documented policy. Current `libwebapi` `restore_protected_nvram()` re-applies
  `sshd_*` from uploaded profiles and reports no skipped keys. Current
  `libwebapi` `nvram_get_x()` lacks the `httpd` encryption-name filtering path:
  `httpd/web.c` callers use `httpd_invalid_nvram_get_name()`, which wraps
  prebuilt `invalid_nvram_get_name()` from `shared/prebuild/<model>/spwenc.o`,
  while raw `httpd/nvram_f.c` `nvram_get_x()` does not filter. Test the
  intended skip/report contract and the wrapper/caller filter policy with a
  stubbed prebuilt `invalid_nvram_get_name()` and endpoint/read behavior; raw
  `nvram_get_x()` parity does not cover the policy. Do not record current
  behavior as compliance.
- Compile real production helpers where practical: `shared/strings.c`,
  validation and IP helpers, `cgi.c`, `ej.c`, formatters in `data_arrays.c`,
  selected config generation and dispatch snippets from `rc`. For monolithic
  `web.c` and `services.c`, use the source-extraction harness pattern already
  present on feature branches, or extract small pure helper functions.
- Run with `cc -std=gnu89` or `cc -std=gnu99 -Wall -Wextra -Werror`. Add ASan,
  LSan, fault-injection and fd-count jobs where GCC is available.
- Target `master` regressions directly: IPv6 DNS formatting (`9867fbec88`),
  escaping and sanitizing (`112819a8ed`, `6b3f73343d`, `3715547945`,
  `74d8b925ef`, `97665be43d`), malformed spans (`c825ea9335`),
  `route_exist`/`inet_pton` (`1bc4b441dc`, `af3b299b74`), DDNS retry guard
  (`56cb59dbd0`), leak and double-free fixes, and update script status and
  version parsing. Add sibling-branch cases when backported (`cee4b52a63`
  `httpd` `nvram_get_x`/`nvram_get_ddns` parity, `658b4fc7f4` killswitch
  dispatch). Compile the model-macro matrix (`-DGTBE98`, `-DRTBE58U`,
  `-DRTBE82U`, `-DRTBE82M`) and run prebuilt symbol/ABI/provenance checks for
  each model prebuild directory.

#### Tier 3: stateful preview and browser interaction

`tools/webui-preview` is currently a mock. It parses `profiles.json`, discards
POST bodies, returns empty replies for `APPLY_PATHS` (`/apply.cgi`,
`/applyapp.cgi`, `/start_apply.htm`, `/login.cgi`, `/login_v2.cgi`,
`/logout.asp`, `/get_Nonce.cgi`, `/check_Auth.cgi`, `/get_timezone.cgi`) and
returns `{}` for other `.cgi` paths except `/appGet.cgi`. It renders templates
and assets and exposes `/__preview/state`, `/__preview/config` and `--probe`,
which makes it a useful browser harness but not a backend contract test until
the stateful mode exists.

- Extend `tools/webui-preview` with a stateful test mode:
  - JSON-backed NVRAM seeded from all five model/UI profiles and
    `shared/defaults.c`, including `rc_support` tokens and model defaults.
    Apply `www/Makefile` overlays and page removals (`sysdep/FUNCTION/...`,
    `<MODEL>/www`, `images/new` remap and removed pages) so page visibility
    matches the installed tree.
  - Recorded set, unset, commit, `httpd_nvram_commit()` through
    `sync_profile_update_time(0)` (`setting_update_time` write plus
    `nvram_commit`) and fake `notify_rc*` events, including wait/skip outcomes.
    Add a reset endpoint or control call that clears NVRAM and event state
    between scenarios.
  - Selected endpoints mirroring source contracts: `start_apply`
    (`/start_apply.htm`), `apply.cgi` and `applyapp.cgi`, `appGet.cgi`, and
    login/status paths (`login.cgi`, `login_v2.cgi`, logout, nonce/auth check
    and modeled status reads). Parse POST/JSON bodies, apply field validation
    and return the response shape the ASP/JS expects.
  - Exposed state for assertions and read-back checks. Label all results as
    mock-contract coverage, separate from C handler or system/E2E execution.
- Correct known preview drift before using profiles as oracle:
  - Remove `noiptv` from `rt-be82m`. `target.mak` sets `NOIPTV=n`, so the
    resolved config has no `RTCONFIG_NOIPTV` even though `init.c` would add
    `noiptv` only when that config is enabled. No supported profile should
    expose `noiptv`.
  - Remove the nonexistent `MULTISERVICE_WAN` feature key. UI checks read
    `mswan` (from `rc_support` when `RTCONFIG_MULTISERVICE_WAN` is enabled) and
    `multi_service_wan`; resolve those per model (`mswan` is on for `RT-BE82U`
    and off for `GT-BE98`, `RT-BE58U` and `RT-BE82M`).
  - Seed `rc_support` and model defaults. Apply the per-model feature deltas:
    - `gt-be98` default and ROG: `UUPLUGIN=y` adds `uu_accel`; `GAME_MODE=y`
      adds `gameMode`; ROG adds `ROG_UI` and `SDN_PRIORITY`; no `gu_accel` and
      no `secure_default`.
    - `rt-be58u`: `GEARUPPLUGIN=y` adds `gu_accel`; no `uu_accel`, `gameMode`,
      `SDN_PRIORITY` or `secure_default`.
    - `rt-be82u`: `GAME_MODE=y` adds `gameMode`; neither `uu_accel` nor
      `gu_accel`; no `secure_default`.
    - `rt-be82m`: `UUPLUGIN=y` and `GEARUPPLUGIN=y` add `uu_accel` and
      `gu_accel`; `SECURE_BY_DEFAULT=y` adds `secure_default`; `GAME_MODE=n`;
      `NOIPTV=n`; no `MULTISERVICE_WAN`/`mswan` or `noiptv`.
    Include feature-shaped defaults from `shared/defaults.c` such as
    `http_enable` under `SECURE_BY_DEFAULT`, `mr_mswan_idx` and WAN VLAN
    defaults under `MULTISERVICE_WAN`, `gearup_*`, `uuplugin_enable` and
    `game_vts_rulelist` where enabled.
  - Emulate preview overlays and page removals from `www/Makefile`, including
    `sysdep` feature and model overlays, `images/new` mapping, ROG `css/ROG`
    and deleted legacy pages.
- Check mock behavior against Tier 1 contracts so preview cannot silently
  diverge from handlers. Use all five profiles and their UI variants
  (GT-BE98 default, GT-BE98 ROG, RT-BE58U, RT-BE82U, RT-BE82M).
- Drive real ASP, JS and CSS in headless Chrome through the existing
  `preview.py --probe` / `tests/webui-theme/check_preview.py` flow, adding
  option/API scenarios in this tier:
  - Assert no console errors, broken images, overflow or malformed DOM, and
    match overlay/page removals to source build rules.
  - Feed XSS payloads through hostnames, SSIDs and UPnP fields; assert inert
    output and balanced markup.
  - Exercise form and JSON apply paths against stateful endpoints, assert
    NVRAM changes, `setting_update_time`/commit events, rc action events and
    UI read-back across `start_apply`, `apply.cgi`/`applyapp.cgi`,
    `appGet.cgi`, login/status, theme modes and model-overlay scenarios.
- Label these results as mock-contract coverage; C backend execution belongs
  to Tier 2 or Tier 4a. Protected NVRAM restore scenarios in preview remain
  contract fixtures; the source policy gap needs Tier 2 and Tier 4a/4b tests.

#### Tier 4: optional target-binary and hardware verification

Tier 4 splits into two boundaries with different isolation and evidence.

##### Tier 4a: optional target-binary isolated E2E

- Build or extract the matching ARM `httpd`, `rc` and prebuilt objects for
  each model, then run them under QEMU-user/QEMU-system or an isolated rootfs
  with user/mount/PID/net namespaces where available. Keep loopback HTTP on a
  private address and redirect `/etc`, `/tmp`, `/var`, `/jffs` and `/data`
  into the rootfs or fake tree. Stub or fake daemons and external commands.
- Build an ARM-compatible `LD_PRELOAD` interposer implementing the runtime
  base NVRAM ABI and recording all seven `notify_rc*` variants. Intercept the
  dynamic exports actually shipped by `libnvram.so`: `nvram_get`, `nvram_set`,
  `nvram_unset`, `nvram_commit`, `nvram_getall`, `nvram_kcommit`, `nvram_kset`,
  `nvram_get_bitflag`, `nvram_set_bitflag`, `nvram_get_salt` and `nvram_xfr`.
  `nvram_commit_internal` is defined in Broadcom SDK `nvram_rw.c` and is not a dynamic export, so Tier 4a
  cannot interpose it. Header-inlined `nvram_safe_get` and `nvram_match` call
  `nvram_get`, so base interception covers them.
- Prebuilt main-executable functions such as `auth_check` cannot be overridden
  by preload. Their NVRAM calls can be intercepted. Tier 4a links the real
  binary and `notify_rc.o`, but interposes `notify_rc*`; real notify queueing,
  signal delivery and wait behavior remain opaque and are observable only in
  Tier 4b.
- Tier 4a checks binary loading, ABI/symbol compatibility, real handler to
  libwebapi/rc dispatch, generated files/config text, command argv and
  redirected rootfs behavior. It does not prove flash persistence, kernel
  netfilter enforcement, real daemons, Wi-Fi/switch/PHY/USB/hardware, or the
  real HND `libnvram.so`/`wlcsm` backend because the interposer masks it.
- Keep it out of contributor defaults and CI unless a later policy change
  promotes it to a release gate. Use it for lab, security and prebuilt/model
  integration verification.

##### Tier 4b: hardware and runtime lab

- Use non-production units, disposable USB media and test keys for the
  affected model and UI variant; isolate the LAN and prepare serial/SSH
  recovery. Record model, commit, UI, checks run, skipped paths and unit/test
  evidence.
- Cover the hardware-only paths: boot, flash NVRAM persistence and
  `/data/.kernel_nvram.setting`, HND `libnvram.so`/`wlcsm` encryption and
  JFFS, Wi-Fi and AiMesh, switch/PHY/LED, USB/storage, kernel netfilter/NAT/QoS
  enforcement, real daemons and network services, and reboot recovery.
- Treat Tier 4b as the hardware validation boundary, separate from Tier 4a.
  Neither replaces Tier 1/2/3 feedback. Keep it out of CI and contributor
  defaults pending the proposed policy confirmation.

### Worked flow matrix

| Flow | Unit | Integration | System/E2E | Key non-proofs |
| --- | --- | --- | --- | --- |
| Web apply to NVRAM, rc and firewall/NAT/QoS | `validate_apply()` and `validate_apply_set_wl_var()` branches compiled with a fake/stub contract for prebuilt `priv_webapi.o` `validate_apply_input_value()`; `replace_chars()`/`str_escape_quotes()`; `is_valid_hostname()`/`is_valid_domainname()`; QoS selection logic from `start_iQos()`; rule/config line helpers compiled with model macros | Tier 2 harness runs the extracted apply path with fake NVRAM and `notify_rc` recorder; asserts `httpd_nvram_commit()` calls `sync_profile_update_time(0)`, which writes `setting_update_time` and calls `nvram_commit`, service events queue in order, and `/tmp/filter_rules`, `/tmp/nat_rules*`, `/tmp/mangle_rules*` and QoS config text plus argv such as `eval("iptables-restore", "/tmp/filter_rules")`, `ip6tables-restore`, `modprobe` and `qosmgmtd` are produced. Use fake `eval`/`_eval`/`system`/FS, a stub for prebuilt `validate_apply_input_value()` and `--wrap=getpid/getuid` for guards | Tier 4a drives real `httpd` and `rc` in isolated rootfs with interposer/fake commands and checks actual handler-to-service sequence, files and argv. Tier 4b loads rules on a real router and checks traffic behavior, NAT/QoS, reboot persistence and hardware offload | Host tests prove validation, NVRAM/notify order, generated rule/config text and command argv only. They do not prove kernel netfilter acceptance or enforcement, NAT/QoS data path, daemon runtime, flash persistence, hardware acceleration or interface state. Tier 4a with fake `iptables-restore` still proves only text/argv; Tier 4b is the behavior proof |
| DNS, dnsmasq, stubby and DDNS | IPv6 DNS validation in `start_dnsmasq()` including the static-buffer `ipv6_address()` regression; `is_valid_hostname()`, `is_valid_domainname()`, `route_exist()`/`inet_pton()` checks; `ej_nvram_get_ddns()` escaping and side effects; DDNS retry guard in `ddns_check()` | Extracted `start_dnsmasq()`/`start_stubby()` emitters and `write_etc_hosts()`/`ddns_check()` decisions with fake NVRAM, FS seams, fake `eval`/`_eval`/timer/`time`/`random`/network and wrapped `getpid`; assert `/etc/dnsmasq.conf`, `/etc/hosts`, `/etc/stubby/stubby.yml`, `/tmp/resolv.conf`, `/etc/inadyn.conf`, `/tmp/ddns.cache` or `/var/cache/inadyn/*.cache` text, notify events and argv (`dnsmasq --log-async`, `stubby -g -C ...`, DDNS update argv). Extract `start_ddns()` instead of calling it directly on host | Tier 4a runs real `httpd`/`rc` and config writes in isolated rootfs with fake `dnsmasq`, `stubby` and DDNS commands; checks live config/argv handoff. Tier 4b runs real daemons, DDNS against a test endpoint, and checks DHCP/leases, resolver/TLS/log behavior and restart/reboot | Host tests prove generated config text, validation, command argv and notify sequence only. They do not prove daemon startup/parse, DNS/DHCP answers, TLS to upstream, interface/route existence, provider response or network timing. Tier 4a with fake daemons does not prove daemon runtime |
| NVRAM restore and encryption | Fake NVRAM contract self-tests: `nvram_get` NULL versus safe `""`, set/unset, `getall`, `match`/`invmatch` absent-key behavior, bitflag/salt/xfr and shipped commit exports (`nvram_commit`, `nvram_kcommit`, `nvram_kset`), Broadcom-SDK-defined non-exported `nvram_commit_internal` fake contract, pointer lifetime and commit success/skip/busy; profile header/encoded decode helper extracted from `restore_protected_nvram()`; `httpd_invalid_nvram_get_name()` wrapper/caller filter policy with stubbed prebuilt `invalid_nvram_get_name()` from `spwenc.o`; `defaults.c` model defaults including `http_enable` under `secure_default` | `do_upload_config()`/`restore_protected_nvram()` compiled against fake NVRAM and fake `sys_upload`/`restore_jffs_cfgs`/`start_enc_nvram`/`sys_reboot`/`notify_rc`/FS; assert decode bounds, intended skip/report policy without `sshd_*` re-apply, `httpd_nvram_commit()` chain, and the `httpd` wrapper/caller filter policy with stubbed prebuilt `invalid_nvram_get_name()` and endpoint/read behavior, not raw `nvram_get_x()` parity. Current behavior fails: restore re-applies `sshd_*` with no skipped-key report, and `libwebapi` `nvram_get_x()` lacks the `httpd` encryption-name filtering path applied through `httpd_invalid_nvram_get_name()`. Keep failing/known-gap tests | Tier 4a uploads plain and encoded profiles through real isolated `httpd`/`libwebapi` with interposed NVRAM and verifies restore/commit/reboot handoff plus skipped-key output after fix; interposition hides real `libnvram.so`/`wlcsm` skip and crypto behavior. Tier 4b on a non-production router with test keys checks encrypted settings, protected-key skip/report, login after restore, `/data/.kernel_nvram.setting` and reboot persistence | Host tests prove parser, fake contract and intended policy logic only. They do not prove HND prebuilt `libnvram.so`/`wlcsm` skip list, encryption/decryption, key storage, kernel/JFFS persistence or secure boot. Plaintext fixtures and deterministic crypto stubs do not prove device encryption. Both current gaps are known and not passing coverage |
| UI, theme and model overlays | JavaScript escaping/formatting helpers and `isSupport()` lookups; Python preview formatters/validators; dictionary keys/values; model/profile/menuTree/overlay consistency; per-model feature mapping and deltas for `rog`/`ROG_UI`, `mswan`/`multi_service_wan`, `noiptv`, `secure_default`, `uu_accel`, `gu_accel`, `gameMode`, `SDN_PRIORITY`, `open_nat`, `captivePortal`, `quadband` and `5G-2`; `6G` is prebuilt-derived (`get_ui_support_info`), not an `isSupport("6G")` lookup | Tier 2 model-macro C tests compile UI JSON/array getters and escape/filter helpers with `-DGTBE98`, `-DRTBE58U`, `-DRTBE82U` and `-DRTBE82M`. Tier 3 stateful preview and headless Chrome cover all five entries, apply `www/Makefile` overlays/removals and model defaults, exercise endpoints, XSS fixtures, theme modes, form/JSON apply read-back and ROG variant, and assert per-model drift fixes (`rt-be82m` has no `noiptv`, real `mswan`/`multi_service_wan` keys, `rc_support`, `uu_accel`/`gu_accel`/`gameMode`/`secure_default`/`SDN_PRIORITY` values) | Tier 4a serves the real built www tree and `httpd`/`web_hook.o` from isolated rootfs to Chrome for all five entries; checks real overlay output, endpoint dispatch and the `get_ui_support` ASP/API key through prebuilt `ej_get_ui_support` in `web_hook.o`, which calls prebuilt `get_ui_support_info` in `priv_webapi.o`. Tier 4b checks installed UI on each model/UI (GT-BE98 default and ROG, RT-BE58U, RT-BE82U, RT-BE82M), theme rendering, model-specific pages and hardware-gated widgets | Preview and Tier 3 results are mock-contract coverage and do not prove C handler, auth or prebuilt behavior or the installed overlay tree. Static checks do not prove browser rendering. Tier 4a does not prove legacy browser compatibility or hardware-gated pages. Tier 4b visual/hardware smoke is manual evidence, not automated CI |

### Framework and MCP choice

The supported execution environments are the `ubuntu-24.04` runner for Tier 1
static and contract checks and browser checks with Chrome, and the toolchain
container for compiled checks. Use Python 3, Bash, Node 22, `cc`/`make` and the
libraries already in those environments. Tier 4a uses QEMU/ARM rootfs and the
interposer separately from contributor defaults; Tier 4b uses the hardware lab
outside CI.
Playwright is optional if it is added to the test image later. MCP servers for
browser or Chrome inspection can help manual exploration against the preview
server. CI and repeatable user runs use CLI commands and scripted fixtures.

### Coverage boundaries

| Surface | Host testable | Evidence |
| --- | --- | --- |
| `shared` helpers, string, IP and leak paths | Yes | Tier 2 compiled unit/integration tests with ASan and fd checks |
| `httpd` CGI, EJ and JSON parsers, data arrays | Yes with fixtures | Tier 2 integration harness and Tier 3 endpoint contract |
| Selected `web.c` validation and apply logic | Yes | Tier 2 extraction or small pure helper refactor |
| `rc` config, rule and command generation (`start_firewall` generators, QoS selection, dnsmasq/stubby/DDNS emitters, `eval`/`_eval` argv) | Yes for generated text and argv | Tier 2 unit/integration with fake NVRAM, rc recorder, fake FS and command seams; does not execute kernel or daemons |
| NVRAM host contract (`get`/`set`/unset/`getall`/`match`/`invmatch`/commit outcomes, defaults from `defaults.c`) | Yes with shared fake backend | Tier 2 fake contract self-tests (including bitflag/salt/xfr and fake-only SDK-declared `nvram_commit_internal`) and model-default matrix; HND `libnvram.so`/`wlcsm` encryption and persistence excluded |
| `libwebapi` pure validation, archive handling and restore parser | Yes with stubs | Tier 2 host compile; protected NVRAM restore and the missing `libwebapi` `httpd` encryption-name filtering path are known source-verified policy gaps and need fixes |
| ASP, JS, CSS, dictionaries, theme and model overlays | Yes with mock state | Tier 1 and Tier 3 stateful preview/browser only, mock-contract label; all five matrix profiles after drift correction |
| Model, UI and feature matrix and prebuilt symbols | Yes | Tier 1 matrix checks and CI cross-build link/symbol smoke; five entries plus overlay/removal checks |
| Update shell scripts | Yes | Tier 2 fake `wget`, `nvram` and temp dirs |
| Prebuilt internals (`web_hook.o`, `web-broadcom*.o`, `pwenc.o`, `priv_webapi.o`, `notify_rc.o`, `spwenc.o`, `nvpriv.o`, `broadcom.o`, HND `libnvram.so`) | No on host without Tier 4a/4b | Read-only symbol/ABI/provenance checks and fake contracts; Tier 4a optional lab E2E; Tier 4b real router |
| Full auth, token, captcha and cookie behavior | No | Tier 4a isolated binary E2E or Tier 4b router smoke |
| Firewall, NAT and QoS kernel enforcement | No | Host proves rule/config text and argv only; Tier 4b real netfilter/daemon/data-path check. Tier 4a only if real kernel/netns is in scope, not default |
| DNS/DHCP/stubby/DDNS daemon and network runtime | No | Host/Tier 4a fake daemons prove config/argv only; Tier 4b real daemon and network behavior |
| Flash NVRAM persistence, HND crypto/wlcsm backend, JFFS | No | Tier 4b hardware check; Tier 4a interposer and redirected filesystem mask them |
| Wi-Fi, AiMesh, switch, PHY, LED, USB/storage and reboot | No | Tier 4b hardware checklist and evidence only |

### Risks and mitigations

| Risk | Mitigation |
| --- | --- |
| Direct unseamed `start_*`/dispatch calls, root guard bypass and hardcoded paths | Prohibit direct unseamed calls on host; extracted harnesses may test guard branches with `--wrap=getpid`/`getuid` and seam mocks; use fake FS/command/time seams; run full behavior only in PID namespace/QEMU/rootfs or non-production router lab |
| Preview mock drifts from C handlers and source profiles | Correct profile keys, per-model feature deltas (`SDN_PRIORITY`, `uu_accel`, `gu_accel`, `gameMode`, `secure_default`), `rc_support`, defaults and overlay/removal emulation; derive endpoint/NVRAM contracts in Tier 1; cover all five entries; label results mock only |
| Fake NVRAM misses HND crypto, skip lists or persistence semantics | Implement the full documented base contract and self-tests; seed defaults from `defaults.c`; do not emulate `/dev/nvram` or `/tmp/nvram.txt`; keep HND `libnvram.so`/`wlcsm` encryption and persistence as explicit Tier 4b gaps |
| Protected NVRAM policy mismatch | Write failing/known-gap tests for two source-verified gaps: `restore_protected_nvram()` re-applies `sshd_*` with no skipped-key report, and `libwebapi` `nvram_get_x()` lacks the `httpd` encryption-name filtering path applied by `httpd/web.c` callers through `httpd_invalid_nvram_get_name()` around prebuilt `invalid_nvram_get_name()` in `spwenc.o`. Test the wrapper/caller policy with stubbed prebuilt `invalid_nvram_get_name()` and endpoint/read behavior; fix source before claiming compliance |
| Tier 4a interposer masks backend behavior | Document that preload replaces shipped NVRAM exports and `notify_rc*` while redirected FS/commands fake the rest; real notify queue/signal/wait behavior stays opaque; limit Tier 4a claims to binary/ABI/rootfs integration; use Tier 4b for real backend, kernel, daemons and hardware |
| Tier 4a scope creep or false release confidence | Keep it optional pending gate decision; record it separately from Tier 4b hardware evidence and separate from Tier 1/2/3 PR signal |
| Source extraction breaks on refactor | Prefer compiling small pure helpers; keep extraction tests narrow |
| Static checks and skips create false confidence | Separate PASS, FAIL and SKIP; current policy allows skip for broken prerequisites; revisit required gates later |
| Missing host tools | Use the toolchain container and CI runner dependencies; list expected tools; skip broken prerequisites for now |
| Artifact and security problems | Temp or user output paths by default; cleanup traps; read-only prebuilts; public test keys only |
| Branch and model drift | Check workflow matrix, manifest, README, AGENTS, profiles, target/feature flags, prebuilt dirs, `router-sysdep.<model>` trees/profiles and internal symlinks and overlays against one matrix; keep RT-BE58U_V2 out of scope and RT-BE58U absent from manifest until a stable artifact exists |
| Maintenance cost | One shared fake NVRAM/recorder library, one runner, small unit/integration suite, optional Tier 4a lab and Tier 4b checklist |

### Rollout after Part I review

1. Phase 0: confirm the hardware validation policy and remaining open items:
   signed update verification scope; contributor versus user and release-artifact
   scope; artifact and trust policy; Tier 4a release-gate versus lab/security
   scope; Tier 4b per-model checklist and evidence format; and whether the
   protected NVRAM gap blocks acceptance. The baseline, model scope,
   environment, CI skip policy, protected NVRAM target policy and prebuilt
   rules are set.
2. Phase 1: add `tests/run.sh` with Tier 1 static and contract checks for both
   artifact consistency and the five-entry model matrix, separate PASS/FAIL/SKIP
   output and a CI job on `ubuntu-24.04` alongside `theme-checks`; compiled
   checks use the toolchain container. Verify manifest entries against
   released default artifacts, keep `RT-BE58U` absent until a stable artifact
   exists, and keep workflow, target, prebuilt, `router-sysdep.<model>`
   tree/profile and internal symlink and overlay lists consistent.
3. Phase 2: add the shared fake NVRAM contract self-tests, rc recorder,
   filesystem/command/process/time/random seams, and the Tier 2 unit and
   integration harness with model-macro compilation and prebuilt symbol/ABI/
   provenance checks. Add failing/known-gap tests for protected NVRAM restore
   and the `httpd` encryption-name filter policy (`httpd_invalid_nvram_get_name()`
   with stubbed prebuilt `invalid_nvram_get_name()` and endpoint/read
   behavior), covering the missing `libwebapi` filter path, plus regressions
   for escaping, IPv6 DNS, validation, malformed spans, DDNS guard, leak fixes
   and update scripts.
4. Phase 3: add stateful preview mode, profile drift fixes, overlay/page
   removal emulation and Tier 3 browser/API flows across all five matrix
   entries and UI variants, with mock-contract labels and state reset.
5. Phase 4: document optional Tier 4a target-binary isolated E2E and Tier 4b
   per-model hardware/runtime checklists and evidence as separate release
   evidence paths, outside contributor defaults and pending gate confirmation.
