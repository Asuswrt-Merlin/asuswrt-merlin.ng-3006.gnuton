# Host-side verification for web and backend code

- **Status:** updated with review decisions; hardware boundary proposed for confirmation
- **Baseline:** `master` at `2257bfa306` (authoritative; AsusWrt-Merlin.ng 3006)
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

At `2257bfa306`, CI pins actions by commit SHA and the toolchain image by
digest, sets `persist-credentials: false` on checkout, fetches pull request
builds with `github.event.pull_request.head.sha`, and pushes the manifest with
a token URL.

The supported models are the GitHub Actions matrix entries: `gt-be98`
(default and ROG), `rt-be58u`, `rt-be82u` and `rt-be82m`.
`updates/manifest_3006.txt` lists `GT-BE98`, `RT-BE82U` and `RT-BE82M`;
`RT-BE58U` is absent because no stable RT-BE58U default artifact is published
yet. `RT-BE58U_V2` exists on the separate model branch `3006.102.9_RT-BE58U_V2`
and is outside this baseline.

### Review decisions

| Topic | Decision |
| --- | --- |
| Baseline | `master` is authoritative. Release and model branches are out of scope unless a change is later backported. |
| Supported models | The five GitHub Actions matrix entries across `gt-be98` (default and ROG), `rt-be58u`, `rt-be82u` and `rt-be82m`. |
| Environment and dependencies | Tier 1 static and contract checks run on `ubuntu-24.04` alongside `theme-checks`; they have no compiled dependencies. Compiled checks run in the toolchain container `gnuton/asuswrt-merlin-toolchains-docker:latest@sha256:8c9681987352d6eb8a38708126c9c39edd8dd28a7bf6c0cedc0e9534387f9ab3` and may use its compilers, libraries and tools. Browser checks use the `ubuntu-24.04` runner with preinstalled Chrome. |
| CI gating | For now, a check with missing or broken prerequisites reports SKIP and does not fail the workflow. PASS, FAIL and SKIP stay separate in output. Checks can become required in a later policy change. |
| Protected NVRAM | Credentials, secrets, keys, ACL lists, `sshd_*` and similar protected keys stay device-local. Config restore skips them and reports skipped keys; it does not re-apply `sshd_*` automatically. Treat `sid` in `nvram_get_x` and `nvram_set_x` as a legacy ignored argument, consistent across `httpd` and `libwebapi`. |
| Prebuilt policy | Ship objects from the matching model GPL. Rebuild from GPL source when source exists. Sibling-model reuse needs a documented ABI and symbol review. Record provenance and fail on missing, stale or mismatched objects. |
| Hardware validation | Proposed policy below; needs confirmation. |

Recent fixes on `master` show the failure classes that remain hard to verify:
IPv6 DNS static-buffer aliasing (`9867fbec88`), hostname and SSID escaping
(`112819a8ed`, `6b3f73343d`, `3715547945`, `74d8b925ef`, `97665be43d`,
`58860e3c94`), malformed spans (`c825ea9335`, equivalent to `1ece384fac`),
`jffsupload.cgi` referer check (`ddcc09d69e`), killswitch re-apply
(`658b4fc7f4`), swapped `nvram_get_x` and `nvram_get_ddns` bodies
(`cee4b52a63`), `route_exist()` and `inet_pton()` checks (`1bc4b441dc`,
`af3b299b74`), DDNS invalid-hostname retries (`56cb59dbd0`), and error-path
leaks and double frees (`426d375567`, `bb737eaf32`, `53c17580e2`,
`cf4905ad3e`, `97ded97245`, `913aa821e6`, `f018f0adb6`, `d71ecb5b56`).
Prebuilt ABI mismatches (`023837a460`, `50ec8a7fc7`, `82174db430`,
`002c770557`) show that link success does not prove runtime compatibility.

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
  bodies have all produced defects on `master`.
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
  config restore paths. Plaintext fixtures do not model them.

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
  `nvram_get_x` and `nvram_get_ddns` quoting and encrypted-name filtering.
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
- **MUST** treat `sid` in `nvram_get_x` and `nvram_set_x` as a legacy ignored
  argument in both `httpd` and `libwebapi`, and test that neither derives a key
  from it.
- **MUST** treat protected keys (credentials, secrets, private keys and
  certificates, ACL and client lists, `sshd_*`) as device-local. Config
  restore skips them, reports skipped keys and does not automatically re-apply
  `sshd_*` from an uploaded profile. Changing a protected setting needs a
  separate authenticated user action.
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
- A change that touches bootloaders, kernel, hardware ioctl or switch/PHY/LED
  paths, USB/storage, prebuilt objects or overlays, or real daemon/network
  behavior needs a manual hardware smoke check on the affected supported models
  before a stable release.
- Hardware checks use non-production units, disposable USB media and test keys.
  The maintainer or release manager for the affected model provides the unit.
  Contributors without hardware can submit with host evidence and state the
  hardware gap.
- Hardware evidence records the model, commit, UI variant, checks run and
  skipped paths. If a model cannot be checked, release notes mark that model as
  not hardware-validated.

