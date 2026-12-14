# Add-ons and Entware

This directory contains the design material for the 3006 add-on and Entware
management layer.

> **Status:** revised draft after security, product, and implementation review.
> Conditional go for phase-0 feasibility work; no-go for implementation until
> the gates in the main design close. Known blockers are listed in
> [section 2.1 of the main design](secure-software-center.md#21-known-blockers-before-implementation-authorization).
> This is a specification, not a guide to already-shipped behaviour.

## Documents

- [Secure Software Center design](secure-software-center.md) — product,
  architecture, security, transaction semantics, delivery gates, rollout, and
  3004 backport plan.
- [Phase 0 execution plan](phase-0-plan.md) — gate tasks, evidence, exit
  criteria, decision register, sequencing, and the source-verified integration
  map.
- [WebUI specification](webui-spec.md) — screen inventory, state matrix,
  consent flows, Entware lifecycle, accessibility, and copy.
- [Catalog schema](catalog-schema.md) — signed index, permissions, firewall/DNS
  objects, icons, localization, dependencies, and revocation.
- [Software Center architecture](../diagrams/addons/software-center-architecture.mmd)
- [Install transaction state machine](../diagrams/addons/install-transaction.mmd)
- [USB start gate](../diagrams/addons/usb-start-gate.mmd)

## Scope

The design keeps `amtm` as the CLI/bootstrap tool and Entware as the binary
source. It adds:

- a signed Merlin add-on index;
- a local `addon-manager` with a journal and recovery path;
- a native WebUI for curated add-ons and advanced Entware package management;
- stable service, firewall, and DNS integration points.

The primary target is the 3006 firmware line, starting with the default and
ROG UI variants. The 3004 line is a separate backport with its own catalog
channel, release key, UI work, and test matrix.

## Review-driven decisions

- opkg has no native transaction/rollback; transaction guarantees are scoped
  to curated add-on bundles and their declared config.
- Raw Entware package management is part of v1 as an advanced,
  non-transactional flow.
- USB is not treated as a trust root; installed files are verified before
  auto-start.
- HTTP/CSRF validation requires source changes in `httpd.c`, not assumptions
  about prebuilt auth code.
- The manager starts before USB mount and handles storage via a
  storage/ownership gate before `.asusrouter`, a post-mount verification pass,
  and a stop hook before unmount.
- Curated services stay out of `/opt/etc/init.d`; ASUS ipkg apps keep
  `app_init_run.sh`, adopted Entware services keep `rc.unslung`/user startup
  scripts, and neither is claimed as supervised.
- `app_base_link.sh` must not leave `/opt/addons`, `/opt/lib/opkg`, or
  `/opt/etc/init.d` world-writable/admin-owned; patch it or re-assert ownership
  before verification/opkg.
- `/opt/addons` is inside the ASUS app folder and USB Application
  change-storage can orphan it. The manager root is a phase-0 decision: sibling
  directory on the Entware mount, or `/opt/addons` with `app_switch.sh`/
  `app_remove.sh` preservation plus storage-identity checks.
- A manager dnsmasq include must survive `use_custom_config()`, `run_postconf()`,
  AP mode, and per-SDN generation, or v1 DNS is router-mode-only.
- The 3006 default and ROG menu trees are v1; TUF/BUSINESS/UI4/GS and 3004 are
  follow-ups.

## Related decisions

- The 3006 repository owns the cross-line design.
- The 3004 repository gets a linked tracking issue and a separate plan.
- The website repository is for user documentation and roadmap material after
  the design is accepted.
- The amtm repository is only involved for amtm-specific CLI/lock coordination.
- The add-on catalog and signing pipeline should live in a separate repository
  from the firmware source.