### Remaining open items

1. Is signed update verification for `merlin_webs_update.sh` and
   `merlin_webs_note.sh` in scope for this baseline?
2. Should checks target source contributors only, or also users building and
   flashing images? Is a release-artifact verification path required?
3. What artifact and trust policy applies to ignored output in the repo,
   running `LnxDictPrep` and Chrome, and preview server exposure? The proposal
   defaults to temp or user output paths, read-only prebuilt tools and loopback
   preview.

## Part II: Solution Envelope

Part II is provisional until Part I is reviewed.

### Approaches compared

| Approach | Description | Exercises real code | Hardware-free | Main tradeoff |
| --- | --- | --- | --- | --- |
| S1 Static and contract checks | Text, JS/CSS, dictionary, endpoint and model matrix checks | No | Yes | Fast and dependency-light, no runtime proof |
| S2 Full host build of `httpd` and `rc` | Native compile of monolithic C with stubs | Partial | Yes | Huge dependency and stub surface, prebuilt objects still unusable |
| S3 Mock preview only | Extend Python preview server with fake state | No, model only | Yes | Good UI/API coverage, mock drift risk |
| S4 Host C harness | Compile selected production functions with host `cc`, fake NVRAM and recorded `notify_rc` | Yes for open C | Yes | Strong logic coverage, extraction and stub maintenance |
| S5 Full ARM binary integration | `LD_PRELOAD` NVRAM/notify interposer under QEMU-user or isolated dev router | Yes, including prebuilts | Partial | Highest fidelity, heavy setup and isolation risk |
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

#### Tier 1: static and contract checks

Tier 1 runs on the `ubuntu-24.04` runner alongside `theme-checks` and has no
compiled dependencies.

- Endpoint contract: URLs, form actions, parameters and response fields used
  by `www/**` must match `mime_handlers[]`, `ej_handlers[]`, `cgi.c`,
  `appGet.cgi` and `apply.cgi`/`applyapp.cgi`.
- NVRAM contract: keys read and written by ASP, JS, `httpd`, `rc` and `shared`
  compared with `defaults.c`; encrypted-key getter parity; one authoritative
  model, UI and profile matrix.
- Security patterns: unsafe inline script construction, duplicated escape
  helpers, missing referer entries, shell syntax (`sh -n`) and dictionary
  checks.
- Extend the existing theme checks rather than duplicate them.

#### Tier 2: host C tests with a shared fake NVRAM and rc recorder

- Provide one reusable fake NVRAM implementation for host tests:
  - `nvram_get` returns `NULL` for absent keys; safe getters return `""`.
  - `nvram_set(name, NULL)` unsets; stored values stay stable across reads.
  - `nvram_getall` preserves ordering, formatting and count limits.
  - `nvram_commit` records calls and lets tests choose skip, busy or success.
  - An operation log captures set, unset, commit and get calls.
  - `notify_rc*` variants append events to a recorder. Stub `system`, `_eval`,
    `kill_pidfile_s` and hardware hooks per test.
- Do not emulate `/dev/nvram` or `/tmp/nvram.txt` for HND models. Those paths
  are not the shipped backend.
- Model encrypted NVRAM and login paths with deterministic encryption stubs or
  mark them as a documented gap. Plaintext fixtures do not prove them.
- Compile real production helpers where practical: `shared/strings.c`,
  validation and IP helpers, `cgi.c`, `ej.c`, formatters in `data_arrays.c`,
  selected config generation and dispatch snippets from `rc`. For monolithic
  `web.c` and `services.c`, use the source-extraction harness pattern already
  present on feature branches, or extract small pure helper functions.
- Run with `cc -std=gnu89` or `cc -std=gnu99 -Wall -Wextra -Werror`. Add ASan,
  LSan, fault-injection and fd-count jobs where GCC is available.
- Target regressions directly: IPv6 DNS formatting (`9867fbec88`), escaping and
  sanitizing (`112819a8ed`, `6b3f73343d`, `3715547945`, `74d8b925ef`,
  `97665be43d`), `nvram_get_x` and `nvram_get_ddns` parity (`cee4b52a63`),
  `route_exist` and `inet_pton` (`1bc4b441dc`, `af3b299b74`), killswitch
  dispatch (`658b4fc7f4`), DDNS retry guard (`56cb59dbd0`), leak and
  double-free fixes, and update script status and version parsing.

#### Tier 3: stateful preview and browser interaction

- Extend `tools/webui-preview` with a test mode:
  - JSON-backed NVRAM seeded from profile and scenario fixtures.
  - Recorded set, unset, commit and fake `notify_rc` actions.
  - Selected `appGet.cgi`, `apply.cgi`, `applyapp.cgi`, login and status
    endpoints that mirror the source contract.
  - Exposed state for assertions and read-back checks.
- Check mock behavior against Tier 1 contracts so the preview cannot silently
  diverge from handlers.
- Drive real ASP, JS and CSS in headless Chrome through the existing
  `preview.py --probe` / `tests/webui-theme/check_preview.py` flow, adding
  option/API scenarios in this tier:
  - Assert no console errors, broken images, overflow or malformed DOM.
  - Feed XSS payloads through hostnames, SSIDs and UPnP fields; assert inert
    output and balanced markup.
  - Exercise form and JSON apply paths, assert NVRAM changes, rc action events
    and UI read-back.
- Label these results as mock-contract coverage; C backend execution belongs
  to Tier 2 or Tier 4.

#### Tier 4: optional target-binary verification

- Build an ARM `LD_PRELOAD` interposer that implements the full base NVRAM ABI
  and records `notify_rc*`. Run real `httpd` and `rc` in an isolated rootfs,
  QEMU-user session or private namespace on a dev router.
- Intercept dynamic base symbols: `nvram_get`, `nvram_set`, `nvram_unset`,
  `nvram_commit`, `nvram_getall`, bitflag and salt calls, and wait variants.
  Header-inlined `nvram_safe_get` and `nvram_match` call `nvram_get`, so
  intercepting the base functions covers them.
- Prebuilt main-executable functions such as `auth_check` cannot be overridden
  by preload. Their NVRAM calls can be intercepted.
- Keep this tier out of contributor defaults and CI. Use it for lab and
  security verification.

### Framework and MCP choice

The supported execution environments are the `ubuntu-24.04` runner for Tier 1
static and contract checks and browser checks with Chrome, and the toolchain
container for compiled checks. Use Python 3, Bash, Node 22, `cc`/`make` and the
libraries already in those environments.
Playwright is optional if it is added to the test image later. MCP servers for
browser or Chrome inspection can help manual exploration against the preview
server. CI and repeatable user runs use CLI commands and scripted fixtures.

### Coverage boundaries

| Surface | Host testable | Evidence |
| --- | --- | --- |
| `shared` helpers, string, IP and leak paths | Yes | Tier 2 compiled tests with ASan and fd checks |
| `httpd` CGI, EJ and JSON parsers, data arrays | Yes with fixtures | Tier 2 harness and Tier 3 endpoint contract |
| Selected `web.c` validation and apply logic | Yes | Tier 2 extraction or small pure helper refactor |
| `rc` config formatting, validation, dispatch and scripts | Yes selectively | Tier 2 with fake NVRAM, rc recorder and temp paths |
| `libwebapi` pure validation and archive checks | Yes with stubs | Tier 2 host compile |
| ASP, JS, CSS, dictionaries and overlays | Yes with mock state | Tier 1 and Tier 3 |
| Model, UI and feature matrix and prebuilt symbols | Yes | Tier 1 checks and CI cross-build link smoke |
| Update shell scripts | Yes | Tier 2 fake `wget`, `nvram` and temp dirs |
| Prebuilt internals (`web_hook.o`, `web-broadcom*.o`, `pwenc.o`, `priv_webapi.o`, `notify_rc.o`, `libnvram.so`) | No on host without Tier 4 | Symbol and ABI checks only; optional lab run |
| Full auth, token, captcha and cookie behavior | No | Tier 4 or router smoke |
| Wi-Fi, AiMesh, switch, PHY, LED, USB, flash NVRAM, netfilter, real daemons and reboot | No | Hardware checklist only |

### Risks and mitigations

| Risk | Mitigation |
| --- | --- |
| Preview mock drifts from C handlers | Derive endpoint and NVRAM contracts from source in Tier 1; label mock coverage |
| Source extraction breaks on refactor | Prefer compiling small pure helpers; keep extraction tests narrow |
| Static checks and skips create false confidence | Separate PASS, FAIL and SKIP; current policy allows skip for broken prerequisites; revisit required gates later |
| Fake NVRAM misses encryption or edge semantics | Implement the documented base contract; add explicit login and crypto gaps; skip restore of protected keys in fixtures |
| Missing host tools | Use the toolchain container and CI runner dependencies; list expected tools; skip broken prerequisites for now |
| Artifact and security problems | Temp or user output paths by default; cleanup traps; read-only prebuilts; public test keys only |
| Branch and model drift | Check workflow, manifest, README, AGENTS, profiles and model macros against one list |
| Maintenance cost | One shared fake NVRAM library, one runner, small regression suite, optional advanced tier |

### Rollout after Part I review

1. Phase 0: confirm the hardware validation policy and remaining open items.
   The baseline, model scope, environment, CI skip policy, protected NVRAM and
   prebuilt rules are set.
2. Phase 1: add `tests/run.sh` with Tier 1 checks, separate PASS/FAIL/SKIP
   output and a CI job on `ubuntu-24.04` alongside `theme-checks` for the
   static and contract checks; compiled checks use the toolchain container.
   Verify manifest entries against released default artifacts and keep
   supported matrix models consistent when artifacts exist.
3. Phase 2: add the shared fake NVRAM and rc recorder plus Tier 2 regressions
   for escaping, IPv6 DNS, handler swap, validation, killswitch and leaks.
4. Phase 3: add stateful preview mode and Tier 3 browser and API flows.
5. Phase 4: document optional Tier 4 interposer and hardware checklists as
   release evidence paths, separate from contributor defaults.
